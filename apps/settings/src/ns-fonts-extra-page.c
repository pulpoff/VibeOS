/* The Extra fonts page: see ns-fonts-extra-page.h. The helper does the checking and the writing, run as the user
 * (vibeos-fonts-extra list|scan|remove --json); the page shows what it says, in the user's language. */
#include "ns-fonts-extra-page.h"

#include <fontconfig/fontconfig.h>
#include <gio/gdesktopappinfo.h>
#include <json-glib/json-glib.h>
#include <pango/pangocairo.h>
#include <pango/pangofc-fontmap.h>

#define HELPER "vibeos-fonts-extra"
/* AlefAlefAlef's free Hebrew fonts are for users who register on its site, so the page only names the site: its home
 * page (its terms allow no deep links) */
#define ALEF_URL "https://alefalefalef.co.il/"

/* ---- the Font picker, told when the fonts change ---- */

typedef struct {
  GtkWidget *widget;
  void (*changed) (GtkWidget *widget);
} Watch;

static GPtrArray *watches;

static void
watch_gone (gpointer data, GObject *gone)
{
  for (guint i = 0; i < watches->len; i++)
    if ((GObject *) ((Watch *) watches->pdata[i])->widget == gone) {
      g_ptr_array_remove_index (watches, i);
      return;
    }
}

void
ns_fonts_extra_watch (GtkWidget *widget, void (*changed) (GtkWidget *widget))
{
  Watch *w = g_new0 (Watch, 1);

  if (!watches)
    watches = g_ptr_array_new_with_free_func (g_free);
  w->widget = widget;
  w->changed = changed;
  g_ptr_array_add (watches, w);
  g_object_weak_ref (G_OBJECT (widget), watch_gone, NULL);
}

/* fontconfig's fonts read again and the font map told, as GTK does when the session's fonts change, then the pickers
 * built again */
static void
fonts_changed (void)
{
  PangoFontMap *map = pango_cairo_font_map_get_default ();

  FcInitReinitialize ();
  if (PANGO_IS_FC_FONT_MAP (map))
    pango_fc_font_map_config_changed (PANGO_FC_FONT_MAP (map));
  for (guint i = 0; watches && i < watches->len; i++) {
    Watch *w = watches->pdata[i];
    w->changed (w->widget);
  }
}

gboolean
ns_fonts_extra_available (void)
{
  g_autofree char *path = g_find_program_in_path (HELPER);

  return path != NULL;
}

/* ---- the page ---- */

typedef struct {
  gatomicrefcount refs;
  gboolean      gone;       /* the page is closed: answers that come later are dropped */
  GtkWidget    *content;
  GtkWidget    *group;      /* the fonts' card */
  GtkWidget    *status;     /* what the last install or removal did */
  GFileMonitor *monitor;    /* Downloads, while the page is open */
  GCancellable *cancel;
  char         *downloads;
  JsonNode     *fonts;      /* the helper's list */
} Extra;

static Extra *
extra_ref (Extra *e)
{
  g_atomic_ref_count_inc (&e->refs);
  return e;
}

static void
extra_unref (Extra *e)
{
  if (!g_atomic_ref_count_dec (&e->refs))
    return;
  g_clear_object (&e->monitor);
  g_clear_object (&e->cancel);
  g_clear_pointer (&e->fonts, json_node_unref);
  g_free (e->downloads);
  g_free (e);
}

static void
page_closed (GtkWidget *page, Extra *e)
{
  e->gone = TRUE;
  g_cancellable_cancel (e->cancel);
  if (e->monitor)
    g_file_monitor_cancel (e->monitor);
}

/* the VibeOS Browser, or the default one where it is not there */
static void
open_in_browser (GtkWidget *widget, const char *uri)
{
  g_autoptr (GDesktopAppInfo) browser = g_desktop_app_info_new ("vibeos.Browser.desktop");
  g_autoptr (GdkAppLaunchContext) ctx = gdk_display_get_app_launch_context (gtk_widget_get_display (widget));
  GList uris = { (gpointer) uri, NULL, NULL };

  if (browser && g_app_info_launch_uris (G_APP_INFO (browser), &uris, G_APP_LAUNCH_CONTEXT (ctx), NULL))
    return;
  g_app_info_launch_default_for_uri_async (uri, G_APP_LAUNCH_CONTEXT (ctx), NULL, NULL, NULL);
}

static gboolean
link_activated (GtkLabel *label, const char *uri, gpointer data)
{
  open_in_browser (GTK_WIDGET (label), uri);
  return TRUE;
}

typedef void (*Answered) (Extra *e, JsonObject *answer);

typedef struct {
  Extra   *e;
  Answered done;
} Call;

