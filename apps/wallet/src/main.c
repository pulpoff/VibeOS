/* Wallet: a native VibeOS wallet for payment cards and tap-to-pay. */
#include <gtk/gtk.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>
#include <vibeos.h>
#include <spongy-gtk.h>

#include "wallet-store.h"
#include "wallet-scan.h"

#define APP_ID "vibeos.Wallet"
#define APP_NAME "Wallet"

typedef struct AddForm AddForm;
typedef struct Detail Detail;

typedef struct WalletWindowState {
  GPtrArray *cards;
  GtkWidget *window;
  GtkWidget *list;
} WalletWindowState;

struct AddForm {
  VibeosSheet *sheet;
  GtkWidget *error;
  GtkEntry *number;
  GtkEntry *expiry;
  GtkEntry *holder;
  GtkEntry *cvv;
  GtkEntry *service;
  GtkEntry *discretionary;
  GtkEntry *track2;
  GtkEntry *name;
};

struct Detail {
  WalletCard *card;
  VibeosSheet *sheet;
};

static WalletWindowState state;

static void refresh_list (void);

static void
set_error (AddForm *form, const char *message)
{
  gtk_label_set_text (GTK_LABEL (form->error), message);
  gtk_widget_set_visible (form->error, TRUE);
}

static void
clear_error (AddForm *form)
{
  gtk_label_set_text (GTK_LABEL (form->error), "");
  gtk_widget_set_visible (form->error, FALSE);
}

static void
on_scan_done (const char *pan, const char *exp, gpointer data);

static void
on_scan_card (GtkWidget *button, gpointer data)
{
  AddForm *form = data;
  wallet_scan_present (GTK_WIDGET (state.window), on_scan_done, form);
}

static void
on_scan_done (const char *pan, const char *exp, gpointer data)
{
  AddForm *form = data;
  if (pan)
    gtk_editable_set_text (GTK_EDITABLE (form->number), pan);
  if (exp)
    gtk_editable_set_text (GTK_EDITABLE (form->expiry), exp);
  clear_error (form);
}

static GtkWidget *
add_field (GtkWidget *parent, const char *label, const char *placeholder)
{
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 2);
  GtkWidget *title = gtk_label_new (label);
  GtkWidget *entry = gtk_entry_new ();

  gtk_label_set_xalign (GTK_LABEL (title), 0);
  gtk_widget_add_css_class (title, "vibeos-label-medium");
  gtk_widget_add_css_class (entry, "vibeos-entry");
  gtk_entry_set_placeholder_text (GTK_ENTRY (entry), placeholder);
  gtk_widget_set_hexpand (entry, TRUE);
  gtk_box_append (GTK_BOX (box), title);
  gtk_box_append (GTK_BOX (box), entry);
  gtk_box_append (GTK_BOX (parent), box);
  return entry;
}

static void
on_more (GtkWidget *button, gpointer data)
{
  static const VibeosAboutSection credits[] = {
    { "Wallet", "Wallet is a native VibeOS wallet for payment cards." },
    { NULL, NULL }
  };
  static const VibeosAboutInfo about = {
    .name = APP_NAME,
    .icon_name = APP_ID,
    .credits = credits,
  };
  VibeosMenu *menu = vibeos_menu_new ();
  vibeos_menu_append_about (menu, &about);
  vibeos_menu_present (menu, button);
}

static void
on_cancel (GtkWidget *button, gpointer data)
{
  AddForm *form = data;
  vibeos_sheet_close (VIBEOS_SHEET (form->sheet));
}

static void
on_close_detail (GtkWidget *button, gpointer data)
{
  Detail *detail = data;
  vibeos_sheet_close (VIBEOS_SHEET (detail->sheet));
}

static void
on_set_default (GtkWidget *button, gpointer data)
{
  Detail *detail = data;
  for (guint i = 0; state.cards && i < state.cards->len; i++) {
    WalletCard *card = g_ptr_array_index (state.cards, i);
    card->is_default = (card == detail->card);
  }
  wallet_store_save (state.cards, NULL);
  refresh_list ();
  vibeos_sheet_close (VIBEOS_SHEET (detail->sheet));
}

