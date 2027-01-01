/* eSIM: manage a software eUICC and the modem's remote SIM path on VibeOS. */
#include <gtk/gtk.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <string.h>
#include <vibeos.h>
#include <spongy-gtk.h>

#ifndef ESIM_CTL
#define ESIM_CTL "vibeos-esimctl"
#endif

#define APP_ID "vibeos.Esim"
#define APP_NAME "eSIM"

typedef struct Profile {
  int slot;
  char *iccid;
  char *state;
  int cls;
  char *name;
  char *nickname;
} Profile;

typedef struct Info {
  gboolean installed;
  char *error;
  char *eid;
  char *identity;
  char *default_smdp;
  char *state;
  char *active_iccid;
  GPtrArray *profiles;
  gboolean remote_sim;
  gboolean bridge_running;
  int bridge_pid;
  char *bridge_tail;
  char *modem_state;
  char *modem_operator;
  char *modem_failed;
} Info;

typedef struct AppState {
  GtkWidget *window;
  GtkWidget *list;
  GtkWidget *snackbar;
  Info *info;
} AppState;

typedef struct ProfileSheet {
  VibeosSheet *sheet;
  GtkWidget *error;
  GtkWidget *enable;
  GtkWidget *disable;
  GtkWidget *remove;
  char *iccid;
} ProfileSheet;

typedef struct DownloadForm {
  VibeosSheet *sheet;
  GtkWidget *error;
  GtkWidget *status;
  GtkWidget *download;
  GtkEntry *server;
  GtkEntry *matching;
  GtkEntry *confirmation;
} DownloadForm;

static AppState state;

static const VibeosAboutSection about_credits[] = {
  { "freeEUICC", "A software eUICC (SGP.22 / GSMA RSP) by <a href=\"https://github.com/cyyself/freeEUICC\">cyyself</a>, under the MIT License." },
  { "lpac", "A local profile assistant by <a href=\"https://github.com/estkme-group/lpac\">estkme-group</a>, under the MIT License." },
  { NULL, NULL }
};

static const VibeosAboutSection about_legal[] = {
  { "eSIM profiles", "Profiles are downloaded from the operator's SM-DP+ server. A production SM-DP+ verifies the eUICC certificate chain against a production EUM certificate; this software card uses the SGP.26 test PKI." },
  { NULL, NULL }
};

static const VibeosAboutInfo about_info = {
  .name = APP_NAME,
  .icon_name = "vibeos.Esim",
  .credits = about_credits,
  .legal = about_legal,
};

static void refresh_info (void);
static void refresh_list (void);
static void profile_action_clicked (GtkWidget *button, gpointer data);
static void download_clicked (GtkWidget *button, gpointer data);

static const char *
ctl_path (void)
{
  if (g_file_test (ESIM_CTL, G_FILE_TEST_IS_EXECUTABLE))
    return ESIM_CTL;
  char *found = g_find_program_in_path ("vibeos-esimctl");
  if (found)
    return found;
  return ESIM_CTL;
}

static gboolean
run_ctl (const char *const *args, char **out, char **err, int *rc)
{
  GPtrArray *argv = g_ptr_array_new_with_free_func (g_free);
  g_ptr_array_add (argv, g_strdup (ctl_path ()));
  for (int i = 0; args && args[i]; i++)
    g_ptr_array_add (argv, g_strdup (args[i]));
  g_ptr_array_add (argv, NULL);

  GError *error = NULL;
  gint status = 0;
  gboolean ok = g_spawn_sync (NULL, (char **) argv->pdata, NULL, G_SPAWN_DEFAULT,
                              NULL, NULL, out, err, &status, &error);
  if (!ok) {
    if (out) *out = NULL;
    if (err) *err = g_strdup (error ? error->message : "could not run vibeos-esimctl");
    g_clear_error (&error);
    if (rc) *rc = 127;
    g_ptr_array_free (argv, TRUE);
    return FALSE;
  }
  if (rc) *rc = status;
  g_ptr_array_free (argv, TRUE);
  return TRUE;
}

