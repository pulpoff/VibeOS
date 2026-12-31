/* The Add card page, on libvibeos's settings pages: the bar with its back arrow, cards of rows with an icon, a title
 * and the value, and the buttons under them. A row asks for its value in a dialog with one field, whose Save is on
 * only while the wallet would take what is typed (wallet_card_validate), so that every value on the page is good. */
#include "wallet-add.h"

#include <string.h>
#include <vibeos.h>

#include "wallet-scan.h"

enum { NUMBER, EXPIRY, CVV, HOLDER, NAME, SERVICE, DISCRETIONARY, TRACK2, N_FIELDS };

static const struct {
  const char     *icon, *title, *hint;
  size_t          member;       /* where a WalletCard keeps it */
  GtkInputPurpose purpose;
  const char     *initial;
} fields[N_FIELDS] = {
  [NUMBER]        = { "wallet-card-symbolic", "Card number", "12 to 19 digits, as on the card.",
                      G_STRUCT_OFFSET (WalletCard, pan), GTK_INPUT_PURPOSE_DIGITS, "" },
  [EXPIRY]        = { "x-office-calendar-symbolic", "Expiry", "Month and year, MM/YY.",
                      G_STRUCT_OFFSET (WalletCard, exp), GTK_INPUT_PURPOSE_DIGITS, "" },
  [CVV]           = { "security-high-symbolic", "CVV", "The 3 or 4 digits of the security code. Optional.",
                      G_STRUCT_OFFSET (WalletCard, cvv), GTK_INPUT_PURPOSE_PIN, "" },
  [HOLDER]        = { "avatar-default-symbolic", "Cardholder name", "The name on the card. Optional.",
                      G_STRUCT_OFFSET (WalletCard, holder), GTK_INPUT_PURPOSE_NAME, "" },
  [NAME]          = { "document-edit-symbolic", "Nickname", "What Wallet calls the card, such as My Visa. Optional.",
                      G_STRUCT_OFFSET (WalletCard, name), GTK_INPUT_PURPOSE_FREE_FORM, "" },
  [SERVICE]       = { "emblem-system-symbolic", "Service code", "3 digits, 201 on most cards.",
                      G_STRUCT_OFFSET (WalletCard, service), GTK_INPUT_PURPOSE_DIGITS, "201" },
  [DISCRETIONARY] = { "view-list-symbolic", "Discretionary data", "Digits. Optional.",
                      G_STRUCT_OFFSET (WalletCard, discretionary), GTK_INPUT_PURPOSE_DIGITS, "" },
  [TRACK2]        = { "wallet-stripe-symbolic", "Magstripe track 2",
                      "Digits, D and =. Optional: worked out from the values above when empty.",
                      G_STRUCT_OFFSET (WalletCard, track2), GTK_INPUT_PURPOSE_FREE_FORM, "" },
};

typedef struct {
  GtkWidget    *page, *rows[N_FIELDS], *error, *add;
  char         *values[N_FIELDS];
  WalletAddKeep keep;
  void        (*close) (void);
} AddPage;

/* the page open now: a dialog may answer after its page has closed */
static AddPage *open_page;

/* one value being asked for */
typedef struct {
  AddPage      *page;
  int           field;
  GtkWidget    *entry, *save;
  VibeosDialog *dialog;
  guint         regroup;        /* the idle source that does it, or 0 */
} Ask;

/* ---- the values ---- */

static char **
member (WalletCard *card, int field)
{
  return G_STRUCT_MEMBER_P (card, fields[field].member);
}

/* `text` as the wallet keeps it, or NULL while the wallet would not take it */
static char *
accepted (int field, const char *text)
{
  g_autofree char *value = NULL;
  WalletCard *card;
  gboolean ok;

  if (field == NUMBER)
    value = wallet_card_normalize_pan (text);
  else if (field == EXPIRY)
    value = wallet_card_normalize_expiry (text);
  else
    value = g_strstrip (g_strdup (text));
  if (!value)
    return NULL;
  if (field == SERVICE && !*value) {
    g_free (value);
    value = g_strdup (fields[SERVICE].initial);
  }

  /* the wallet's own rules, on a card that is right but for this value */
  card = wallet_card_new ();
  g_set_str (&card->pan, "4111111111111111");
  g_set_str (&card->exp, "12/34");
  g_set_str (&card->service, fields[SERVICE].initial);
  g_set_str (member (card, field), value);
  ok = wallet_card_validate (card, NULL);
  wallet_card_free (card);
  return ok ? g_steal_pointer (&value) : NULL;
}

