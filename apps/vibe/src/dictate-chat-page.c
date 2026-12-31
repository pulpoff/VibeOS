/* dictate-chat-page: see dictate-chat-page.h. */
#include "dictate-chat-page.h"
#include "dictate-check.h"
#include "dictate-chip.h"
#include "dictate-download-dialog.h"
#include "dictate-provider.h"
#include "dictate-settings-rows.h"

#include <glib/gi18n.h>
#include <string.h>

#define REMOVE        200
#define STOP          201
#define FIRST_CHOICE  100

typedef struct {
  GtkWidget *window, *page, *cards;
  GtkWidget *steps[DICTATE_CHECK_N_STEPS];  /* the test's rows, while there are any */
  GtkWidget *test, *test_label;
  DictateCheckState states[DICTATE_CHECK_N_STEPS];
  char *details[DICTATE_CHECK_N_STEPS];
  gboolean tested;              /* there is something of a test to show */
  GCancellable *checking;       /* the test under way, or NULL */
  GCancellable *listing;        /* the models being asked for, or NULL */
  DictateChip *chip;            /* the models on the phone's own chip */
  gulong chip_changed, chip_failed;
  gboolean choose_chip;         /* its model was downloaded to be chosen: as soon as it is ready */
  GtkWidget *chip_rows[2];      /* the rows that say how far its models are (CHIP_IDS), while there are any */
  DictateChipState chip_states[2];
  gboolean chip_here;           /* as the rows have it */
} Page;

static const char *const STEP_TITLES[] = {
  N_("Server"), N_("Model"), N_("Replies"), N_("Uses the phone's tools"),
};

/* the models on the phone's own chip: what answers, and what looks at pictures */
static const char *const CHIP_IDS[] = { DICTATE_CHIP_WORDS, DICTATE_CHIP_EYES };

/* something of it was changed or tested since the window asked (dictate_chat_changed ()) */
static gboolean changed;

static void show (Page *p);
static void check_start (Page *p);
static void address_dialog (Page *p, const DictateProvider *provider, const char *typed, gboolean wrong);
static void key_dialog (Page *p, const DictateProvider *provider);

static const char *
name_of (const DictateProvider *provider)
{
  /* TRANSLATORS: whose model Vibe chats with: the one that runs on this phone itself */
  return !provider ? "VibeOS" : provider->chip ? _("This phone") : provider->own ? _("My own server") : provider->name;
}

char *
dictate_chat_summary (void)
{
  const DictateProvider *provider = dictate_provider_chosen ();

  if (provider && provider->chip)
    return g_strdup (_("Vibe's answers are made on this phone"));
  /* TRANSLATORS: %s is whose model it is: VibeOS, GLM, My own server */
  return g_strdup_printf (_("Vibe chats with %s"), name_of (provider));
}

gboolean
dictate_chat_changed (void)
{
  gboolean was = changed;

  changed = FALSE;
  return was;
}

/* the address, once one was given: the usual one is this phone's own, where a server is only through a tunnel */
static char *
address_of (const DictateProvider *provider)
{
  g_autofree char *url = dictate_provider_url (provider);

  return g_strcmp0 (url, provider->url) ? g_steal_pointer (&url) : NULL;
}

static Page *
page_of (GtkWidget *page)
{
  return page ? g_object_get_data (G_OBJECT (page), "dictate-chat") : NULL;
}

static void
weak_free (gpointer data)
{
  GtkWidget **weak = data;

  g_clear_weak_pointer (weak);
  g_free (weak);
}

/* a dialog's page, which may have gone before it is answered */
static void
dialog_for (VibeosDialog *dialog, Page *p, const DictateProvider *provider)
{
  GtkWidget **weak = g_new0 (GtkWidget *, 1);

  g_set_weak_pointer (weak, p->page);
  g_object_set_data_full (G_OBJECT (dialog), "dictate-page", weak, weak_free);
  g_object_set_data (G_OBJECT (dialog), "dictate-provider", (gpointer) provider);
}

static Page *
dialog_page (VibeosDialog *dialog)
{
  GtkWidget **weak = g_object_get_data (G_OBJECT (dialog), "dictate-page");

  return page_of (*weak);
}

/* what was tested is not what there is now */
static void
forget_test (Page *p)
{
  if (p->checking)
    g_cancellable_cancel (p->checking);
  g_clear_object (&p->checking);
  p->tested = FALSE;
  for (guint i = 0; i < DICTATE_CHECK_N_STEPS; i++)
    {
      p->states[i] = DICTATE_CHECK_WAITING;
      g_clear_pointer (&p->details[i], g_free);
    }
}

static gboolean
kept (Page *p, gboolean ok, GError *error)
{
  if (!ok)
    dictate_settings_failed (p->window, _("The change was not saved"), error->message);
  changed |= ok;
  return ok;
}

static void
choose (Page *p, const DictateProvider *provider)
{
  g_autoptr (GError) error = NULL;

  kept (p, dictate_provider_choose (provider, &error), error);
  forget_test (p);
  show (p);
}

/* ---------------- something typed ---------------- */