static void
free_profile (gpointer p)
{
  Profile *pr = p;
  if (!pr) return;
  g_free (pr->iccid);
  g_free (pr->state);
  g_free (pr->name);
  g_free (pr->nickname);
  g_free (pr);
}

static void
free_info (Info *info)
{
  if (!info) return;
  g_free (info->error);
  g_free (info->eid);
  g_free (info->identity);
  g_free (info->default_smdp);
  g_free (info->state);
  g_free (info->active_iccid);
  g_free (info->bridge_tail);
  g_free (info->modem_state);
  g_free (info->modem_operator);
  g_free (info->modem_failed);
  if (info->profiles)
    g_ptr_array_free (info->profiles, TRUE);
  g_free (info);
}

static const char *
json_string (JsonObject *obj, const char *key)
{
  if (!obj || !json_object_has_member (obj, key))
    return NULL;
  JsonNode *node = json_object_get_member (obj, key);
  if (!node || !JSON_NODE_HOLDS_VALUE (node))
    return NULL;
  const char *s = json_node_get_string (node);
  return (s && s[0]) ? s : NULL;
}

static gboolean
json_bool (JsonObject *obj, const char *key)
{
  if (!obj || !json_object_has_member (obj, key))
    return FALSE;
  JsonNode *node = json_object_get_member (obj, key);
  if (!node || !JSON_NODE_HOLDS_VALUE (node))
    return FALSE;
  return json_node_get_boolean (node);
}

static Info *
parse_info (const char *json)
{
  Info *info = g_new0 (Info, 1);
  info->profiles = g_ptr_array_new_with_free_func (free_profile);
  if (!json || !json[0]) {
    info->error = g_strdup ("vibeos-esimctl returned no data");
    return info;
  }
  JsonParser *parser = json_parser_new ();
  GError *error = NULL;
  if (!json_parser_load_from_data (parser, json, -1, &error)) {
    info->error = g_strdup_printf ("invalid backend output: %s", error ? error->message : "parse error");
    g_clear_error (&error);
    g_object_unref (parser);
    return info;
  }
  JsonNode *root = json_parser_get_root (parser);
  if (!root || !JSON_NODE_HOLDS_OBJECT (root)) {
    info->error = g_strdup ("backend output is not a JSON object");
    g_object_unref (parser);
    return info;
  }
  JsonObject *obj = json_node_get_object (root);
  JsonObject *euicc = json_object_has_member (obj, "euicc")
      ? json_object_get_object_member (obj, "euicc") : NULL;
  if (euicc) {
    info->installed = json_bool (euicc, "installed");
    info->error = g_strdup (json_string (euicc, "error"));
    info->eid = g_strdup (json_string (euicc, "eid"));
    info->identity = g_strdup (json_string (euicc, "identity"));
    info->default_smdp = g_strdup (json_string (euicc, "default_smdp"));
    info->state = g_strdup (json_string (euicc, "state"));
    info->active_iccid = g_strdup (json_string (euicc, "active_iccid"));
    if (json_object_has_member (euicc, "profiles")) {
      JsonArray *arr = json_object_get_array_member (euicc, "profiles");
      guint n = json_array_get_length (arr);
      for (guint i = 0; i < n; i++) {
        JsonObject *po = json_array_get_object_element (arr, i);
        Profile *p = g_new0 (Profile, 1);
        if (json_object_has_member (po, "slot"))
          p->slot = (int) json_object_get_int_member (po, "slot");
        p->iccid = g_strdup (json_string (po, "iccid"));
        p->state = g_strdup (json_string (po, "state"));
        if (json_object_has_member (po, "class"))
          p->cls = (int) json_object_get_int_member (po, "class");
        p->name = g_strdup (json_string (po, "name"));
        p->nickname = g_strdup (json_string (po, "nickname"));
        g_ptr_array_add (info->profiles, p);
      }
    }
  }
  JsonObject *bridge = json_object_has_member (obj, "bridge")
      ? json_object_get_object_member (obj, "bridge") : NULL;
  if (bridge) {
    info->bridge_running = json_bool (bridge, "running");
    if (json_object_has_member (bridge, "pid"))
      info->bridge_pid = (int) json_object_get_int_member (bridge, "pid");
    info->bridge_tail = g_strdup (json_string (bridge, "tail"));
  }
  JsonObject *modem = json_object_has_member (obj, "modem")
      ? json_object_get_object_member (obj, "modem") : NULL;
  if (modem) {
    info->remote_sim = json_bool (modem, "remote_sim");
    info->modem_state = g_strdup (json_string (modem, "state"));
    info->modem_operator = g_strdup (json_string (modem, "operator"));
    info->modem_failed = g_strdup (json_string (modem, "failed_reason"));
  }
  g_object_unref (parser);
  return info;
}