/* the digits of `text` in the groups they are printed in: fours, and 4, 6 and 5 on an American Express card */
static char *
in_groups (const char *text)
{
  g_autoptr (GString) digits = g_string_new (NULL);
  GString *s = g_string_new (NULL);

  for (const char *p = text; *p; p++)
    if (g_ascii_isdigit (*p))
      g_string_append_c (digits, *p);
  gboolean amex = g_str_has_prefix (digits->str, "34") || g_str_has_prefix (digits->str, "37");
  for (gsize i = 0; i < digits->len; i++) {
    if (amex ? i == 4 || i == 10 : i && i % 4 == 0)
      g_string_append_c (s, ' ');
    g_string_append_c (s, digits->str[i]);
  }
  return g_string_free (s, FALSE);
}

/* the digits of `text` as MM/YY, the slash there once the year begins */
static char *
as_expiry (const char *text)
{
  GString *s = g_string_new (NULL);
  int n = 0;

  for (const char *p = text; *p && n < 4; p++)
    if (g_ascii_isdigit (*p)) {
      if (n == 2)
        g_string_append_c (s, '/');
      g_string_append_c (s, *p);
      n++;
    }
  return g_string_free (s, FALSE);
}

static char *
shown (int field, const char *text)
{
  return field == NUMBER ? in_groups (text) : field == EXPIRY ? as_expiry (text) : g_strdup (text);
}

static void
set_value (AddPage *self, int field, const char *value)
{
  g_autofree char *text = shown (field, value);

  g_set_str (&self->values[field], value);
  vibeos_list_row_set_summary (VIBEOS_LIST_ROW (self->rows[field]),
                               !*value ? "Not set" : field == CVV ? "••••••••" : text);
  if (self->add)
    gtk_widget_set_sensitive (self->add, *self->values[NUMBER] && *self->values[EXPIRY]);
  if (self->error)
    gtk_widget_set_visible (self->error, FALSE);
}

/* ---- a value's dialog ---- */

/* what is typed regrouped (4111 1111, 12/34: a keyboard of digits has no space and no slash), the cursor after the
 * same digit as before */
static gboolean
on_regroup (gpointer data)
{
  Ask *ask = data;
  GtkEditable *entry = GTK_EDITABLE (ask->entry);
  const char *now = gtk_editable_get_text (entry), *p = now;
  g_autofree char *text = shown (ask->field, now);
  int digits = 0, at = 0, end = 0, cursor = gtk_editable_get_position (entry);

  ask->regroup = 0;
  if (g_str_equal (text, now))
    return G_SOURCE_REMOVE;
  for (int i = 0; i < cursor && *p; i++, p = g_utf8_next_char (p))
    digits += g_ascii_isdigit (*p) ? 1 : 0;
  while (digits && text[at])
    digits -= g_ascii_isdigit (text[at++]) ? 1 : 0;
  gtk_editable_delete_text (entry, 0, -1);
  gtk_editable_insert_text (entry, text, -1, &end);
  gtk_editable_set_position (entry, at);
  return G_SOURCE_REMOVE;
}

static void
on_typed (GtkWidget *entry, Ask *ask)
{
  g_autofree char *value = accepted (ask->field, gtk_editable_get_text (GTK_EDITABLE (entry)));

  gtk_widget_set_sensitive (ask->save, value != NULL);
  /* right after, before the next frame: GTK takes no edit from inside "changed", which is still the user's own */
  if ((ask->field == NUMBER || ask->field == EXPIRY) && !ask->regroup)
    ask->regroup = g_idle_add_full (G_PRIORITY_HIGH, on_regroup, ask, NULL);
}

static void
on_enter (GtkWidget *entry, Ask *ask)
{
  if (gtk_widget_get_sensitive (ask->save))
    vibeos_dialog_respond (ask->dialog, VIBEOS_RESPONSE_OK);
}

static void
on_response (VibeosDialog *dialog, int response, Ask *ask)
{
  if (response == VIBEOS_RESPONSE_OK && ask->page == open_page) {
    g_autofree char *value = accepted (ask->field, gtk_editable_get_text (GTK_EDITABLE (ask->entry)));
    if (value)
      set_value (ask->page, ask->field, value);
  }
}