static void
helper_done (GObject *source, GAsyncResult *res, gpointer data)
{
  Call *c = data;
  g_autofree char *out = NULL;
  g_autoptr (GError) err = NULL;
  g_autoptr (JsonParser) parser = json_parser_new ();

  if (g_subprocess_communicate_utf8_finish (G_SUBPROCESS (source), res, &out, NULL, &err) && !c->e->gone && out &&
      json_parser_load_from_data (parser, out, -1, NULL) && JSON_NODE_HOLDS_OBJECT (json_parser_get_root (parser)))
    c->done (c->e, json_node_get_object (json_parser_get_root (parser)));
  else if (err && !g_error_matches (err, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    g_warning ("%s: %s", HELPER, err->message);
  extra_unref (c->e);
  g_free (c);
}

/* the helper with `args` (and --json), its answer to `done` */
static void
helper (Extra *e, const char *const *args, Answered done)
{
  g_autoptr (GStrvBuilder) b = g_strv_builder_new ();
  g_auto (GStrv) argv = NULL;
  g_autoptr (GError) err = NULL;
  g_autoptr (GSubprocess) p = NULL;
  Call *c;

  g_strv_builder_add (b, HELPER);
  g_strv_builder_addv (b, (const char **) args);
  g_strv_builder_add (b, "--json");
  argv = g_strv_builder_end (b);
  p = g_subprocess_newv ((const char *const *) argv, G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_SILENCE,
                         &err);
  if (!p) {
    g_warning ("%s: %s", HELPER, err->message);
    return;
  }
  c = g_new0 (Call, 1);
  c->e = extra_ref (e);
  c->done = done;
  g_subprocess_communicate_utf8_async (p, NULL, e->cancel, helper_done, c);
}

static void fill (Extra *e);

static void
set_status (Extra *e, const char *text)
{
  gtk_label_set_text (GTK_LABEL (e->status), text);
  gtk_widget_set_visible (e->status, text && *text);
}

/* a font's object in the list, by its slug */
static JsonObject *
font_of (Extra *e, const char *slug)
{
  JsonArray *fonts = e->fonts ? json_object_get_array_member (json_node_get_object (e->fonts), "fonts") : NULL;

  for (guint i = 0; fonts && slug && i < json_array_get_length (fonts); i++) {
    JsonObject *f = json_array_get_object_element (fonts, i);
    if (!g_strcmp0 (json_object_get_string_member_with_default (f, "slug", ""), slug))
      return f;
  }
  return NULL;
}

/* what scan did: a line for each zip it took or refused; `asked`, Install downloaded font's (a zip that came in is
 * not said to be installed already, as a download can be seen more than once) */
static void
scanned (Extra *e, JsonObject *answer, gboolean asked)
{
  JsonArray *results = json_object_get_array_member (answer, "results");
  g_autoptr (GString) text = g_string_new (NULL);
  gboolean changed = FALSE;

  for (guint i = 0; results && i < json_array_get_length (results); i++) {
    JsonObject *r = json_array_get_object_element (results, i);
    const char *code = json_object_get_string_member_with_default (r, "code", "");
    const char *name = json_object_get_string_member_with_default (r, "name", "");
    g_autofree char *file = g_path_get_basename (json_object_get_string_member_with_default (r, "file", ""));
    g_autofree char *line = NULL;

    if (!g_strcmp0 (code, "installed")) {
      /* TRANSLATORS: %s is a font's name; Font is the choice of the font on Wallpaper and style */
      line = g_strdup_printf (_("%s is installed. Pick it under Font."), name);
      changed = TRUE;
    } else if (!g_strcmp0 (code, "already")) {
      if (!asked)
        continue;
      line = g_strdup_printf (_("%s is already installed."), name);
    }
    else if (!g_strcmp0 (code, "failed"))
      /* TRANSLATORS: a font's name, then why it could not be written (the system's message) */
      line = g_strdup_printf (_("%s could not be installed: %s"), name,
                              json_object_get_string_member_with_default (r, "detail", ""));
    else
      /* TRANSLATORS: a font's name, then the downloaded file's name: a zip that is not the font VibeOS checked */
      line = g_strdup_printf (_("%s was not installed: %s is not the zip VibeOS checked."), *name ? name : file, file);
    if (text->len)
      g_string_append_c (text, '\n');
    g_string_append (text, line);
  }
  if (text->len)
    set_status (e, text->str);
  else if (asked)
    set_status (e, _("No zip of these fonts is in Downloads yet. Get one from FontSpace first."));
  if (changed) {
    fonts_changed ();
    fill (e);
  }
}

static void
scanned_asked (Extra *e, JsonObject *answer)
{
  scanned (e, answer, TRUE);
}

static void
scanned_seen (Extra *e, JsonObject *answer)
{
  scanned (e, answer, FALSE);
}

static void
install_clicked (GtkWidget *row, gpointer data)
{
  Extra *e = data;
  const char *args[] = { "scan", e->downloads, NULL };

  helper (e, args, scanned_asked);
}

/* a zip that came into Downloads while the page is open */
static void
downloads_changed (GFileMonitor *m, GFile *file, GFile *other, GFileMonitorEvent event, gpointer data)
{
  Extra *e = data;
  GFile *f = event == G_FILE_MONITOR_EVENT_RENAMED ? other : file;
  g_autofree char *path = NULL;
  g_autofree char *lower = NULL;

  if (e->gone || !f || (event != G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT && event != G_FILE_MONITOR_EVENT_MOVED_IN &&
                        event != G_FILE_MONITOR_EVENT_RENAMED))
    return;
  path = g_file_get_path (f);
  lower = path ? g_utf8_strdown (path, -1) : NULL;
  if (lower && g_str_has_suffix (lower, ".zip")) {
    const char *args[] = { "scan", path, NULL };
    helper (e, args, scanned_seen);
  }
}

static void
removed (Extra *e, JsonObject *answer)
{
  JsonArray *gone = json_object_get_array_member (answer, "removed");
  g_autoptr (GSettings) ui = ns_settings ("vibeos.Interface");
  g_autofree char *now = ui && ns_has_key (ui, "font") ? g_settings_get_string (ui, "font") : NULL;

  for (guint i = 0; gone && i < json_array_get_length (gone); i++) {
    JsonObject *f = font_of (e, json_array_get_string_element (gone, i));
    JsonArray *families = f && json_object_has_member (f, "families") ? json_object_get_array_member (f, "families") : NULL;
    g_autofree char *line = NULL;

    /* the font picked goes with it: the system's again, as Font's System sets it (ns-pages.c font_toggled) */
    for (guint j = 0; now && families && j < json_array_get_length (families); j++)
      if (!g_strcmp0 (now, json_array_get_string_element (families, j))) {
        g_autoptr (GSettings) iface = ns_settings ("org.gnome.desktop.interface");
        g_settings_set_string (ui, "font", "system");
        if (iface && ns_has_key (iface, "font-name"))
          g_settings_reset (iface, "font-name");
      }
    /* TRANSLATORS: %s is a font's name */
    line = g_strdup_printf (_("%s is removed."), f ? json_object_get_string_member_with_default (f, "name", "") : "");
    set_status (e, line);
  }
  fonts_changed ();
  fill (e);
}

static void
remove_clicked (GtkButton *b, Extra *e)
{
  const char *args[] = { "remove", g_object_get_data (G_OBJECT (b), "ns-slug"), NULL };

  helper (e, args, removed);
}

static void
get_clicked (GtkButton *b, Extra *e)
{
  open_in_browser (GTK_WIDGET (b), g_object_get_data (G_OBJECT (b), "ns-page"));
}

static GtkWidget *
text (const char *s, const char *css_class)
{
  GtkWidget *l = gtk_label_new (s);

  gtk_label_set_wrap (GTK_LABEL (l), TRUE);
  gtk_label_set_xalign (GTK_LABEL (l), 0);
  gtk_widget_add_css_class (l, css_class);
  return l;
}

/* one font: its name (in its own face once installed), its designer, its licence, whether it is installed, Get from
 * FontSpace and, installed, Remove */
static GtkWidget *
font_row (Extra *e, JsonObject *f)
{
  gboolean on = json_object_get_boolean_member_with_default (f, "installed", FALSE);
  JsonArray *families = json_object_has_member (f, "families") ? json_object_get_array_member (f, "families") : NULL;
  const char *family = on && families && json_array_get_length (families) ? json_array_get_string_element (families, 0)
                                                                         : NULL;
  GtkWidget *v = gtk_box_new (GTK_ORIENTATION_VERTICAL, 2);
  GtkWidget *name = text (json_object_get_string_member_with_default (f, "name", ""), "vibeos-list-row-title");
  /* side by side where they fit, else one under the other (a wide face picked as the system's) */
  GtkWidget *buttons = gtk_flow_box_new ();
  GtkWidget *get = ns_button_new (_("Get from FontSpace"), !on);
  g_autofree char *by = NULL;

  if (family) {
    PangoAttrList *attrs = pango_attr_list_new ();
    pango_attr_list_insert (attrs, pango_attr_family_new (family));
    gtk_label_set_attributes (GTK_LABEL (name), attrs);
    pango_attr_list_unref (attrs);
  }
  gtk_box_append (GTK_BOX (v), name);
  /* TRANSLATORS: %s is a font's designer (a person or a foundry, as they name themselves) */
  by = g_strdup_printf (_("By %s"), json_object_get_string_member_with_default (f, "designer", ""));
  gtk_box_append (GTK_BOX (v), text (by, "vibeos-list-row-summary"));
  gtk_box_append (GTK_BOX (v), text (_("Free for personal, non-commercial use only"), "vibeos-list-row-summary"));
  gtk_box_append (GTK_BOX (v), text (on ? _("Installed") : _("Not installed"), "vibeos-list-row-summary"));
  gtk_flow_box_set_selection_mode (GTK_FLOW_BOX (buttons), GTK_SELECTION_NONE);
  gtk_flow_box_set_max_children_per_line (GTK_FLOW_BOX (buttons), 2);
  gtk_flow_box_set_column_spacing (GTK_FLOW_BOX (buttons), 8);
  gtk_flow_box_set_row_spacing (GTK_FLOW_BOX (buttons), 8);
  gtk_widget_set_halign (buttons, GTK_ALIGN_START);
  gtk_widget_set_margin_top (buttons, 8);
  g_object_set_data_full (G_OBJECT (get), "ns-page", g_strdup (json_object_get_string_member_with_default (f, "page", "")),
                          g_free);
  g_signal_connect (get, "clicked", G_CALLBACK (get_clicked), e);
  gtk_flow_box_append (GTK_FLOW_BOX (buttons), get);
  if (on) {
    GtkWidget *rm = ns_button_new (_("Remove"), FALSE);
    g_object_set_data_full (G_OBJECT (rm), "ns-slug", g_strdup (json_object_get_string_member_with_default (f, "slug", "")),
                            g_free);
    g_signal_connect (rm, "clicked", G_CALLBACK (remove_clicked), e);
    gtk_flow_box_append (GTK_FLOW_BOX (buttons), rm);
  }
  gtk_box_append (GTK_BOX (v), buttons);
  return v;
}

static void
listed (Extra *e, JsonObject *answer)
{
  JsonArray *fonts = json_object_get_array_member (answer, "fonts");

  g_clear_pointer (&e->fonts, json_node_unref);
  e->fonts = json_node_init_object (json_node_alloc (), answer);
  ns_group_clear (e->group);
  for (guint i = 0; fonts && i < json_array_get_length (fonts); i++)
    ns_row_widget (e->group, NULL, font_row (e, json_array_get_object_element (fonts, i)));
}

static void
fill (Extra *e)
{
  const char *args[] = { "list", NULL };

  helper (e, args, listed);
}

void
ns_page_extra_fonts (GtkWidget *row, gpointer data)
{
  GtkWidget *c;
  NsPage *page = ns_page_new (_("Extra fonts"), &c);
  Extra *e = g_new0 (Extra, 1);
  const char *dl = g_get_user_special_dir (G_USER_DIRECTORY_DOWNLOAD);
  g_autoptr (GFile) dir = NULL;
  GtkWidget *g, *foot;
  g_autofree char *more = NULL;

  g_atomic_ref_count_init (&e->refs);
  e->cancel = g_cancellable_new ();
  e->content = c;
  /* where the Browser puts what it downloads (nb-app.c) */
  e->downloads = dl ? g_strdup (dl) : g_build_filename (g_get_home_dir (), "Downloads", NULL);
  ns_note (c, _("These fonts are free for personal, non-commercial use only: commercial use needs a licence from "
                "their designers. VibeOS may not pass them on, so get each one from its page on FontSpace in the "
                "Browser. Once its zip is in Downloads, Settings checks it and installs it."));
  e->group = ns_group (c, NULL);
  g = ns_group (c, NULL);
  ns_row_button (g, _("Install downloaded font"), FALSE, install_clicked, e);
  e->status = ns_note (c, "");
  /* a downloaded file's name, which it shows, may have no space or hyphen to break at
   * ("SpaceQuestFontCopy2.zip"): broken anywhere then, so that it never makes the page wider than the phone */
  gtk_label_set_wrap_mode (GTK_LABEL (e->status), PANGO_WRAP_WORD_CHAR);
  gtk_widget_set_visible (e->status, FALSE);
  /* TRANSLATORS: before a link to alefalefalef.co.il, a site whose free Hebrew fonts each user downloads there */
  more = g_markup_printf_escaped ("%s <a href=\"%s\">alefalefalef.co.il</a>", _("More Hebrew fonts:"), ALEF_URL);
  foot = ns_footnote (c, "");
  gtk_label_set_markup (GTK_LABEL (foot), more);
  g_signal_connect (foot, "activate-link", G_CALLBACK (link_activated), NULL);

  g_mkdir_with_parents (e->downloads, 0755);
  dir = g_file_new_for_path (e->downloads);
  e->monitor = g_file_monitor_directory (dir, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
  if (e->monitor)
    g_signal_connect (e->monitor, "changed", G_CALLBACK (downloads_changed), e);
  g_signal_connect (page, "destroy", G_CALLBACK (page_closed), e);
  g_object_set_data_full (G_OBJECT (page), "ns-extra-fonts", e, (GDestroyNotify) extra_unref);
  fill (e);
  ns_push (page);
}