static char *
extract_error (const char *out, const char *err)
{
  const char *streams[2] = { out, err };
  for (int i = 0; i < 2; i++) {
    const char *s = streams[i];
    if (!s) continue;
    const char *p = strstr (s, "{\"ok\"");
    if (!p) p = strstr (s, "{ \"ok\"");
    if (p) {
      JsonParser *parser = json_parser_new ();
      if (json_parser_load_from_data (parser, p, -1, NULL)) {
        JsonNode *root = json_parser_get_root (parser);
        if (root && JSON_NODE_HOLDS_OBJECT (root)) {
          JsonObject *obj = json_node_get_object (root);
          const char *e = json_string (obj, "error");
          if (e) {
            char *r = g_strdup (e);
            g_object_unref (parser);
            return r;
          }
          if (json_object_has_member (obj, "result")) {
            JsonNode *rn = json_object_get_member (obj, "result");
            if (rn && JSON_NODE_HOLDS_OBJECT (rn)) {
              JsonObject *ro = json_node_get_object (rn);
              const char *msg = json_string (ro, "message");
              const char *data = json_string (ro, "data");
              if (msg || data) {
                char *r = g_strdup_printf ("%s%s%s", msg ? msg : "", (msg && data) ? ": " : "", data ? data : "");
                g_object_unref (parser);
                return r;
              }
            }
          }
        }
      }
      g_object_unref (parser);
    }
  }
  if (err && err[0]) {
    char *r = g_strdup (err);
    g_strstrip (r);
    return r;
  }
  if (out && out[0]) {
    char *r = g_strdup (out);
    g_strstrip (r);
    return r;
  }
  return g_strdup ("the operation failed");
}

static void
show_snack (const char *text)
{
  if (state.snackbar)
    vibeos_snackbar_show (VIBEOS_SNACKBAR (state.snackbar), text, NULL, NULL, NULL, 4000);
}

static void
refresh_info (void)
{
  char *out = NULL, *err = NULL;
  int rc = 0;
  const char *args[] = { "info", NULL };
  run_ctl (args, &out, &err, &rc);
  free_info (state.info);
  state.info = parse_info (out ? out : "");
  g_free (out);
  g_free (err);
  refresh_list ();
}

static void
ensure_bridge (void)
{
  if (!state.info || !state.info->remote_sim || state.info->bridge_running)
    return;
  char *out = NULL, *err = NULL;
  int rc = 0;
  const char *args[] = { "bridge", "start", NULL };
  run_ctl (args, &out, &err, &rc);
  g_free (out);
  g_free (err);
  refresh_info ();
}

static void
on_download_row (VibeosListRow *row, gpointer data);