static void
ask_free (gpointer data, GClosure *closure)
{
  Ask *ask = data;

  g_clear_handle_id (&ask->regroup, g_source_remove);
  g_signal_handlers_disconnect_by_data (ask->entry, ask);
  g_object_unref (ask->entry);
  g_free (ask);
}

static void
on_row (GtkWidget *row, AddPage *self)
{
  Ask *ask = g_new0 (Ask, 1);
  g_autofree char *text = NULL;

  ask->page = self;
  ask->field = GPOINTER_TO_INT (g_object_get_data (G_OBJECT (row), "wallet-field"));
  text = shown (ask->field, self->values[ask->field]);

  ask->dialog = vibeos_dialog_new (fields[ask->field].title);
  vibeos_dialog_set_message (ask->dialog, fields[ask->field].hint);
  if (ask->field == CVV) {
    ask->entry = gtk_password_entry_new ();
    gtk_password_entry_set_show_peek_icon (GTK_PASSWORD_ENTRY (ask->entry), TRUE);
    GtkEditable *delegate = gtk_editable_get_delegate (GTK_EDITABLE (ask->entry));
    if (GTK_IS_TEXT (delegate))
      gtk_text_set_input_purpose (GTK_TEXT (delegate), fields[ask->field].purpose);
  } else {
    ask->entry = gtk_entry_new ();
    gtk_entry_set_input_purpose (GTK_ENTRY (ask->entry), fields[ask->field].purpose);
    gtk_entry_set_input_hints (GTK_ENTRY (ask->entry), GTK_INPUT_HINT_NO_SPELLCHECK | GTK_INPUT_HINT_NO_EMOJI
                               | (ask->field == HOLDER || ask->field == NAME ? 0 : GTK_INPUT_HINT_PRIVATE));
  }
  g_object_ref_sink (ask->entry);
  gtk_widget_add_css_class (ask->entry, "vibeos-entry");
  gtk_accessible_update_property (GTK_ACCESSIBLE (ask->entry),
                                  GTK_ACCESSIBLE_PROPERTY_LABEL, fields[ask->field].title, -1);
  gtk_editable_set_text (GTK_EDITABLE (ask->entry), text);
  vibeos_dialog_set_content (ask->dialog, ask->entry);
  vibeos_dialog_add_button (ask->dialog, "Cancel", VIBEOS_RESPONSE_CANCEL);
  ask->save = vibeos_dialog_add_button (ask->dialog, "Save", VIBEOS_RESPONSE_OK);
  g_signal_connect (ask->entry, "changed", G_CALLBACK (on_typed), ask);
  g_signal_connect (ask->entry, "activate", G_CALLBACK (on_enter), ask);
  on_typed (ask->entry, ask);
  g_signal_connect_data (ask->dialog, "response", G_CALLBACK (on_response), ask, ask_free, 0);
  vibeos_dialog_present (ask->dialog, row);
  gtk_widget_grab_focus (ask->entry);
  gtk_editable_set_position (GTK_EDITABLE (ask->entry), -1);
}

/* ---- the scanner ---- */

static void
on_scanned (const char *pan, const char *exp, gpointer data)
{
  AddPage *self = data;
  g_autofree char *number = accepted (NUMBER, pan), *expiry = exp ? accepted (EXPIRY, exp) : NULL;

  if (number)
    set_value (self, NUMBER, number);
  if (expiry)
    set_value (self, EXPIRY, expiry);
}

/* the scanner's page goes over this one, which so outlives it */
static void
on_scan (GtkWidget *row, AddPage *self)
{
  GtkWidget *stack = gtk_widget_get_ancestor (row, VIBEOS_TYPE_PAGE_STACK);

  vibeos_page_stack_push_from (VIBEOS_PAGE_STACK (stack), wallet_scan_page_new (on_scanned, self), row);
}

/* ---- the page ---- */