static void
on_remove_card (GtkWidget *button, gpointer data)
{
  Detail *detail = data;
  gboolean was_default = detail->card->is_default;
  if (state.cards && g_ptr_array_remove (state.cards, detail->card)) {
    if (was_default && state.cards->len > 0) {
      WalletCard *first = g_ptr_array_index (state.cards, 0);
      first->is_default = TRUE;
    }
    wallet_store_save (state.cards, NULL);
  }
  refresh_list ();
  vibeos_sheet_close (VIBEOS_SHEET (detail->sheet));
}

static void
open_card_detail (WalletCard *card)
{
  VibeosSheet *sheet = VIBEOS_SHEET (vibeos_sheet_new ("Card"));
  GtkWidget *content = gtk_box_new (GTK_ORIENTATION_VERTICAL, 8);
  char *display = wallet_card_display_name (card);
  char *last4 = wallet_card_last4 (card->pan);
  char *summary = g_strdup_printf ("%s ••%s\nExpiry %s\n%s\nNetwork %s",
                                   card->network, last4, card->exp,
                                   card->holder && card->holder[0] ? card->holder : "Cardholder not set",
                                   card->network);

  GtkWidget *title = gtk_label_new (display);
  gtk_label_set_xalign (GTK_LABEL (title), 0);
  gtk_label_set_wrap (GTK_LABEL (title), TRUE);
  gtk_widget_add_css_class (title, "vibeos-label-large");

  GtkWidget *details = gtk_label_new (summary);
  gtk_label_set_xalign (GTK_LABEL (details), 0);
  gtk_label_set_wrap (GTK_LABEL (details), TRUE);
  gtk_widget_add_css_class (details, "vibeos-label-medium");

  gtk_box_append (GTK_BOX (content), title);
  gtk_box_append (GTK_BOX (content), details);

  Detail *detail = g_new0 (Detail, 1);
  detail->card = card;
  detail->sheet = sheet;
  g_object_set_data_full (G_OBJECT (sheet), "wallet-detail", detail, g_free);

  GtkWidget *buttons = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  GtkWidget *set_default = vibeos_text_button_new ("Set as default");
  GtkWidget *remove = vibeos_text_button_new ("Remove card");
  GtkWidget *close = vibeos_text_button_new ("Close");
  g_signal_connect (set_default, "clicked", G_CALLBACK (on_set_default), detail);
  g_signal_connect (remove, "clicked", G_CALLBACK (on_remove_card), detail);
  g_signal_connect (close, "clicked", G_CALLBACK (on_close_detail), detail);
  gtk_box_append (GTK_BOX (buttons), set_default);
  gtk_box_append (GTK_BOX (buttons), remove);
  gtk_box_append (GTK_BOX (buttons), close);
  gtk_box_append (GTK_BOX (content), buttons);

  GtkWidget *scroll = spongy_scroll_view_new ();
  spongy_scroll_view_set_child (SPONGY_SCROLL_VIEW (scroll), content);
  gtk_widget_set_vexpand (scroll, TRUE);
  vibeos_sheet_set_full_height (sheet, TRUE);
  vibeos_sheet_set_content (sheet, scroll);
  vibeos_sheet_present (sheet, GTK_WIDGET (state.window));

  g_free (display);
  g_free (last4);
  g_free (summary);
}

static void
on_card_row (VibeosListRow *row, gpointer data)
{
  open_card_detail (data);
}