static void
on_profile_row (VibeosListRow *row, gpointer data)
{
  const char *iccid = data;
  if (!iccid) return;
  Profile *found = NULL;
  if (state.info && state.info->profiles) {
    for (guint i = 0; i < state.info->profiles->len; i++) {
      Profile *p = g_ptr_array_index (state.info->profiles, i);
      if (p->iccid && strcmp (p->iccid, iccid) == 0) {
        found = p;
        break;
      }
    }
  }
  if (!found) return;

  VibeosSheet *sheet = VIBEOS_SHEET (vibeos_sheet_new (found->name ? found->name : found->iccid));
  ProfileSheet *ps = g_new0 (ProfileSheet, 1);
  ps->sheet = sheet;
  ps->iccid = g_strdup (found->iccid);
  g_object_set_data_full (G_OBJECT (sheet), "esim-profile-sheet", ps, g_free);

  GtkWidget *content = gtk_box_new (GTK_ORIENTATION_VERTICAL, 10);
  ps->error = gtk_label_new ("");
  gtk_label_set_xalign (GTK_LABEL (ps->error), 0);
  gtk_label_set_wrap (GTK_LABEL (ps->error), TRUE);
  gtk_widget_add_css_class (ps->error, "vibeos-label-medium");
  gtk_widget_set_visible (ps->error, FALSE);
  gtk_box_append (GTK_BOX (content), ps->error);

  const char *labels[][2] = {
    { "ICCID", found->iccid },
    { "State", found->state },
    { "Name", found->name },
    { "Nickname", found->nickname && found->nickname[0] ? found->nickname : "—" },
    { "Slot", NULL },
    { "Class", NULL },
  };
  char slot[16], cls[16];
  g_snprintf (slot, sizeof slot, "%d", found->slot);
  g_snprintf (cls, sizeof cls, "%d", found->cls);
  labels[4][1] = slot;
  labels[5][1] = cls;

  for (int i = 0; i < 6; i++) {
    GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 2);
    GtkWidget *title = gtk_label_new (labels[i][0]);
    GtkWidget *value = gtk_label_new (labels[i][1] ? labels[i][1] : "—");
    gtk_label_set_xalign (GTK_LABEL (title), 0);
    gtk_label_set_xalign (GTK_LABEL (value), 0);
    gtk_label_set_selectable (GTK_LABEL (value), TRUE);
    gtk_widget_add_css_class (title, "vibeos-label-medium");
    gtk_widget_add_css_class (value, "vibeos-label-medium");
    gtk_box_append (GTK_BOX (box), title);
    gtk_box_append (GTK_BOX (box), value);
    gtk_box_append (GTK_BOX (content), box);
  }

  GtkWidget *buttons = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  ps->enable = vibeos_text_button_new ("Enable");
  ps->disable = vibeos_text_button_new ("Disable");
  ps->remove = vibeos_text_button_new ("Delete");
  GtkWidget *close = vibeos_text_button_new ("Close");
  g_signal_connect_swapped (close, "clicked", G_CALLBACK (vibeos_sheet_close), sheet);
  gtk_box_append (GTK_BOX (buttons), close);
  gtk_box_append (GTK_BOX (buttons), ps->enable);
  gtk_box_append (GTK_BOX (buttons), ps->disable);
  gtk_box_append (GTK_BOX (buttons), ps->remove);
  gtk_box_append (GTK_BOX (content), buttons);

  g_object_set_data (G_OBJECT (sheet), "ps", ps);
  g_signal_connect (ps->enable, "clicked", G_CALLBACK (profile_action_clicked), ps);
  g_signal_connect (ps->disable, "clicked", G_CALLBACK (profile_action_clicked), ps);
  g_signal_connect (ps->remove, "clicked", G_CALLBACK (profile_action_clicked), ps);

  GtkWidget *scroll = spongy_scroll_view_new ();
  spongy_scroll_view_set_child (SPONGY_SCROLL_VIEW (scroll), content);
  gtk_widget_set_vexpand (scroll, TRUE);
  vibeos_sheet_set_full_height (sheet, TRUE);
  vibeos_sheet_set_content (sheet, scroll);
  vibeos_sheet_present (sheet, GTK_WIDGET (state.window));
}