/* a dialog with one text field; its text is for `answered`, as the dialog's response comes */
static void
entry_dialog (Page *p, const DictateProvider *provider, const char *title, const char *text, const char *placeholder,
              const char *had, GtkInputPurpose purpose, gboolean removable, GCallback answered)
{
  VibeosDialog *dialog = vibeos_dialog_new (title);
  GtkWidget *entry = gtk_entry_new ();
  GtkInputHints hints = GTK_INPUT_HINT_NO_SPELLCHECK | GTK_INPUT_HINT_NO_EMOJI | GTK_INPUT_HINT_LOWERCASE;

  if (purpose == GTK_INPUT_PURPOSE_PASSWORD)
    {
      hints = GTK_INPUT_HINT_NO_SPELLCHECK | GTK_INPUT_HINT_NO_EMOJI | GTK_INPUT_HINT_PRIVATE;
      gtk_entry_set_visibility (GTK_ENTRY (entry), FALSE);
    }
  vibeos_dialog_set_message (dialog, text);
  gtk_entry_set_input_purpose (GTK_ENTRY (entry), purpose);
  gtk_entry_set_input_hints (GTK_ENTRY (entry), hints);
  gtk_entry_set_placeholder_text (GTK_ENTRY (entry), placeholder);
  gtk_editable_set_text (GTK_EDITABLE (entry), had ? had : "");
  gtk_widget_add_css_class (entry, "vibeos-entry");
  gtk_accessible_update_property (GTK_ACCESSIBLE (entry), GTK_ACCESSIBLE_PROPERTY_LABEL, title, -1);
  vibeos_dialog_set_content (dialog, entry);
  if (removable)
    vibeos_dialog_add_button (dialog, _("Remove"), REMOVE);
  vibeos_dialog_add_button (dialog, _("Cancel"), VIBEOS_RESPONSE_CANCEL);
  vibeos_dialog_add_button (dialog, _("Save"), VIBEOS_RESPONSE_OK);
  dialog_for (dialog, p, provider);
  g_object_set_data_full (G_OBJECT (dialog), "dictate-entry", g_object_ref (entry), g_object_unref);
  g_signal_connect (dialog, "response", answered, NULL);
  vibeos_dialog_present (dialog, p->window);
  gtk_widget_grab_focus (entry);
}

static char *
typed_in (VibeosDialog *dialog)
{
  GtkEditable *entry = g_object_get_data (G_OBJECT (dialog), "dictate-entry");

  return g_strstrip (g_strdup (gtk_editable_get_text (entry)));
}

/* `name` kept for the provider, which Vibe then chats with, and the connection tested: the one thing to know next */
static void
keep_and_test (Page *p, const DictateProvider *provider, const char *name, const char *value)
{
  g_autoptr (GError) error = NULL;

  if (!kept (p, dictate_provider_set (provider, name, value, &error), error))
    return;
  choose (p, provider);
  if (dictate_provider_ready (provider))
    check_start (p);
}

static void
on_address (VibeosDialog *dialog, int response, gpointer data)
{
  const DictateProvider *provider = g_object_get_data (G_OBJECT (dialog), "dictate-provider");
  g_autofree char *typed = typed_in (dialog);
  g_autofree char *url = dictate_provider_clean_url (typed);
  Page *p = dialog_page (dialog);

  if (!p || response != VIBEOS_RESPONSE_OK)
    return;
  if (url)
    keep_and_test (p, provider, "url", url);
  else
    address_dialog (p, provider, typed, TRUE);
}

static void
address_dialog (Page *p, const DictateProvider *provider, const char *typed, gboolean wrong)
{
  g_autofree char *had = typed ? g_strdup (typed) : address_of (provider);

  entry_dialog (p, provider, _("Server address"),
                wrong ? _("That is not an address. Type it like 192.168.1.20 or mac.local:8000.")
                      : _("Your computer's address on this network. Port 8000 is used if you give none.\n\nds4-server "
                          "has no password, and what Vibe reads goes to it unencrypted: use a network you trust."),
                "192.168.1.20", had, GTK_INPUT_PURPOSE_URL, FALSE, G_CALLBACK (on_address));
}

static void
on_key (VibeosDialog *dialog, int response, gpointer data)
{
  const DictateProvider *provider = g_object_get_data (G_OBJECT (dialog), "dictate-provider");
  g_autofree char *key = typed_in (dialog);
  g_autoptr (GError) error = NULL;
  Page *p = dialog_page (dialog);

  if (!p)
    return;
  if (response == REMOVE && kept (p, dictate_provider_set (provider, "key", NULL, &error), error))
    /* an account without its key cannot be asked: back to VibeOS */
    choose (p, provider->own ? provider : NULL);
  else if (response == VIBEOS_RESPONSE_OK && *key)
    keep_and_test (p, provider, "key", key);
}

/* the user's API key, and before it is given, what giving it means */
static void
key_dialog (Page *p, const DictateProvider *provider)
{
  /* TRANSLATORS: a dialog's title; %s is a model's maker: Claude, OpenAI */
  g_autofree char *title = provider->own ? g_strdup (_("API key")) : g_strdup_printf (_("Your %s key"), provider->name);
  g_autofree char *had = dictate_provider_key (provider);
  g_autofree char *text = provider->own
    ? g_strdup (_("Only if your server asks for one. ds4-server does not."))
    /* TRANSLATORS: the first %s is a company: Anthropic; the second a website: platform.claude.com */
    : g_strdup_printf (_("What you ask Vibe, and what Vibe reads on the phone to answer, will go to %s under your own "
                         "account, which pays for it. Their terms apply.\n\nGet a key at %s."),
                       provider->company, provider->keys_at);

  entry_dialog (p, provider, title, text, _("Paste the API key"), NULL, GTK_INPUT_PURPOSE_PASSWORD, had != NULL,
                G_CALLBACK (on_key));
}

