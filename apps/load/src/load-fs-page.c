/* The File Systems tab (load-fs-page.h). The cards are made again only when the mounts change; else their values
 * change in place.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "load-fs-page.h"
#include "load-format.h"
#include "load-fs.h"

#include <glib/gi18n.h>
#include <spongy-gtk.h>
#include <vibeos.h>

#define COLUMN 720
#define WIDE   1240

typedef struct {
  GtkWidget *card, *title, *sub, *bar, *used, *free, *available, *total;
  char      *directory;
} Card;

typedef struct {
  GtkWidget     *scroll, *grid, *clamp, *empty;
  GPtrArray     *cards;
  char          *key;           /* the mounts the cards are of */
  LoadFsPageHost host;
  int            columns;
} Page;

static void
card_free (gpointer data)
{
  Card *card = data;

  g_free (card->directory);
  g_free (card);
}

static const char *
kind_icon (LoadFsKind kind)
{
  switch (kind)
    {
    case LOAD_FS_REMOVABLE:
      return "load-sd-card-symbolic";
    case LOAD_FS_NETWORK:
      return "load-server-symbolic";
    case LOAD_FS_MEMORY:
      return "load-memory-symbolic";
    default:
      return "load-hard-drive-symbolic";
    }
}

static void
on_launched (GObject *source, GAsyncResult *result, gpointer data)
{
  Page *page = data;
  g_autoptr(GError) error = NULL;

  if (!gtk_file_launcher_launch_finish (GTK_FILE_LAUNCHER (source), result, &error)
      && !g_error_matches (error, GTK_DIALOG_ERROR, GTK_DIALOG_ERROR_DISMISSED) && page->host.message)
    page->host.message (_("Could not open the folder"), page->host.data);
}

static void
on_card_clicked (GtkWidget *button, Page *page)
{
  Card *card = g_object_get_data (G_OBJECT (button), "load-card");
  g_autoptr(GFile) file = g_file_new_for_path (card->directory);
  g_autoptr(GtkFileLauncher) launcher = gtk_file_launcher_new (file);

  gtk_file_launcher_launch (launcher, GTK_WINDOW (gtk_widget_get_root (button)), NULL, on_launched, page);
}

static GtkWidget *
text (const char *css, float xalign)
{
  GtkWidget *label = gtk_label_new (NULL);

  gtk_widget_add_css_class (label, css);
  gtk_label_set_xalign (GTK_LABEL (label), xalign);
  gtk_label_set_wrap (GTK_LABEL (label), TRUE);
  gtk_label_set_wrap_mode (GTK_LABEL (label), PANGO_WRAP_WORD_CHAR);
  return label;
}

/* a name and its value, one over the other */
static GtkWidget *
figure (const char *name, GtkWidget **value)
{
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0), *label = text ("load-figure-name", 0);

  gtk_label_set_text (GTK_LABEL (label), name);
  *value = text ("load-figure-value", 0);
  gtk_box_append (GTK_BOX (box), label);
  gtk_box_append (GTK_BOX (box), *value);
  gtk_widget_set_hexpand (box, TRUE);
  return box;
}