static void
profile_action_clicked (GtkWidget *button, gpointer data)
{
  ProfileSheet *ps = data;
  const char *action = NULL;
  if (button == ps->enable) action = "enable";
  else if (button == ps->disable) action = "disable";
  else if (button == ps->remove) action = "delete";
  if (!action) return;

  gtk_widget_set_visible (ps->error, FALSE);
  char *out = NULL, *err = NULL;
  int rc = 0;
  const char *args[] = { action, ps->iccid, NULL };
  run_ctl (args, &out, &err, &rc);
  if (rc == 0) {
    vibeos_sheet_close (ps->sheet);
    refresh_info ();
    show_snack (g_strcmp0 (action, "enable") == 0 ? "Profile enabled" :
                g_strcmp0 (action, "disable") == 0 ? "Profile disabled" : "Profile deleted");
  } else {
    char *msg = extract_error (out, err);
    gtk_label_set_text (GTK_LABEL (ps->error), msg);
    gtk_widget_set_visible (ps->error, TRUE);
    g_free (msg);
  }
  g_free (out);
  g_free (err);
}

static void
on_download_row (VibeosListRow *row, gpointer data)
{
  VibeosSheet *sheet = VIBEOS_SHEET (vibeos_sheet_new ("Download eSIM profile"));
  DownloadForm *form = g_new0 (DownloadForm, 1);
  form->sheet = sheet;
  g_object_set_data_full (G_OBJECT (sheet), "esim-download-form", form, g_free);

  GtkWidget *content = gtk_box_new (GTK_ORIENTATION_VERTICAL, 10);
  form->error = gtk_label_new ("");
  gtk_label_set_xalign (GTK_LABEL (form->error), 0);
  gtk_label_set_wrap (GTK_LABEL (form->error), TRUE);
  gtk_widget_add_css_class (form->error, "vibeos-label-medium");
  gtk_widget_set_visible (form->error, FALSE);
  gtk_box_append (GTK_BOX (content), form->error);

  form->status = gtk_label_new ("");
  gtk_label_set_xalign (GTK_LABEL (form->status), 0);
  gtk_widget_add_css_class (form->status, "vibeos-label-medium");
  gtk_box_append (GTK_BOX (content), form->status);

  GtkWidget *buttons = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  GtkWidget *cancel = vibeos_text_button_new ("Cancel");
  form->download = vibeos_text_button_new ("Download");
  g_signal_connect_swapped (cancel, "clicked", G_CALLBACK (vibeos_sheet_close), sheet);
  gtk_box_append (GTK_BOX (buttons), cancel);
  gtk_box_append (GTK_BOX (buttons), form->download);
  gtk_box_append (GTK_BOX (content), buttons);

  GtkWidget *server_box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 2);
  GtkWidget *server_label = gtk_label_new ("SM-DP+ server");
  gtk_label_set_xalign (GTK_LABEL (server_label), 0);
  gtk_widget_add_css_class (server_label, "vibeos-label-medium");
  form->server = GTK_ENTRY (gtk_entry_new ());
  gtk_widget_add_css_class (GTK_WIDGET (form->server), "vibeos-entry");
  gtk_entry_set_placeholder_text (form->server, "e.g. smdp.example.com:443");
  gtk_box_append (GTK_BOX (server_box), server_label);
  gtk_box_append (GTK_BOX (server_box), GTK_WIDGET (form->server));
  gtk_box_append (GTK_BOX (content), server_box);

  GtkWidget *match_box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 2);
  GtkWidget *match_label = gtk_label_new ("Matching ID or activation code");
  gtk_label_set_xalign (GTK_LABEL (match_label), 0);
  gtk_widget_add_css_class (match_label, "vibeos-label-medium");
  form->matching = GTK_ENTRY (gtk_entry_new ());
  gtk_widget_add_css_class (GTK_WIDGET (form->matching), "vibeos-entry");
  gtk_entry_set_placeholder_text (form->matching, "LPA:1$server$matching-id");
  gtk_box_append (GTK_BOX (match_box), match_label);
  gtk_box_append (GTK_BOX (match_box), GTK_WIDGET (form->matching));
  gtk_box_append (GTK_BOX (content), match_box);

  GtkWidget *conf_box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 2);
  GtkWidget *conf_label = gtk_label_new ("Confirmation code (optional)");
  gtk_label_set_xalign (GTK_LABEL (conf_label), 0);
  gtk_widget_add_css_class (conf_label, "vibeos-label-medium");
  form->confirmation = GTK_ENTRY (gtk_entry_new ());
  gtk_widget_add_css_class (GTK_WIDGET (form->confirmation), "vibeos-entry");
  gtk_box_append (GTK_BOX (conf_box), conf_label);
  gtk_box_append (GTK_BOX (conf_box), GTK_WIDGET (form->confirmation));
  gtk_box_append (GTK_BOX (content), conf_box);

  g_signal_connect (form->download, "clicked", G_CALLBACK (download_clicked), form);

  GtkWidget *scroll = spongy_scroll_view_new ();
  spongy_scroll_view_set_child (SPONGY_SCROLL_VIEW (scroll), content);
  gtk_widget_set_vexpand (scroll, TRUE);
  vibeos_sheet_set_full_height (sheet, TRUE);
  vibeos_sheet_set_content (sheet, scroll);
  vibeos_sheet_present (sheet, GTK_WIDGET (state.window));
}