/* ---------------- the model, and the session ---------------- */

static void
on_model_typed (VibeosDialog *dialog, int response, gpointer data)
{
  g_autofree char *model = typed_in (dialog);
  Page *p = dialog_page (dialog);

  if (p && response == VIBEOS_RESPONSE_OK && *model)
    keep_and_test (p, g_object_get_data (G_OBJECT (dialog), "dictate-provider"), "model", model);
}

static void
on_choice_row (VibeosPressable *row, VibeosDialog *dialog)
{
  vibeos_dialog_respond (dialog, FIRST_CHOICE + GPOINTER_TO_INT (g_object_get_data (G_OBJECT (row), "dictate-index")));
}

static void
on_choice (VibeosDialog *dialog, int response, gpointer data)
{
  const DictateProvider *provider = g_object_get_data (G_OBJECT (dialog), "dictate-provider");
  const char *name = g_object_get_data (G_OBJECT (dialog), "dictate-name");
  GStrv values = g_object_get_data (G_OBJECT (dialog), "dictate-values");
  g_autoptr (GError) error = NULL;
  Page *p = dialog_page (dialog);

  if (!p || response < FIRST_CHOICE || response - FIRST_CHOICE >= (int) g_strv_length (values))
    return;
  /* a session has nothing to test: the server is the same */
  if (g_str_equal (name, "model"))
    keep_and_test (p, provider, name, values[response - FIRST_CHOICE]);
  else if (kept (p, dictate_provider_set (provider, name, values[response - FIRST_CHOICE], &error), error))
    show (p);
}

/* one of `values` for the provider's `name` ("model", "session"), `current` marked, under `about` (or NULL) */
static void
choice_dialog (Page *p, const DictateProvider *provider, const char *title, const char *about, const char *name,
               const char *const *values, const char *current)
{
  VibeosDialog *dialog = vibeos_dialog_new (title);
  GtkWidget *list = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  GtkWidget *scroll = gtk_scrolled_window_new ();

  for (guint i = 0; values[i]; i++)
    {
      gboolean used = !g_strcmp0 (values[i], current);
      GtkWidget *box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
      GtkWidget *mark = gtk_image_new_from_icon_name (used ? "dictate-radio-on-symbolic" : "dictate-radio-off-symbolic");
      GtkWidget *text = gtk_label_new (values[i]);
      GtkWidget *row = g_object_new (VIBEOS_TYPE_PRESSABLE, "accessible-role", GTK_ACCESSIBLE_ROLE_RADIO, NULL);

      gtk_image_set_pixel_size (GTK_IMAGE (mark), 24);
      gtk_widget_add_css_class (mark, "dictate-radio");
      if (used)
        gtk_widget_add_css_class (mark, "dictate-radio-checked");
      gtk_box_append (GTK_BOX (box), mark);
      gtk_label_set_xalign (GTK_LABEL (text), 0);
      gtk_label_set_wrap (GTK_LABEL (text), TRUE);
      gtk_label_set_wrap_mode (GTK_LABEL (text), PANGO_WRAP_WORD_CHAR);
      gtk_widget_set_hexpand (text, TRUE);
      gtk_box_append (GTK_BOX (box), text);
      vibeos_pressable_set_child (VIBEOS_PRESSABLE (row), box);
      gtk_accessible_update_property (GTK_ACCESSIBLE (row), GTK_ACCESSIBLE_PROPERTY_LABEL, values[i], -1);
      gtk_accessible_update_state (GTK_ACCESSIBLE (row), GTK_ACCESSIBLE_STATE_CHECKED,
                                   used ? GTK_ACCESSIBLE_TRISTATE_TRUE : GTK_ACCESSIBLE_TRISTATE_FALSE, -1);
      gtk_widget_add_css_class (row, "dictate-dialog-item");
      vibeos_pressable_set_ripple (VIBEOS_PRESSABLE (row), VIBEOS_RIPPLE_BOUNDED, 0);
      g_object_set_data (G_OBJECT (row), "dictate-index", GINT_TO_POINTER (i));
      g_signal_connect (row, "clicked", G_CALLBACK (on_choice_row), dialog);
      gtk_box_append (GTK_BOX (list), row);
    }
  gtk_widget_add_css_class (list, "dictate-dialog-list");
  gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_propagate_natural_height (GTK_SCROLLED_WINDOW (scroll), TRUE);
  gtk_scrolled_window_set_max_content_height (GTK_SCROLLED_WINDOW (scroll), 360);
  gtk_scrolled_window_set_child (GTK_SCROLLED_WINDOW (scroll), list);
  if (about)
    vibeos_dialog_set_message (dialog, about);
  vibeos_dialog_set_content (dialog, scroll);
  vibeos_dialog_add_button (dialog, _("Cancel"), VIBEOS_RESPONSE_CANCEL);
  dialog_for (dialog, p, provider);
  g_object_set_data (G_OBJECT (dialog), "dictate-name", (gpointer) name);
  g_object_set_data_full (G_OBJECT (dialog), "dictate-values", g_strdupv ((GStrv) values), (GDestroyNotify) g_strfreev);
  g_signal_connect (dialog, "response", G_CALLBACK (on_choice), NULL);
  vibeos_dialog_present (dialog, p->window);
}

