/* Wallet: a native VibeOS wallet for payment cards and tap-to-pay. */
#include <gtk/gtk.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>
#include <vibeos.h>
#include <spongy-gtk.h>

#include "wallet-add.h"
#include "wallet-scan.h"
#include "wallet-store.h"

#define APP_ID "vibeos.Wallet"
#define APP_NAME "Wallet"

typedef struct Detail Detail;

typedef struct WalletWindowState {
  GPtrArray *cards;
  GtkWidget *window;
  GtkWidget *pages;
  GtkWidget *list;
} WalletWindowState;

struct Detail {
  WalletCard *card;
  VibeosSheet *sheet;
};

static WalletWindowState state;

static void refresh_list (void);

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

static char *
keep_card (WalletCard *card)
{
  g_autoptr (GError) error = NULL;

  card->is_default = state.cards->len == 0;
  g_ptr_array_add (state.cards, card);
  if (!wallet_store_save (state.cards, &error)) {
    /* the page keeps the card: taken off the list again without being freed */
    g_ptr_array_steal_index (state.cards, state.cards->len - 1);
    return g_strdup (error ? error->message : "Could not save card");
  }
  refresh_list ();
  return NULL;
}

static void
close_page (void)
{
  vibeos_page_stack_pop (VIBEOS_PAGE_STACK (state.pages));
}

static void
open_add_card (GtkWidget *pressed)
{
  GtkWidget *page = wallet_add_page_new (keep_card, close_page);

  if (pressed)
    vibeos_page_stack_push_from (VIBEOS_PAGE_STACK (state.pages), page, pressed);
  else
    vibeos_page_stack_push (VIBEOS_PAGE_STACK (state.pages), page);
}

/* Back: the page over the cards closes; with none open the window does what it did before */
static gboolean
on_back_key (GtkWidget *widget, GVariant *args, gpointer data)
{
  return vibeos_page_stack_pop (VIBEOS_PAGE_STACK (state.pages));
}

static void
on_add_action (GtkWidget *button, gpointer data)
{
  open_add_card (NULL);
}

static void
on_add_row (VibeosListRow *row, gpointer data)
{
  open_add_card (GTK_WIDGET (row));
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

    state.pages = vibeos_page_stack_new ();
    vibeos_page_stack_set_root (VIBEOS_PAGE_STACK (state.pages), root);
    vibeos_window_set_content (GTK_WINDOW (window), state.pages);

    GtkEventController *shortcuts = gtk_shortcut_controller_new ();
    static const struct { guint key; GdkModifierType mods; } back[] = {
      { GDK_KEY_Escape, 0 }, { GDK_KEY_Left, GDK_ALT_MASK }, { GDK_KEY_Back, 0 }
    };
    for (guint i = 0; i < G_N_ELEMENTS (back); i++)
      gtk_shortcut_controller_add_shortcut (GTK_SHORTCUT_CONTROLLER (shortcuts),
                                            gtk_shortcut_new (gtk_keyval_trigger_new (back[i].key, back[i].mods),
                                                              gtk_callback_action_new (on_back_key, NULL, NULL)));
    gtk_widget_add_controller (window, shortcuts);
    gtk_window_set_title (GTK_WINDOW (window), APP_NAME);
    state.window = window;
    refresh_list ();
  }
  gtk_window_present (GTK_WINDOW (state.window));
}

/* the last window has gone: a camera that is still closing finishes first */
static void
on_shutdown (GApplication *app, gpointer data)
{
  wallet_scan_shutdown ();
}

int
main (int argc, char **argv)
{
  g_autoptr (GtkApplication) app = gtk_application_new (APP_ID, G_APPLICATION_DEFAULT_FLAGS);
  g_signal_connect (app, "startup", G_CALLBACK (on_startup), NULL);
  g_signal_connect (app, "activate", G_CALLBACK (on_activate), NULL);
  g_signal_connect (app, "shutdown", G_CALLBACK (on_shutdown), NULL);
  return g_application_run (G_APPLICATION (app), argc, argv);
}