static void
download_clicked (GtkWidget *button, gpointer data)
{
  DownloadForm *form = data;
  const char *server = gtk_editable_get_text (GTK_EDITABLE (form->server));
  const char *matching = gtk_editable_get_text (GTK_EDITABLE (form->matching));
  const char *conf = gtk_editable_get_text (GTK_EDITABLE (form->confirmation));
  if (!server || !server[0]) {
    gtk_label_set_text (GTK_LABEL (form->error), "Enter the SM-DP+ server address");
    gtk_widget_set_visible (form->error, TRUE);
    return;
  }
  gtk_widget_set_visible (form->error, FALSE);
  gtk_label_set_text (GTK_LABEL (form->status), "Downloading…");
  gtk_widget_set_sensitive (form->download, FALSE);

  GPtrArray *args = g_ptr_array_new ();
  g_ptr_array_add (args, "download");
  g_ptr_array_add (args, "--server");
  g_ptr_array_add (args, (char *) server);
  if (matching && matching[0]) {
    g_ptr_array_add (args, "--matching-id");
    g_ptr_array_add (args, (char *) matching);
  }
  if (conf && conf[0]) {
    g_ptr_array_add (args, "--confirmation-code");
    g_ptr_array_add (args, (char *) conf);
  }
  g_ptr_array_add (args, NULL);

  char *out = NULL, *err = NULL;
  int rc = 0;
  run_ctl ((const char *const *) args->pdata, &out, &err, &rc);
  g_ptr_array_free (args, TRUE);

  if (rc == 0) {
    vibeos_sheet_close (form->sheet);
    refresh_info ();
    show_snack ("Profile downloaded");
  } else {
    char *msg = extract_error (out, err);
    gtk_label_set_text (GTK_LABEL (form->status), "");
    gtk_label_set_text (GTK_LABEL (form->error), msg);
    gtk_widget_set_visible (form->error, TRUE);
    gtk_widget_set_sensitive (form->download, TRUE);
    g_free (msg);
  }
  g_free (out);
  g_free (err);
}

static void
on_bridge_row (VibeosListRow *row, gpointer data)
{
  if (!state.info || !state.info->remote_sim) {
    show_snack ("This modem has no remote SIM path");
    return;
  }
  const char *action = state.info->bridge_running ? "stop" : "start";
  char *out = NULL, *err = NULL;
  int rc = 0;
  const char *args[] = { "bridge", action, NULL };
  run_ctl (args, &out, &err, &rc);
  if (rc == 0)
    show_snack (g_strcmp0 (action, "start") == 0 ? "Remote SIM bridge started" : "Remote SIM bridge stopped");
  else {
    char *msg = extract_error (out, err);
    show_snack (msg);
    g_free (msg);
  }
  g_free (out);
  g_free (err);
  refresh_info ();
}

static void
on_download_action (GtkWidget *button, gpointer data)
{
  on_download_row (NULL, NULL);
}

static void
on_refresh_action (gpointer data)
{
  refresh_info ();
  show_snack ("Refreshed");
}

static void
on_bridge_start_action (gpointer data)
{
  char *out = NULL, *err = NULL;
  int rc = 0;
  const char *args[] = { "bridge", "start", NULL };
  run_ctl (args, &out, &err, &rc);
  g_free (out);
  g_free (err);
  refresh_info ();
}