static Card *
card_new (Page *page, const LoadFs *fs)
{
  Card *card = g_new0 (Card, 1);
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0), *head = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 16);
  GtkWidget *names = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0), *icon = gtk_image_new_from_icon_name (kind_icon (fs->kind));
  GtkWidget *figures = gtk_grid_new ();

  card->directory = g_strdup (fs->directory);
  gtk_image_set_pixel_size (GTK_IMAGE (icon), 24);
  gtk_widget_add_css_class (icon, "load-fs-icon");
  gtk_widget_set_valign (icon, GTK_ALIGN_CENTER);
  card->title = text ("load-fs-title", 0);
  card->sub = text ("load-fs-sub", 0);
  gtk_box_append (GTK_BOX (names), card->title);
  gtk_box_append (GTK_BOX (names), card->sub);
  gtk_widget_set_hexpand (names, TRUE);
  gtk_box_append (GTK_BOX (head), icon);
  gtk_box_append (GTK_BOX (head), names);
  gtk_box_append (GTK_BOX (box), head);
  card->bar = gtk_level_bar_new_for_interval (0, 100);
  gtk_level_bar_remove_offset_value (GTK_LEVEL_BAR (card->bar), GTK_LEVEL_BAR_OFFSET_LOW);
  gtk_level_bar_remove_offset_value (GTK_LEVEL_BAR (card->bar), GTK_LEVEL_BAR_OFFSET_HIGH);
  gtk_level_bar_remove_offset_value (GTK_LEVEL_BAR (card->bar), GTK_LEVEL_BAR_OFFSET_FULL);
  /* (the block takes the name of the lowest offset over its value: nearly full from 90 %) */
  gtk_level_bar_add_offset_value (GTK_LEVEL_BAR (card->bar), "load-normal", 90);
  gtk_level_bar_add_offset_value (GTK_LEVEL_BAR (card->bar), "load-full", 100);
  gtk_widget_add_css_class (card->bar, "load-fs-bar");
  gtk_box_append (GTK_BOX (box), card->bar);
  gtk_grid_set_column_homogeneous (GTK_GRID (figures), TRUE);
  gtk_grid_set_column_spacing (GTK_GRID (figures), 8);
  gtk_grid_set_row_spacing (GTK_GRID (figures), 8);
  gtk_grid_attach (GTK_GRID (figures), figure (_("Used"), &card->used), 0, 0, 1, 1);
  gtk_grid_attach (GTK_GRID (figures), figure (_("Free"), &card->free), 1, 0, 1, 1);
  gtk_grid_attach (GTK_GRID (figures), figure (_("Available"), &card->available), 0, 1, 1, 1);
  gtk_grid_attach (GTK_GRID (figures), figure (_("Total"), &card->total), 1, 1, 1, 1);
  gtk_widget_add_css_class (figures, "load-fs-figures");
  gtk_box_append (GTK_BOX (box), figures);
  card->card = vibeos_pressable_new (box);
  vibeos_pressable_set_ripple (VIBEOS_PRESSABLE (card->card), VIBEOS_RIPPLE_BOUNDED, 16);
  gtk_widget_add_css_class (card->card, "vibeos-card");
  gtk_widget_add_css_class (card->card, "load-card");
  gtk_widget_add_css_class (card->card, "load-fs-card");
  gtk_widget_set_valign (card->card, GTK_ALIGN_START);
  g_object_set_data (G_OBJECT (card->card), "load-card", card);
  g_signal_connect (card->card, "clicked", G_CALLBACK (on_card_clicked), page);
  return card;
}

static void
set_label (GtkWidget *label, const char *value)
{
  if (g_strcmp0 (gtk_label_get_text (GTK_LABEL (label)), value))
    gtk_label_set_text (GTK_LABEL (label), value);
}

static void
card_fill (Card *card, const LoadFs *fs)
{
  g_autofree char *used = load_format_size (fs->used), *free_text = load_format_size (fs->free);
  g_autofree char *available = load_format_size (fs->available), *total = load_format_size (fs->total);
  /* TRANSLATORS: a file system's device and type, "/dev/sda2 · ext4" */
  g_autofree char *sub = g_strdup_printf (_("%s · %s"), fs->device, fs->type);
  g_autofree char *used_text = g_strdup_printf ("%s (%d%%)", used, fs->percent);
  /* TRANSLATORS: a file system's card for a screen reader: its directory, the space used and the whole */
  g_autofree char *described = g_strdup_printf (_("%s, %d%% used of %s"), fs->directory, fs->percent, total);

  set_label (card->title, fs->directory);
  set_label (card->sub, sub);
  set_label (card->used, used_text);
  set_label (card->free, free_text);
  set_label (card->available, available);
  set_label (card->total, total);
  gtk_level_bar_set_value (GTK_LEVEL_BAR (card->bar), fs->percent);
  gtk_accessible_update_property (GTK_ACCESSIBLE (card->card), GTK_ACCESSIBLE_PROPERTY_LABEL, described, -1);
}