static void
on_save (GtkWidget *button, gpointer data)
{
  AddForm *form = data;
  clear_error (form);

  char *pan = wallet_card_normalize_pan (gtk_editable_get_text (GTK_EDITABLE (form->number)));
  if (!pan) {
    set_error (form, "Card number should be 12 to 19 digits");
    return;
  }

  char *exp = wallet_card_normalize_expiry (gtk_editable_get_text (GTK_EDITABLE (form->expiry)));
  if (!exp) {
    set_error (form, "Expiry should be MM/YY (for example 12/34)");
    g_free (pan);
    return;
  }

  char *service = g_strdup (gtk_editable_get_text (GTK_EDITABLE (form->service)));
  if (!service[0]) {
    g_free (service);
    service = g_strdup ("201");
  }
  if (strlen (service) != 3) {
    set_error (form, "Service code should be 3 digits (default 201)");
    g_free (pan);
    g_free (exp);
    g_free (service);
    return;
  }

  WalletCard *card = wallet_card_new ();
  g_free (card->id);
  card->id = g_strdup_printf ("%u", g_random_int ());
  g_free (card->pan);
  card->pan = pan;
  g_free (card->exp);
  card->exp = exp;
  g_free (card->service);
  card->service = service;
  g_free (card->network);
  card->network = wallet_card_network_from_pan (pan);
  g_free (card->cvv);
  card->cvv = g_strdup (gtk_editable_get_text (GTK_EDITABLE (form->cvv)));
  g_free (card->holder);
  card->holder = g_strdup (gtk_editable_get_text (GTK_EDITABLE (form->holder)));
  g_free (card->discretionary);
  card->discretionary = g_strdup (gtk_editable_get_text (GTK_EDITABLE (form->discretionary)));
  g_free (card->track2);
  card->track2 = g_strdup (gtk_editable_get_text (GTK_EDITABLE (form->track2)));
  g_free (card->name);
  const char *nick = gtk_editable_get_text (GTK_EDITABLE (form->name));
  if (nick && nick[0]) {
    card->name = g_strdup (nick);
  } else {
    char *last4 = wallet_card_last4 (card->pan);
    card->name = g_strdup_printf ("%s ••%s", card->network, last4);
    g_free (last4);
  }
  card->is_default = (state.cards->len == 0);

  char *error_message = NULL;
  if (!wallet_card_validate (card, &error_message)) {
    set_error (form, error_message ? error_message : "Invalid card details");
    g_free (error_message);
    wallet_card_free (card);
    return;
  }

  g_ptr_array_add (state.cards, card);
  GError *save_error = NULL;
  if (!wallet_store_save (state.cards, &save_error)) {
    set_error (form, save_error ? save_error->message : "Could not save card");
    g_clear_error (&save_error);
    g_ptr_array_remove (state.cards, card);
    return;
  }

  refresh_list ();
  vibeos_sheet_close (VIBEOS_SHEET (form->sheet));
}