static void
on_bridge_stop_action (gpointer data)
{
  char *out = NULL, *err = NULL;
  int rc = 0;
  const char *args[] = { "bridge", "stop", NULL };
  run_ctl (args, &out, &err, &rc);
  g_free (out);
  g_free (err);
  refresh_info ();
}

static void
on_more (GtkWidget *button, gpointer data)
{
  VibeosMenu *menu = vibeos_menu_new ();
  vibeos_menu_append (menu, "Refresh", on_refresh_action, NULL);
  vibeos_menu_append (menu, "Start remote SIM bridge", on_bridge_start_action, NULL);
  vibeos_menu_append (menu, "Stop remote SIM bridge", on_bridge_stop_action, NULL);
  vibeos_menu_append_about (menu, &about_info);
  vibeos_menu_present (menu, button);
}

static void
refresh_list (void)
{
  if (!state.list)
    return;
  vibeos_card_list_remove_all (VIBEOS_CARD_LIST (state.list));

  Info *info = state.info;
  if (!info) {
    vibeos_card_list_add_group (VIBEOS_CARD_LIST (state.list), "eSIM");
    vibeos_card_list_append (VIBEOS_CARD_LIST (state.list),
                             vibeos_list_row_new ("No information", "The eSIM backend did not answer"));
    return;
  }

  vibeos_card_list_add_group (VIBEOS_CARD_LIST (state.list), "This eUICC");
  if (info->error && !info->installed) {
    GtkWidget *row = vibeos_list_row_new ("Not available", info->error);
    vibeos_card_list_append (VIBEOS_CARD_LIST (state.list), row);
  } else {
    GtkWidget *eid = vibeos_list_row_new ("EID", info->eid ? info->eid : "Not initialized");
    vibeos_card_list_append (VIBEOS_CARD_LIST (state.list), eid);
    GtkWidget *ident = vibeos_list_row_new ("Identity", info->identity ? info->identity : "—");
    vibeos_card_list_append (VIBEOS_CARD_LIST (state.list), ident);
    GtkWidget *active = vibeos_list_row_new ("Active profile",
                                             info->active_iccid ? info->active_iccid : "None");
    vibeos_card_list_append (VIBEOS_CARD_LIST (state.list), active);
  }

  vibeos_card_list_add_group (VIBEOS_CARD_LIST (state.list), "Profiles");
  if (info->profiles && info->profiles->len > 0) {
    for (guint i = 0; i < info->profiles->len; i++) {
      Profile *p = g_ptr_array_index (info->profiles, i);
      const char *title = (p->nickname && p->nickname[0]) ? p->nickname
                         : (p->name && p->name[0]) ? p->name : p->iccid;
      char *summary = g_strdup_printf ("%s · %s", p->state ? p->state : "UNKNOWN",
                                       p->iccid ? p->iccid : "");
      GtkWidget *row = vibeos_list_row_new (title, summary);
      vibeos_list_row_set_chevron (VIBEOS_LIST_ROW (row));
      g_object_set_data_full (G_OBJECT (row), "esim-iccid", g_strdup (p->iccid), g_free);
      g_signal_connect (row, "clicked", G_CALLBACK (on_profile_row), g_object_get_data (G_OBJECT (row), "esim-iccid"));
      vibeos_card_list_append (VIBEOS_CARD_LIST (state.list), row);
      g_free (summary);
    }
  } else {
    GtkWidget *empty = vibeos_list_row_new ("No profiles", "Download one from an SM-DP+ server");
    vibeos_card_list_append (VIBEOS_CARD_LIST (state.list), empty);
  }
  GtkWidget *download = vibeos_list_row_new ("Download a profile", "Enter an SM-DP+ server and matching ID");
  vibeos_list_row_set_chevron (VIBEOS_LIST_ROW (download));
  g_signal_connect (download, "clicked", G_CALLBACK (on_download_row), NULL);
  vibeos_card_list_append (VIBEOS_CARD_LIST (state.list), download);

  vibeos_card_list_add_group (VIBEOS_CARD_LIST (state.list), "Modem");
  char *bridge_summary;
  if (!info->remote_sim)
    bridge_summary = g_strdup ("Not supported by this modem");
  else if (info->bridge_running)
    bridge_summary = g_strdup_printf ("Running (pid %d)", info->bridge_pid);
  else
    bridge_summary = g_strdup ("Stopped — tap to start");
  GtkWidget *bridge = vibeos_list_row_new ("Remote SIM bridge", bridge_summary);
  vibeos_list_row_set_chevron (VIBEOS_LIST_ROW (bridge));
  g_signal_connect (bridge, "clicked", G_CALLBACK (on_bridge_row), NULL);
  vibeos_card_list_append (VIBEOS_CARD_LIST (state.list), bridge);
  g_free (bridge_summary);

  char *modem_summary;
  if (info->modem_state) {
    if (info->modem_operator)
      modem_summary = g_strdup_printf ("%s · %s", info->modem_state, info->modem_operator);
    else if (info->modem_failed)
      modem_summary = g_strdup_printf ("%s (%s)", info->modem_state, info->modem_failed);
    else
      modem_summary = g_strdup (info->modem_state);
  } else {
    modem_summary = g_strdup ("Not available");
  }
  GtkWidget *modem = vibeos_list_row_new ("Modem status", modem_summary);
  vibeos_card_list_append (VIBEOS_CARD_LIST (state.list), modem);
  g_free (modem_summary);
}