static void
models_thread (GTask *task, gpointer source, gpointer data, GCancellable *cancellable)
{
  GError *error = NULL;
  GStrv models = dictate_check_models (data, cancellable, &error);

  if (models)
    g_task_return_pointer (task, models, (GDestroyNotify) g_strfreev);
  else
    g_task_return_error (task, error);
}

static void
on_models (GObject *source, GAsyncResult *result, gpointer data)
{
  const DictateProvider *provider = g_task_get_task_data (G_TASK (result));
  gboolean stopped = g_cancellable_is_cancelled (g_task_get_cancellable (G_TASK (result)));
  g_autoptr (GError) error = NULL;
  g_auto (GStrv) models = g_task_propagate_pointer (G_TASK (result), &error);
  Page *p = data;

  /* the page has gone, or another is asked for */
  if (stopped)
    return;
  g_clear_object (&p->listing);
  show (p);
  if (models)
    {
      g_autofree char *current = dictate_provider_model (provider);

      choice_dialog (p, provider, _("Model"), NULL, "model", (const char *const *) models, current);
    }
  else
    {
      /* no list: its name can still be typed */
      g_autofree char *had = dictate_provider_model (provider);

      entry_dialog (p, provider, _("Model"), error->message, provider->model, had, GTK_INPUT_PURPOSE_FREE_FORM, FALSE,
                    G_CALLBACK (on_model_typed));
    }
}

static void
on_model (VibeosListRow *row, Page *p)
{
  const DictateProvider *provider = dictate_provider_chosen ();
  g_autoptr (GTask) task = NULL;

  if (!provider || p->listing)
    return;
  p->listing = g_cancellable_new ();
  task = g_task_new (NULL, p->listing, on_models, p);
  g_task_set_task_data (task, (gpointer) provider, NULL);
  g_task_run_in_thread (task, models_thread);
  show (p);
}

/* the phone's place on a server that keeps several conversations ready: a number each, easy to tell apart */
static void
on_session (VibeosListRow *row, Page *p)
{
  static const char *const numbers[] = { "1", "2", "3", "4", "5", "6", "7", "8", NULL };
  const DictateProvider *provider = dictate_provider_chosen ();
  g_autofree char *current = provider ? dictate_provider_session (provider) : NULL;

  G_STATIC_ASSERT (G_N_ELEMENTS (numbers) == DICTATE_PROVIDER_SESSIONS + 1);
  if (current)
    /* TRANSLATORS: a session is a place in the server's memory, where a phone's conversation is kept ready */
    choice_dialog (p, provider, _("Session"),
                   _("Your server keeps one conversation ready for each number. Give every phone its own, so that "
                     "none has to wait while another's is read again."), "session", numbers, current);
}

/* ---------------- the test ---------------- */

typedef struct {
  Page *page;                   /* not to be touched once `cancellable` is */
  GCancellable *cancellable;
  const DictateProvider *provider;
  /* a step's news on its way to the main loop; the test's end when `done` */
  DictateCheckStep step;
  DictateCheckState state;
  char *detail;
  gboolean done, good;
} News;

static News *
news_new (const News *of)
{
  News *n = g_new0 (News, 1);

  n->page = of->page;
  n->provider = of->provider;
  n->cancellable = g_object_ref (of->cancellable);
  return n;
}

static void
news_free (gpointer data)
{
  News *n = data;

  g_object_unref (n->cancellable);
  g_free (n->detail);
  g_free (n);
}

/* a step as its state has it: a mark and words, never a colour alone */
static void
show_step (Page *p, guint i)
{
  static const char *const said[] = { N_("Not tested"), N_("Testing"), N_("Works"), N_("Works in part"),
                                      N_("Does not work") };
  DictateCheckState state = p->states[i];
  VibeosListRow *row = VIBEOS_LIST_ROW (p->steps[i]);
  const char *detail = p->details[i] ? p->details[i] : _(said[state]);
  g_autofree char *spoken = p->details[i] ? g_strdup_printf ("%s. %s", _(said[state]), detail) : g_strdup (detail);
  gboolean good = state == DICTATE_CHECK_GOOD, bad = state == DICTATE_CHECK_BAD;
  GdkRGBA fill = vibeos_color (good ? VIBEOS_PRIMARY_CONTAINER : bad ? VIBEOS_ERROR_CONTAINER
                               : state == DICTATE_CHECK_WARNING ? VIBEOS_TERTIARY_CONTAINER
                                                                : VIBEOS_SURFACE_CONTAINER_HIGHEST);
  GdkRGBA glyph = vibeos_color (good ? VIBEOS_ON_PRIMARY_CONTAINER : bad ? VIBEOS_ON_ERROR_CONTAINER
                                : state == DICTATE_CHECK_WARNING ? VIBEOS_ON_TERTIARY_CONTAINER
                                                                 : VIBEOS_ON_SURFACE_VARIANT);

  vibeos_list_row_set_icon_circle (row, good ? "dictate-check-symbolic" : bad ? "dictate-close-symbolic"
                                        : state == DICTATE_CHECK_WARNING ? "vibe-warning-symbolic"
                                        : state == DICTATE_CHECK_RUNNING ? "vibe-band-working-symbolic"
                                                                         : "dictate-radio-off-symbolic",
                                   &fill, &glyph);
  vibeos_list_row_set_summary (row, detail);
  vibeos_list_row_set_description (row, spoken);
}