static void
place (Page *page)
{
  for (guint i = 0; i < page->cards->len; i++)
    {
      Card *card = page->cards->pdata[i];

      /* (held while it is out of the grid) */
      g_object_ref (card->card);
      if (gtk_widget_get_parent (card->card))
        gtk_grid_remove (GTK_GRID (page->grid), card->card);
      if (page->columns == 2)
        gtk_grid_attach (GTK_GRID (page->grid), card->card, i % 2, i / 2, 1, 1);
      else
        gtk_grid_attach (GTK_GRID (page->grid), card->card, 0, i, 1, 1);
      g_object_unref (card->card);
    }
  vibeos_clamp_set_maximum (VIBEOS_CLAMP (page->clamp), page->columns == 2 ? WIDE : COLUMN);
}

void
load_fs_page_update (GtkWidget *widget, gboolean show_all)
{
  Page *page = g_object_get_data (G_OBJECT (widget), "load-fs-page");
  g_autoptr(GPtrArray) list = load_fs_list (show_all, NULL, NULL);
  g_autoptr(GString) key = g_string_new (NULL);

  for (guint i = 0; i < list->len; i++)
    {
      LoadFs *fs = list->pdata[i];

      g_string_append_printf (key, "%s\n%s\n%s\n%d\n", fs->device, fs->directory, fs->type, fs->kind);
    }
  /* other mounts: the cards anew */
  if (g_strcmp0 (key->str, page->key))
    {
      for (guint i = 0; i < page->cards->len; i++)
        gtk_grid_remove (GTK_GRID (page->grid), ((Card *) page->cards->pdata[i])->card);
      g_ptr_array_set_size (page->cards, 0);
      for (guint i = 0; i < list->len; i++)
        g_ptr_array_add (page->cards, card_new (page, list->pdata[i]));
      g_free (page->key);
      page->key = g_strdup (key->str);
      place (page);
    }
  for (guint i = 0; i < list->len; i++)
    card_fill (page->cards->pdata[i], list->pdata[i]);
  gtk_widget_set_visible (page->empty, list->len == 0);
}

void
load_fs_page_set_columns (GtkWidget *widget, int columns)
{
  Page *page = g_object_get_data (G_OBJECT (widget), "load-fs-page");

  columns = columns >= 2 ? 2 : 1;
  if (page->columns == columns)
    return;
  page->columns = columns;
  place (page);
}

static void
page_free (gpointer data)
{
  Page *page = data;

  g_ptr_array_unref (page->cards);
  g_free (page->key);
  g_free (page);
}

GtkWidget *
load_fs_page_new (const LoadFsPageHost *host)
{
  Page *page = g_new0 (Page, 1);
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);

  page->host = *host;
  page->columns = 1;
  page->cards = g_ptr_array_new_with_free_func (card_free);
  page->grid = gtk_grid_new ();
  gtk_grid_set_column_homogeneous (GTK_GRID (page->grid), TRUE);
  gtk_widget_add_css_class (page->grid, "load-cards");
  page->empty = gtk_label_new (_("No file systems"));
  gtk_widget_add_css_class (page->empty, "load-empty");
  gtk_widget_set_visible (page->empty, FALSE);
  gtk_box_append (GTK_BOX (box), page->grid);
  gtk_box_append (GTK_BOX (box), page->empty);
  page->clamp = vibeos_clamp_new (box, COLUMN);
  page->scroll = spongy_scroll_view_new ();
  spongy_scroll_view_set_child (SPONGY_SCROLL_VIEW (page->scroll), page->clamp);
  gtk_widget_set_vexpand (page->scroll, TRUE);
  gtk_widget_add_css_class (page->scroll, "load-page");
  g_object_set_data_full (G_OBJECT (page->scroll), "load-fs-page", page, page_free);
  return page->scroll;
}