static void
open_add_card_sheet (void)
{
  VibeosSheet *sheet = VIBEOS_SHEET (vibeos_sheet_new ("Add card"));
  AddForm *form = g_new0 (AddForm, 1);
  form->sheet = sheet;
  g_object_set_data_full (G_OBJECT (sheet), "wallet-add-form", form, g_free);

  GtkWidget *content = gtk_box_new (GTK_ORIENTATION_VERTICAL, 10);

  form->error = gtk_label_new ("");
  gtk_label_set_xalign (GTK_LABEL (form->error), 0);
  gtk_label_set_wrap (GTK_LABEL (form->error), TRUE);
  gtk_widget_add_css_class (form->error, "vibeos-label-medium");
  gtk_widget_set_visible (form->error, FALSE);
  gtk_box_append (GTK_BOX (content), form->error);

  GtkWidget *buttons = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
  GtkWidget *cancel = vibeos_text_button_new ("Cancel");
  GtkWidget *scan = vibeos_text_button_new ("Scan card");
  GtkWidget *save = vibeos_text_button_new ("Save");
  g_signal_connect (cancel, "clicked", G_CALLBACK (on_cancel), form);
  g_signal_connect (scan, "clicked", G_CALLBACK (on_scan_card), form);
  g_signal_connect (save, "clicked", G_CALLBACK (on_save), form);
  gtk_box_append (GTK_BOX (buttons), cancel);
  gtk_box_append (GTK_BOX (buttons), scan);
  gtk_box_append (GTK_BOX (buttons), save);
  gtk_box_append (GTK_BOX (content), buttons);

  form->number = GTK_ENTRY (add_field (content, "Card number", "Digits only, 12 to 19 digits"));
  form->expiry = GTK_ENTRY (add_field (content, "Expiry", "MM/YY"));
  form->holder = GTK_ENTRY (add_field (content, "Cardholder name", "Name on card (optional)"));
  form->cvv = GTK_ENTRY (add_field (content, "CVV", "3 or 4 digits (optional)"));
  form->service = GTK_ENTRY (add_field (content, "Service code", "201"));
  gtk_editable_set_text (GTK_EDITABLE (form->service), "201");
  form->discretionary = GTK_ENTRY (add_field (content, "Discretionary data", "digits (optional)"));
  form->track2 = GTK_ENTRY (add_field (content, "Magstripe track 2", "optional; leave empty to derive"));
  form->name = GTK_ENTRY (add_field (content, "Nickname", "e.g. My Visa (optional)"));

  GtkWidget *scroll = spongy_scroll_view_new ();
  spongy_scroll_view_set_child (SPONGY_SCROLL_VIEW (scroll), content);
  gtk_widget_set_vexpand (scroll, TRUE);
  vibeos_sheet_set_full_height (sheet, TRUE);
  vibeos_sheet_set_content (sheet, scroll);
  vibeos_sheet_present (sheet, GTK_WIDGET (state.window));
}

static void
on_add_action (GtkWidget *button, gpointer data)
{
  open_add_card_sheet ();
}

static void
on_add_row (VibeosListRow *row, gpointer data)
{
  open_add_card_sheet ();
}

static void
refresh_list (void)
{
  if (!state.list)
    return;

  vibeos_card_list_remove_all (VIBEOS_CARD_LIST (state.list));

  vibeos_card_list_add_group (VIBEOS_CARD_LIST (state.list), "Payment cards");
  if (!state.cards || state.cards->len == 0) {
    GtkWidget *row = vibeos_list_row_new ("No cards yet", "Tap Add a card below.");
    vibeos_card_list_append (VIBEOS_CARD_LIST (state.list), row);
  } else {
    for (guint i = 0; i < state.cards->len; i++) {
      WalletCard *card = g_ptr_array_index (state.cards, i);
      char *display = wallet_card_display_name (card);
      char *last4 = wallet_card_last4 (card->pan);
      char *summary = g_strdup_printf ("%s ••%s · Exp %s%s",
                                       card->network, last4, card->exp,
                                       card->is_default ? " · Default" : "");
      GtkWidget *row = vibeos_list_row_new (display, summary);
      vibeos_list_row_set_chevron (VIBEOS_LIST_ROW (row));
      g_signal_connect (row, "clicked", G_CALLBACK (on_card_row), card);
      vibeos_card_list_append (VIBEOS_CARD_LIST (state.list), row);
      g_free (display);
      g_free (last4);
      g_free (summary);
    }
  }

  vibeos_card_list_add_group (VIBEOS_CARD_LIST (state.list), "Manage");
  GtkWidget *add = vibeos_list_row_new ("Add a card", "Enter card details for tap-to-pay");
  vibeos_list_row_set_chevron (VIBEOS_LIST_ROW (add));
  g_signal_connect (add, "clicked", G_CALLBACK (on_add_row), NULL);
  vibeos_card_list_append (VIBEOS_CARD_LIST (state.list), add);
}

static void
on_startup (GApplication *app, gpointer data)
{
  vibeos_init ();
  state.cards = wallet_store_load ();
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
                                    GTK_ACCESSIBLE_PROPERTY_LABEL, "Add a card", -1);
    g_signal_connect (add, "clicked", G_CALLBACK (on_add_action), NULL);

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
    refresh_list ();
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