static void
show_test_button (Page *p)
{
  const char *label = p->checking ? _("Stop the test") : _("Test connection");

  gtk_label_set_text (GTK_LABEL (p->test_label), label);
  gtk_accessible_update_property (GTK_ACCESSIBLE (p->test), GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
}

static gboolean
on_news (gpointer data)
{
  News *n = data;
  Page *p = n->page;

  if (g_cancellable_is_cancelled (n->cancellable))
    return G_SOURCE_REMOVE;
  if (n->done)
    {
      g_clear_object (&p->checking);
      show_test_button (p);
      gtk_accessible_announce (GTK_ACCESSIBLE (p->page), n->good ? _("The test is done: Vibe can chat with it.")
                                                                 : _("The test failed."),
                               GTK_ACCESSIBLE_ANNOUNCEMENT_PRIORITY_MEDIUM);
      return G_SOURCE_REMOVE;
    }
  p->states[n->step] = n->state;
  g_free (p->details[n->step]);
  p->details[n->step] = g_steal_pointer (&n->detail);
  show_step (p, n->step);
  return G_SOURCE_REMOVE;
}

static void
on_check_step (DictateCheckStep step, DictateCheckState state, const char *detail, gpointer data)
{
  News *n = news_new (data);

  n->step = step;
  n->state = state;
  n->detail = g_strdup (detail);
  g_idle_add_full (G_PRIORITY_DEFAULT, on_news, n, news_free);
}

static gpointer
check_thread (gpointer data)
{
  News *run = data, *end = news_new (run);

  end->good = dictate_check_run (run->provider, on_check_step, run, run->cancellable);
  end->done = TRUE;
  g_idle_add_full (G_PRIORITY_DEFAULT, on_news, end, news_free);
  news_free (run);
  return NULL;
}

static void
check_start (Page *p)
{
  const DictateProvider *provider = dictate_provider_chosen ();
  News run = { .page = p, .provider = provider };

  if (!provider)
    return;
  forget_test (p);
  p->tested = changed = TRUE;
  p->checking = run.cancellable = g_cancellable_new ();
  show (p);
  g_thread_unref (g_thread_new ("vibe-check", check_thread, news_new (&run)));
}

static void
on_test (VibeosPressable *button, Page *p)
{
  if (p->checking)
    {
      forget_test (p);
      show (p);
    }
  else
    check_start (p);
}

/* ---------------- this phone's own chip ---------------- */

static const char *
chip_id_of (gpointer object)
{
  return g_object_get_data (G_OBJECT (object), "dictate-chip");
}

static void
on_chip_response (VibeosDialog *dialog, int response, gpointer data)
{
  const char *id = chip_id_of (dialog);
  Page *p = dialog_page (dialog);
  g_autoptr (GError) error = NULL;

  if (response == VIBEOS_RESPONSE_OK)
    {
      /* (the download goes on without the page) */
      if (p && g_object_get_data (G_OBJECT (dialog), "dictate-choose"))
        p->choose_chip = TRUE;
      dictate_chip_download (dictate_chip_get_default (), id);
    }
  else if (response == STOP)
    /* (nothing, if it is all there by now) */
    dictate_chip_cancel (dictate_chip_get_default (), id);
  else if (response == REMOVE && !dictate_chip_remove (dictate_chip_get_default (), id, &error) && p)
    dictate_settings_failed (p->window, _("The model was not removed"), error->message);
  else if (response == REMOVE && p && g_str_equal (id, DICTATE_CHIP_WORDS)
           && dictate_provider_chosen () && dictate_provider_chosen ()->chip)
    /* nothing left to answer with: back to VibeOS */
    choose (p, NULL);
}

/* what the model is, where it comes from, and what can be done with it as it is */
static VibeosDialog *
chip_dialog_new (const char *id)
{
  const DictatePack *pack = dictate_chip_pack (id);
  DictateChipState state = dictate_chip_get_state (dictate_chip_get_default (), id);
  gboolean words = g_str_equal (id, DICTATE_CHIP_WORDS);
  g_autofree char *size = g_format_size (dictate_pack_size (pack)), *host = dictate_pack_host (pack);
  /* TRANSLATORS: a dialog's title; %s is a model's name (LFM3 1.7B) */
  g_autofree char *title = state == DICTATE_CHIP_ABSENT ? g_strdup_printf (C_("model", "Download %s?"), pack->title)
                                                        : g_strdup (pack->title);
  const char *what = words ? _("Vibe's answers are then made on this phone by its own chip, even without the internet. "
                               "What you say stays on the phone; only a web search or the weather asks the "
                               "internet. The model is small: it is good at doing things on the phone and at short "
                               "answers, and it knows less than VibeOS's.")
                           : _("With it, Vibe on this phone looks at photos and answers questions about them.");
  /* TRANSLATORS: in the dialog about a model: its size, its licence, and where it comes from: 1.3 GB · LFM Open
   * License 1.0 … · from huggingface.co */
  g_autofree char *facts = g_strdup_printf (_("%s · %s · from %s"), size, dictate_chip_licence (id), host);
  g_autofree char *message = NULL;
  VibeosDialog *dialog = vibeos_dialog_new (title);

  if (state == DICTATE_CHIP_ABSENT)
    message = g_strdup_printf ("%s\n\n%s\n\n%s", what, _("Use Wi-Fi: it is large. You can go on using the phone while "
                                                         "it comes."), facts);
  else
    message = g_strdup_printf ("%s\n\n%s", what, facts);
  vibeos_dialog_set_message (dialog, message);
  if (state == DICTATE_CHIP_DOWNLOADING)
    {
      vibeos_dialog_add_button (dialog, _("Stop the download"), STOP);
      vibeos_dialog_add_button (dialog, _("Close"), VIBEOS_RESPONSE_CANCEL);
    }
  else if (state == DICTATE_CHIP_ABSENT)
    {
      vibeos_dialog_add_button (dialog, _("Cancel"), VIBEOS_RESPONSE_CANCEL);
      vibeos_dialog_add_button (dialog, _("Download"), VIBEOS_RESPONSE_OK);
    }
  else
    {
      vibeos_dialog_add_button (dialog, _("Remove"), REMOVE);
      vibeos_dialog_add_button (dialog, _("Close"), VIBEOS_RESPONSE_CANCEL);
    }
  g_object_set_data (G_OBJECT (dialog), "dictate-chip", (gpointer) id);
  return dialog;
}

static void
on_eyes_response (VibeosDialog *dialog, int response, gpointer data)
{
  if (response == VIBEOS_RESPONSE_OK)
    dictate_chip_download (dictate_chip_get_default (), DICTATE_CHIP_EYES);
}

void
dictate_chat_offer_eyes (GtkWidget *window)
{
  VibeosDialog *dialog;

  if (dictate_chip_get_state (dictate_chip_get_default (), DICTATE_CHIP_EYES) != DICTATE_CHIP_ABSENT)
    return;
  dialog = chip_dialog_new (DICTATE_CHIP_EYES);
  g_signal_connect (dialog, "response", G_CALLBACK (on_eyes_response), NULL);
  vibeos_dialog_present (dialog, window);
}

/* the same on the page; `choose_it`: Vibe chats with it once it is there */
static void
chip_dialog (Page *p, const char *id, gboolean choose_it)
{
  VibeosDialog *dialog = chip_dialog_new (id);

  dialog_for (dialog, p, NULL);
  g_object_set_data (G_OBJECT (dialog), "dictate-choose", GINT_TO_POINTER (choose_it));
  g_signal_connect (dialog, "response", G_CALLBACK (on_chip_response), NULL);
  vibeos_dialog_present (dialog, p->window);
}

static void
on_chip_row (VibeosListRow *row, Page *p)
{
  const char *id = chip_id_of (row);

  if (dictate_chip_get_state (p->chip, id) == DICTATE_CHIP_FAILED)
    dictate_chip_retry (p->chip);
  else if (dictate_chip_get_state (p->chip, id) != DICTATE_CHIP_UNKNOWN)
    chip_dialog (p, id, FALSE);
}

/* a model's own row, while the phone's chip is what Vibe chats with */
static void
chip_row (Page *p, guint i, const char *title)
{
  g_autofree char *summary = dictate_chip_describe (p->chip, CHIP_IDS[i]);

  p->chip_rows[i] = dictate_settings_link_row (p->cards, title, summary, G_CALLBACK (on_chip_row), p);
  g_object_set_data (G_OBJECT (p->chip_rows[i]), "dictate-chip", (gpointer) CHIP_IDS[i]);
}

/* what the provider's row says before it is chosen */
static char *
chip_summary (Page *p)
{
  switch (dictate_chip_get_state (p->chip, DICTATE_CHIP_WORDS))
    {
    case DICTATE_CHIP_READY:
      return g_strdup (_("Works without the internet, and what you say stays on the phone"));
    case DICTATE_CHIP_ABSENT:
      {
        g_autofree char *size = dictate_chip_describe (p->chip, DICTATE_CHIP_WORDS);

        /* TRANSLATORS: %s is "1.3 GB to download" */
        return g_strdup_printf (_("Works without the internet. %s"), size);
      }
    default:
      return dictate_chip_describe (p->chip, DICTATE_CHIP_WORDS);
    }
}

static void
on_chip_changed (DictateChip *chip, Page *p)
{
  gboolean same = dictate_chip_is_here (chip) == p->chip_here;

  /* the numbers of a download go up in their row; another state makes the rows anew */
  for (guint i = 0; i < G_N_ELEMENTS (CHIP_IDS); i++)
    {
      DictateChipState state = dictate_chip_get_state (chip, CHIP_IDS[i]);

      same = same && state == p->chip_states[i];
      p->chip_states[i] = state;
    }
  if (same)
    {
      const DictateProvider *chosen = dictate_provider_chosen ();

      for (guint i = 0; i < G_N_ELEMENTS (CHIP_IDS); i++)
        if (p->chip_rows[i])
          {
            g_autofree char *said = chosen && chosen->chip ? dictate_chip_describe (chip, CHIP_IDS[i]) : chip_summary (p);

            vibeos_list_row_set_summary (VIBEOS_LIST_ROW (p->chip_rows[i]), said);
          }
      return;
    }
  if (p->choose_chip && p->chip_states[0] == DICTATE_CHIP_READY)
    {
      /* what it was downloaded for: chosen, and tested, which has it read what every question begins with */
      p->choose_chip = FALSE;
      choose (p, dictate_provider_by_id ("phone"));
      check_start (p);
      return;
    }
  show (p);
}

static void
on_chip_failed (DictateChip *chip, const char *id, const char *why, Page *p)
{
  /* TRANSLATORS: a dialog's title; %s is a model's name (LFM3 1.7B) */
  g_autofree char *title = g_strdup_printf (C_("model or voice", "%s was not downloaded"), dictate_chip_pack (id)->title);

  p->choose_chip = FALSE;
  dictate_settings_failed (p->window, title, why);
}

/* ---------------- the rows ---------------- */

static void
on_provider (VibeosListRow *row, Page *p)
{
  const DictateProvider *provider = g_object_get_data (G_OBJECT (row), "dictate-provider");
  g_autofree char *address = provider && provider->own ? address_of (provider) : NULL;
  g_autofree char *key = provider ? dictate_provider_key (provider) : NULL;

  if (provider == dictate_provider_chosen ())
    return;
  if (provider && provider->chip)
    {
      DictateChipState state = dictate_chip_get_state (p->chip, DICTATE_CHIP_WORDS);

      if (state == DICTATE_CHIP_READY)
        {
          choose (p, provider);
          check_start (p);
        }
      else if (state == DICTATE_CHIP_FAILED)
        dictate_chip_retry (p->chip);
      else if (state != DICTATE_CHIP_UNKNOWN)
        chip_dialog (p, DICTATE_CHIP_WORDS, TRUE);
      return;
    }
  /* what it cannot do without is asked for first; it is chosen as that is given */
  if (provider && provider->own && !address)
    address_dialog (p, provider, NULL, FALSE);
  else if (provider && !provider->own && !key)
    key_dialog (p, provider);
  else
    choose (p, provider);
}

static void
on_address_row (VibeosListRow *row, Page *p)
{
  address_dialog (p, dictate_provider_chosen (), NULL, FALSE);
}

static void
on_key_row (VibeosListRow *row, Page *p)
{
  key_dialog (p, dictate_provider_chosen ());
}

/* what to type on the computer: there is nothing of it to do on the phone */
static void
on_help (VibeosListRow *row, Page *p)
{
  VibeosDialog *dialog = vibeos_dialog_new (_("Start the server"));
  GtkWidget *command = gtk_label_new ("~/ds4-m1/m1max/ds4-server \\\n  --host 0.0.0.0 \\\n  --port 8000 \\\n"
                                      "  --ctx 100000 \\\n  --batched-session 4");

  vibeos_dialog_set_message (dialog, _("On your Mac, in Terminal, run this and leave it open. The address is in System "
                                       "Settings, under Network."));
  gtk_label_set_wrap (GTK_LABEL (command), TRUE);
  gtk_label_set_wrap_mode (GTK_LABEL (command), PANGO_WRAP_WORD_CHAR);
  gtk_label_set_xalign (GTK_LABEL (command), 0);
  gtk_label_set_selectable (GTK_LABEL (command), TRUE);
  gtk_widget_set_direction (command, GTK_TEXT_DIR_LTR);
  gtk_widget_add_css_class (command, "vibe-command");
  vibeos_dialog_set_content (dialog, command);
  vibeos_dialog_add_button (dialog, _("OK"), VIBEOS_RESPONSE_OK);
  vibeos_dialog_present (dialog, p->window);
  /* the dialog gives the command the focus, and a focused label selects all its text */
  gtk_label_select_region (GTK_LABEL (command), 0, 0);
}

static void
provider_row (Page *p, const DictateProvider *provider, const DictateProvider *chosen)
{
  g_autofree char *key = provider ? dictate_provider_key (provider) : NULL;
  g_autofree char *summary = !provider ? g_strdup (_("VibeOS's own server, no account needed"))
                             : provider->chip ? chip_summary (p)
                             : provider->own ? g_strdup (_("DeepSeek 1214 with ds4-server, on your computer"))
                             : key ? g_strdup (_("Your key is saved"))
                             /* TRANSLATORS: %s is a company: Anthropic */
                             : g_strdup_printf (_("Your own %s API key"), provider->company);
  GtkWidget *row = vibeos_list_row_new (name_of (provider), summary);

  if (provider == chosen)
    {
      g_autofree char *spoken = g_strdup_printf ("%s. %s", C_("the model Vibe chats with", "In use"), summary);

      vibeos_list_row_set_end_icon (VIBEOS_LIST_ROW (row), "dictate-check-symbolic");
      vibeos_list_row_set_description (VIBEOS_LIST_ROW (row), spoken);
    }
  g_object_set_data (G_OBJECT (row), "dictate-provider", (gpointer) provider);
  g_signal_connect (row, "clicked", G_CALLBACK (on_provider), p);
  vibeos_card_list_append (VIBEOS_CARD_LIST (p->cards), row);
  if (provider && provider->chip && provider != chosen)
    p->chip_rows[0] = row;
}

static void
show (Page *p)
{
  const DictateProvider *chosen = dictate_provider_chosen (), *providers;
  VibeosCardList *cards = VIBEOS_CARD_LIST (p->cards);
  guint n;

  vibeos_card_list_remove_all (cards);
  memset (p->steps, 0, sizeof p->steps);
  memset (p->chip_rows, 0, sizeof p->chip_rows);
  p->chip_here = dictate_chip_is_here (p->chip);
  gtk_widget_set_visible (gtk_widget_get_parent (p->test), chosen && dictate_provider_ready (chosen));
  show_test_button (p);

  if (chosen && chosen->chip)
    {
      vibeos_card_list_add_group (cards, name_of (chosen));
      /* TRANSLATORS: a row in Settings, Chat model: the model on the phone that answers; under it, whether it is there */
      chip_row (p, 0, _("Answers"));
      /* TRANSLATORS: a row in Settings, Chat model: the model on the phone that looks at photos */
      chip_row (p, 1, _("Photos"));
    }
  else if (chosen)
    {
      g_autofree char *model = dictate_provider_model (chosen), *key = dictate_provider_key (chosen);

      /* what is in use, and how it does, before the others there are */
      vibeos_card_list_add_group (cards, name_of (chosen));
      if (chosen->own)
        {
          g_autofree char *address = dictate_provider_url (chosen);

          dictate_settings_link_row (p->cards, _("Address"), address, G_CALLBACK (on_address_row), p);
        }
      dictate_settings_link_row (p->cards, _("Model"), p->listing ? _("Asking for its models…")
                                                       : model ? model : _("None chosen"), G_CALLBACK (on_model), p);
      dictate_settings_link_row (p->cards, _("API key"), key ? _("Saved") : chosen->own ? _("Not needed")
                                                                                       : _("None yet"),
                                 G_CALLBACK (on_key_row), p);
      if (chosen->own)
        {
          g_autofree char *session = dictate_provider_session (chosen);

          dictate_settings_link_row (p->cards, _("Session"), session, G_CALLBACK (on_session), p);
        }
      if (chosen->own)
        dictate_settings_link_row (p->cards, _("Start the server"), _("What to run on your computer"),
                                   G_CALLBACK (on_help), p);
    }
  if (chosen && p->tested)
    {
      vibeos_card_list_add_group (cards, _("Connection"));
      for (guint i = 0; i < DICTATE_CHECK_N_STEPS; i++)
        {
          p->steps[i] = dictate_settings_info_row (p->cards, _(STEP_TITLES[i]), NULL);
          show_step (p, i);
        }
    }
  vibeos_card_list_add_group (cards, _("Vibe chats with"));
  provider_row (p, NULL, chosen);
  providers = dictate_providers (&n);
  /* (the phone's own chip where it has one that VibeOS knows) */
  for (guint i = n; i > 0; i--)
    if (!providers[i - 1].chip || &providers[i - 1] == chosen || dictate_chip_is_here (p->chip))
      provider_row (p, &providers[i - 1], chosen);
}

/* ---------------- the page ---------------- */

static void
page_free (gpointer data)
{
  Page *p = data;

  /* (whatever is under way ends by itself, and finds itself cancelled) */
  if (p->checking)
    g_cancellable_cancel (p->checking);
  if (p->listing)
    g_cancellable_cancel (p->listing);
  g_clear_object (&p->checking);
  g_clear_object (&p->listing);
  g_clear_signal_handler (&p->chip_changed, p->chip);
  g_clear_signal_handler (&p->chip_failed, p->chip);
  for (guint i = 0; i < DICTATE_CHECK_N_STEPS; i++)
    g_free (p->details[i]);
  g_free (p);
}

GtkWidget *
dictate_chat_page_new (GtkWidget *window, VibeosPageStack *pages)
{
  Page *p = g_new0 (Page, 1);
  GtkWidget *over = gtk_overlay_new (), *foot = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0), *scroll;

  p->window = window;
  p->page = dictate_settings_subpage_new (pages, _("Chat model"), NULL, &p->cards);
  /* the last row can be scrolled clear of the button */
  vibeos_card_list_set_margins (VIBEOS_CARD_LIST (p->cards), 8, 112);

  /* the button floats over the rows, at the bottom */
  scroll = gtk_widget_get_last_child (p->page);
  g_object_ref (scroll);
  gtk_box_remove (GTK_BOX (p->page), scroll);
  gtk_overlay_set_child (GTK_OVERLAY (over), scroll);
  g_object_unref (scroll);
  gtk_widget_set_vexpand (over, TRUE);
  gtk_box_append (GTK_BOX (p->page), over);
  p->test_label = gtk_label_new (NULL);
  p->test = vibeos_pressable_new (p->test_label);
  vibeos_pressable_set_ripple (VIBEOS_PRESSABLE (p->test), VIBEOS_RIPPLE_BOUNDED, 28);
  gtk_widget_add_css_class (p->test, "vibe-glass");
  gtk_widget_set_halign (p->test, GTK_ALIGN_CENTER);
  g_signal_connect (p->test, "clicked", G_CALLBACK (on_test), p);
  gtk_widget_add_css_class (foot, "vibe-glass-foot");
  gtk_widget_set_valign (foot, GTK_ALIGN_END);
  gtk_box_append (GTK_BOX (foot), p->test);
  gtk_overlay_add_overlay (GTK_OVERLAY (over), foot);

  g_object_set_data_full (G_OBJECT (p->page), "dictate-chat", p, page_free);
  p->chip = dictate_chip_get_default ();
  p->chip_changed = g_signal_connect (p->chip, "changed", G_CALLBACK (on_chip_changed), p);
  p->chip_failed = g_signal_connect (p->chip, "failed", G_CALLBACK (on_chip_failed), p);
  show (p);
  dictate_chip_refresh (p->chip);
  return p->page;
}