static void
on_startup (GApplication *app, gpointer data)
{
  vibeos_init ();
  state.info = NULL;
}

static void
on_activate (GApplication *app, gpointer data)
{
  if (!state.window) {
    GtkWidget *window = vibeos_window_new (GTK_APPLICATION (app));
    GtkWidget *root = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *bar = vibeos_top_bar_new (APP_NAME);
    GtkWidget *add = vibeos_top_bar_add_action (VIBEOS_TOP_BAR (bar), "list-add-symbolic");
    gtk_accessible_update_property (GTK_ACCESSIBLE (add),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL, "Download a profile", -1);
    g_signal_connect (add, "clicked", G_CALLBACK (on_download_action), NULL);

    GtkWidget *more = vibeos_top_bar_add_action (VIBEOS_TOP_BAR (bar), "vibeos-more-symbolic");
    gtk_accessible_update_property (GTK_ACCESSIBLE (more),
                                    GTK_ACCESSIBLE_PROPERTY_LABEL, "More options", -1);
    g_signal_connect (more, "clicked", G_CALLBACK (on_more), NULL);
    gtk_box_append (GTK_BOX (root), bar);

    state.list = vibeos_card_list_new ();
    vibeos_card_list_set_margins (VIBEOS_CARD_LIST (state.list), 8, 24);
    GtkWidget *clamp = vibeos_clamp_new (state.list, 720);
    GtkWidget *scroll = spongy_scroll_view_new ();
    spongy_scroll_view_set_child (SPONGY_SCROLL_VIEW (scroll), clamp);
    gtk_widget_set_vexpand (scroll, TRUE);
    gtk_box_append (GTK_BOX (root), scroll);

    vibeos_window_set_content (GTK_WINDOW (window), root);
    gtk_window_set_title (GTK_WINDOW (window), APP_NAME);
    state.window = window;

    state.snackbar = vibeos_snackbar_new ();
    gtk_overlay_add_overlay (vibeos_window_get_overlay (window), state.snackbar);

    refresh_info ();
    ensure_bridge ();
    refresh_info ();
  }
  gtk_window_present (GTK_WINDOW (state.window));
}

int
main (int argc, char **argv)
{
  g_autoptr (GtkApplication) app = gtk_application_new (APP_ID, G_APPLICATION_DEFAULT_FLAGS);
  g_signal_connect (app, "startup", G_CALLBACK (on_startup), NULL);
  g_signal_connect (app, "activate", G_CALLBACK (on_activate), NULL);
  return g_application_run (G_APPLICATION (app), argc, argv);
}