static void
on_add (GtkWidget *button, AddPage *self)
{
  WalletCard *card = wallet_card_new ();
  g_autofree char *problem = NULL;

  for (int i = 0; i < N_FIELDS; i++)
    g_set_str (member (card, i), self->values[i]);
  g_free (card->id);
  card->id = g_strdup_printf ("%u", g_random_int ());
  g_free (card->network);
  card->network = wallet_card_network_from_pan (card->pan);
  if (!*card->name) {
    g_autofree char *last4 = wallet_card_last4 (card->pan);
    g_free (card->name);
    card->name = g_strdup_printf ("%s ••%s", card->network, last4);
  }

  if (wallet_card_validate (card, &problem))
    problem = self->keep (card);
  if (!problem) {
    self->close ();
    return;
  }
  wallet_card_free (card);
  gtk_label_set_text (GTK_LABEL (self->error), problem);
  gtk_widget_set_visible (self->error, TRUE);
}

static void
on_close (gpointer widget, AddPage *self)
{
  self->close ();
}

static void
add_page_free (gpointer data)
{
  AddPage *self = data;

  if (open_page == self)
    open_page = NULL;
  for (int i = 0; i < N_FIELDS; i++)
    g_free (self->values[i]);
  g_free (self);
}

static void
add_row (AddPage *self, GtkWidget *group, int field)
{
  GtkWidget *row = vibeos_list_row_new (fields[field].title, NULL);

  self->rows[field] = row;
  vibeos_list_row_set_icon (VIBEOS_LIST_ROW (row), fields[field].icon);
  g_object_set_data (G_OBJECT (row), "wallet-field", GINT_TO_POINTER (field));
  g_signal_connect (row, "clicked", G_CALLBACK (on_row), self);
  vibeos_card_list_append (VIBEOS_CARD_LIST (group), row);
  set_value (self, field, fields[field].initial);
}

GtkWidget *
wallet_add_page_new (WalletAddKeep keep, void (*close) (void))
{
  static GtkCssProvider *css;
  AddPage *self = g_new0 (AddPage, 1);
  GtkWidget *content, *group, *row, *buttons, *cancel;

  if (!css)
    css = vibeos_css_load_string (".wallet-error { color: @vibeos_error; }", GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  self->keep = keep;
  self->close = close;
  self->page = vibeos_settings_page_new ("Add card", &content);
  g_object_set_data_full (G_OBJECT (self->page), "wallet-add", self, add_page_free);
  g_signal_connect (vibeos_settings_page_get_bar (self->page), "back", G_CALLBACK (on_close), self);
  open_page = self;

  group = vibeos_settings_group (content, NULL);
  row = vibeos_list_row_new ("Scan card", "Read the number and expiry with the camera");
  vibeos_list_row_set_icon (VIBEOS_LIST_ROW (row), "camera-photo-symbolic");
  vibeos_list_row_set_chevron (VIBEOS_LIST_ROW (row));
  g_signal_connect (row, "clicked", G_CALLBACK (on_scan), self);
  vibeos_card_list_append (VIBEOS_CARD_LIST (group), row);

  group = vibeos_settings_group (content, "Card details");
  for (int i = NUMBER; i <= NAME; i++)
    add_row (self, group, i);
  group = vibeos_settings_group (content, "Magnetic stripe");
  for (int i = SERVICE; i <= TRACK2; i++)
    add_row (self, group, i);

  self->error = vibeos_settings_note (content, "");
  gtk_widget_add_css_class (self->error, "wallet-error");
  gtk_widget_set_visible (self->error, FALSE);

  /* the buttons of Settings' account forms: at the end, the way out before the way on */
  buttons = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_set_halign (buttons, GTK_ALIGN_END);
  gtk_widget_set_margin_top (buttons, 16);
  gtk_widget_set_margin_start (buttons, 16);
  gtk_widget_set_margin_end (buttons, 16);
  gtk_widget_set_margin_bottom (buttons, 24);
  cancel = gtk_button_new_with_label ("Cancel");
  gtk_widget_add_css_class (cancel, "vibeos-tonal-button");
  g_signal_connect (cancel, "clicked", G_CALLBACK (on_close), self);
  self->add = gtk_button_new_with_label ("Add card");
  gtk_widget_add_css_class (self->add, "vibeos-filled-button");
  gtk_widget_set_sensitive (self->add, FALSE);
  g_signal_connect (self->add, "clicked", G_CALLBACK (on_add), self);
  gtk_box_append (GTK_BOX (buttons), cancel);
  gtk_box_append (GTK_BOX (buttons), self->add);
  gtk_box_append (GTK_BOX (content), buttons);
  return self->page;
}
