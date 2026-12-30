/* pod-widgets: see pod-widgets.h */
#include "pod-widgets.h"
#include "pod-actions.h"
#include "pod-covers.h"
#include "pod-download.h"
#include "pod-player.h"
#include "pod-settings.h"

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <glib/gstdio.h>
#include <glib/gi18n.h>
#include <math.h>
#include <spongy-gtk.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <vibeos.h>

/* ---- textures from the cache ---------------------------------------------------------------------------------- *
 *
 * A podcast's pictures are often 3000 px: a 12 MB PNG, a 2 MB progressive JPEG. On the S10e one takes 0.36 to 0.64 s
 * to decode at a row's size through gdk-pixbuf (whose loaders there are glycin's, a sandboxed process for each
 * picture), 0.19 to 0.37 s through GTK's own loaders and a scaling down; a row draws it at 192 px. A list flung down
 * a feed binds hundreds of rows a second. So:
 * - a picture is decoded once at each size drawn, PNG and JPEG by GTK's loaders and scaled down here (gdk-pixbuf's
 *   when GTK's refuse one), and that is kept on disk as a small PNG (THUMBS, named by the picture's bytes:
 *   pod-covers.h), which loads again in 1.5 ms;
 * - the decodes, and every file read for them, run on DECODERS threads at a lower priority than the window's, the
 *   latest asked first;
 * - one picture at one size is fetched and decoded once however many rows wait for it, and dropped before it starts
 *   (its fetch cancelled) once none waits any longer: a list flung past a hundred rows decodes the ones it stops on;
 * - the textures made lately are kept in memory, TEXTURE_BUDGET bytes of them, the least lately drawn let go first.
 * The files are pod-covers': kept on disk across starts, asked about again in the background when they are due. */

#define TEXTURE_BUDGET (32 * 1024 * 1024)
#define DECODERS       2
/* sizes kept on disk: a row's and a tile's, not a page's 800 px */
#define THUMB_MAX      400

typedef struct {
  char       *key, *slot;
  GdkTexture *texture;
  gsize       bytes;
} Cached;

static GQueue textures = G_QUEUE_INIT;
static gsize  textures_bytes;

static void
cached_free (Cached *c)
{
  textures_bytes -= c->bytes;
  g_free (c->key);
  g_free (c->slot);
  g_object_unref (c->texture);
  g_free (c);
}

static GdkTexture *
cache_lookup (const char *key)
{
  for (GList *l = textures.head; l; l = l->next)
    {
      Cached *c = l->data;

      if (!strcmp (c->key, key))
        {
          /* the latest used first */
          g_queue_unlink (&textures, l);
          g_queue_push_head_link (&textures, l);
          return c->texture;
        }
    }
  return NULL;
}

static void
cache_add (const char *key, const char *slot, GdkTexture *texture)
{
  Cached *c;

  /* in place of one of the same picture and size (asked for again meanwhile) */
  for (GList *l = textures.head; l; l = l->next)
    if (!strcmp (((Cached *) l->data)->key, key))
      {
        cached_free (l->data);
        g_queue_delete_link (&textures, l);
        break;
      }
  c = g_new0 (Cached, 1);
  c->key = g_strdup (key);
  c->slot = g_strdup (slot);
  c->texture = g_object_ref (texture);
  c->bytes = (gsize) gdk_texture_get_width (texture) * gdk_texture_get_height (texture) * 4;
  textures_bytes += c->bytes;
  g_queue_push_head (&textures, c);
  while (textures_bytes > TEXTURE_BUDGET && textures.length > 1)
    cached_free (g_queue_pop_tail (&textures));
}

/* a slot's picture is another now: its textures let go */
static void
cache_forget (PodCovers *covers, const char *slot)
{
  GList *l = textures.head;

  while (l)
    {
      GList *next = l->next;
      Cached *c = l->data;

      if (!strcmp (c->slot, slot))
        {
          g_queue_delete_link (&textures, l);
          cached_free (c);
        }
      l = next;
    }
}

/* the cache, its "changed" let go of the textures first, before any cover hears it and loads again */
static PodCovers *
covers (void)
{
  static PodCovers *listened;

  if (!listened)
    {
      listened = pod_covers_get_default ();
      g_signal_connect (listened, "changed", G_CALLBACK (cache_forget), NULL);
    }
  return listened;
}

static int
texture_size (int px)
{
  /* sizes rounded up to a few, so that one decode serves rows and pages alike */
  px = MAX (px, 16);
  return px <= 96 ? 96 : px <= 192 ? 192 : px <= 400 ? 400 : 800;
}

static char *
texture_key (const char *slot, int px)
{
  return g_strdup_printf ("%d %s", px, slot);
}

/* a picture at a size, and the callers waiting for it */
typedef struct {
  gint          refs;
  char         *key, *slot, *url;
  int           px;
  guint         seq;            /* when it was asked for: the latest decode first */
  GCancellable *cancellable;    /* cancelled once none waits */
  GList        *waiters;        /* Waiter */
  guint         live;           /* waiters not cancelled */
  /* from the thread */
  GdkTexture   *texture;
  GError       *error;
  gboolean      need_fetch;     /* no file to read, or one that could not be read: to be fetched */
  gboolean      check;          /* its file is due to be asked about again */
  gboolean      fetched;        /* the file was fetched for this load */
} Load;

typedef struct {
  GTask        *task;           /* NULL once answered */
  GCancellable *cancellable;
  gulong        handler;
  Load         *load;
} Waiter;

static GHashTable  *loads;      /* key -> Load, until it is done or none waits */
static GThreadPool *decoders;
static guint        load_seq;
static guint        decodes_run;   /* for the tests: decodes that ran, and those that were dropped */
static guint        decodes_dropped;

static Load *
load_ref (Load *load)
{
  g_atomic_int_inc (&load->refs);
  return load;
}

static void
load_unref (Load *load)
{
  if (!g_atomic_int_dec_and_test (&load->refs))
    return;
  g_free (load->key);
  g_free (load->slot);
  g_free (load->url);
  g_clear_object (&load->cancellable);
  g_clear_object (&load->texture);
  g_clear_error (&load->error);
  g_free (load);
}

static void
load_forget (Load *load)
{
  if (loads && g_hash_table_lookup (loads, load->key) == load)
    g_hash_table_remove (loads, load->key);
}

/* the decode is done (or dropped): every caller still waiting is answered */
static void
load_finish (Load *load)
{
  GList *waiters = g_steal_pointer (&load->waiters);

  load_forget (load);
  if (load->texture)
    cache_add (load->key, load->slot, load->texture);
  for (GList *l = waiters; l; l = l->next)
    {
      Waiter *w = l->data;

      if (w->handler)
        g_cancellable_disconnect (w->cancellable, w->handler);
      if (w->task)
        {
          if (load->texture)
            g_task_return_pointer (w->task, g_object_ref (load->texture), g_object_unref);
          else
            g_task_return_error (w->task, load->error ? g_error_copy (load->error)
                                                      : g_error_new_literal (G_IO_ERROR, G_IO_ERROR_CANCELLED,
                                                                             "dropped"));
          g_object_unref (w->task);
        }
      g_clear_object (&w->cancellable);
      g_free (w);
    }
  g_list_free (waiters);
  /* shown from the file there; its server asked about it in the background */
  if (load->check)
    pod_covers_check (covers (), load->slot, load->url, FALSE);
}

/* a caller stopped waiting: answered at once; the picture dropped when it was the last one */
static void
on_waiter_cancelled (GCancellable *cancellable, gpointer data)
{
  Waiter *w = data;
  Load *load = w->load;
  GTask *task = g_steal_pointer (&w->task);

  /* the handler stays until the load is done: not disconnected from within its own emission */
  if (!task)
    return;
  g_task_return_error_if_cancelled (task);
  g_object_unref (task);
  if (--load->live == 0)
    {
      load_forget (load);
      g_cancellable_cancel (load->cancellable);
    }
}

static void decoders_push (Load *load);

static void
on_fetched (GObject *source, GAsyncResult *result, gpointer data)
{
  Load *load = data;
  g_autofree char *path = pod_covers_fetch_finish (POD_COVERS (source), result, &load->error);

  if (!path || g_cancellable_is_cancelled (load->cancellable))
    {
      load_finish (load);
      load_unref (load);
      return;
    }
  /* decoded now, from the file that came */
  load->fetched = TRUE;
  load->need_fetch = FALSE;
  decoders_push (load);
}

static gboolean
on_decode_done (gpointer data)
{
  Load *load = data;

  /* nothing on disk to show (or a file that could not be read): fetched, then decoded */
  if (load->need_fetch && !load->fetched && !g_cancellable_is_cancelled (load->cancellable))
    {
      g_clear_error (&load->error);
      pod_covers_fetch (covers (), load->slot, load->url, load->cancellable, on_fetched, load);
      return G_SOURCE_REMOVE;
    }
  load_finish (load);
  load_unref (load);
  return G_SOURCE_REMOVE;
}

static GdkTexture *
texture_scaled (GdkTexture *whole, int px)
{
  int w = gdk_texture_get_width (whole), h = gdk_texture_get_height (whole);
  int nw = w >= h ? px : MAX (1, (int) round ((double) w * px / h));
  int nh = h >= w ? px : MAX (1, (int) round ((double) h * px / w));
  gboolean alpha;
  g_autoptr (GdkTextureDownloader) downloader = NULL;
  g_autoptr (GBytes) bytes = NULL;
  g_autoptr (GdkPixbuf) pixbuf = NULL, scaled = NULL;
  g_autoptr (GBytes) pixels = NULL;
  gsize stride;

  switch ((int) gdk_texture_get_format (whole))
    {
    case GDK_MEMORY_R8G8B8:
    case GDK_MEMORY_B8G8R8:
    case GDK_MEMORY_R16G16B16:
    case GDK_MEMORY_R16G16B16_FLOAT:
    case GDK_MEMORY_R32G32B32_FLOAT:
    case GDK_MEMORY_G8:
    case GDK_MEMORY_G16:
      alpha = FALSE;
      break;
    default:
      alpha = TRUE;
    }
  downloader = gdk_texture_downloader_new (whole);
  gdk_texture_downloader_set_format (downloader, alpha ? GDK_MEMORY_R8G8B8A8 : GDK_MEMORY_R8G8B8);
  bytes = gdk_texture_downloader_download_bytes (downloader, &stride);
  pixbuf = gdk_pixbuf_new_from_bytes (bytes, GDK_COLORSPACE_RGB, alpha, 8, w, h, (int) stride);
  scaled = gdk_pixbuf_scale_simple (pixbuf, nw, nh, GDK_INTERP_BILINEAR);
  pixels = gdk_pixbuf_read_pixel_bytes (scaled);
  return gdk_memory_texture_new (nw, nh, alpha ? GDK_MEMORY_R8G8B8A8 : GDK_MEMORY_R8G8B8, pixels,
                                 gdk_pixbuf_get_rowstride (scaled));
}

/* PNG or JPEG: GTK's own loaders read them, gdk-pixbuf's the rest */
static gboolean
gtk_reads (const guchar *head, gsize length)
{
  return length >= 4 && ((head[0] == 0x89 && head[1] == 'P' && head[2] == 'N' && head[3] == 'G')
                         || (head[0] == 0xff && head[1] == 0xd8 && head[2] == 0xff));
}

/* a picture's bytes, `px` across at most */
static GdkTexture *
decode_bytes (GBytes *bytes, int px, GError **error)
{
  gsize length;
  const guchar *head = g_bytes_get_data (bytes, &length);
  g_autoptr (GInputStream) stream = NULL;
  g_autoptr (GdkPixbuf) pixbuf = NULL;
  g_autoptr (GBytes) pixels = NULL;

  if (gtk_reads (head, length))
    {
      g_autoptr (GdkTexture) whole = gdk_texture_new_from_bytes (bytes, NULL);

      if (whole && gdk_texture_get_width (whole) <= px && gdk_texture_get_height (whole) <= px)
        return g_steal_pointer (&whole);
      if (whole)
        return texture_scaled (whole, px);
      /* GTK's loaders refuse some that gdk-pixbuf's read (a JPEG cut short, one in CMYK) */
    }
  /* decoded at the size it is drawn: a 3000 px picture is not kept whole for a 56 dp row */
  stream = g_memory_input_stream_new_from_bytes (bytes);
  pixbuf = gdk_pixbuf_new_from_stream_at_scale (stream, px, px, TRUE, NULL, error);
  if (!pixbuf)
    return NULL;
  pixels = gdk_pixbuf_read_pixel_bytes (pixbuf);
  return gdk_memory_texture_new (gdk_pixbuf_get_width (pixbuf), gdk_pixbuf_get_height (pixbuf),
                                 gdk_pixbuf_get_has_alpha (pixbuf) ? GDK_MEMORY_R8G8B8A8 : GDK_MEMORY_R8G8B8,
                                 pixels, gdk_pixbuf_get_rowstride (pixbuf));
}

/* a small copy written whole, beside where it goes: never half a file, never two threads' writes mixed */
static void
save_thumb (GdkTexture *texture, const char *sha1, int px)
{
  static gint serial;
  g_autofree char *path = pod_covers_thumb (sha1, px);
  g_autofree char *part = g_strdup_printf ("%s.%d-%d.part", path, (int) getpid (), g_atomic_int_add (&serial, 1));

  if (gdk_texture_save_to_png (texture, part))
    g_rename (part, path);
  else
    g_unlink (part);
}

/* the picture at the load's size, from what is on disk: its small copy, else its file; `need_fetch` when there is
 * neither (or the file could not be read, and was not just fetched) */
static GdkTexture *
decode (Load *load, GError **error)
{
  g_autoptr (PodCoverInfo) info = NULL;
  g_autofree char *path = NULL, *sha1 = NULL;
  g_autoptr (GBytes) bytes = NULL;
  GdkTexture *texture;
  gsize length;

  /* a local file (a test's, a folder's) is read as it is */
  if (g_str_has_prefix (load->url, "file://"))
    {
      g_autofree char *local = g_filename_from_uri (load->url, NULL, error);
      g_autoptr (GMappedFile) mapped = local ? g_mapped_file_new (local, FALSE, error) : NULL;

      if (!mapped)
        return NULL;
      bytes = g_mapped_file_get_bytes (mapped);
      return decode_bytes (bytes, load->px, error);
    }
  info = pod_covers_open (load->slot, load->url);
  if (info)
    {
      load->check = pod_cover_info_due (info, load->slot, load->url);
      /* it came, and is no picture this can show: not tried again until its server is asked again */
      if (info->bad)
        {
          g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "%s cannot be shown", load->url);
          return NULL;
        }
      /* decoded before at this size */
      if (info->sha1 && load->px <= THUMB_MAX)
        {
          g_autofree char *thumb = pod_covers_thumb (info->sha1, load->px);

          if (g_file_test (thumb, G_FILE_TEST_EXISTS))
            {
              texture = gdk_texture_new_from_filename (thumb, NULL);
              if (texture)
                {
                  pod_covers_touch (load->slot);
                  return texture;
                }
              g_unlink (thumb);
            }
        }
    }
  path = pod_covers_file (load->slot);
  {
    g_autoptr (GMappedFile) mapped = g_mapped_file_new (path, FALSE, NULL);

    if (!mapped)
      {
        load->need_fetch = TRUE;
        return NULL;
      }
    /* mapped, not copied: a file replaced meanwhile is renamed over, never written in place */
    bytes = g_mapped_file_get_bytes (mapped);
  }
  length = g_bytes_get_size (bytes);
  sha1 = g_compute_checksum_for_bytes (G_CHECKSUM_SHA1, bytes);
  texture = decode_bytes (bytes, load->px, error);
  if (!texture)
    {
      /* spoilt on disk: fetched again; as it came: kept as one that cannot be shown */
      pod_covers_broken (load->slot, load->fetched);
      if (!load->fetched)
        {
          g_clear_error (error);
          load->need_fetch = TRUE;
        }
      return NULL;
    }
  /* other bytes than noted (another process replaced it): noted, so that its small copies are found */
  if (!info || g_strcmp0 (info->sha1, sha1))
    pod_covers_note (load->slot, sha1, (gint64) length);
  if (load->px <= THUMB_MAX)
    save_thumb (texture, sha1, load->px);
  pod_covers_touch (load->slot);
  return texture;
}

static void
decode_in_thread (gpointer data, gpointer unused)
{
  Load *load = data;
  static GPrivate niced;

  /* below the window's thread: a fling's decodes do not take its frames */
  if (!g_private_get (&niced))
    {
      setpriority (PRIO_PROCESS, (id_t) syscall (SYS_gettid), 10);
      g_private_set (&niced, GINT_TO_POINTER (1));
    }
  if (g_cancellable_is_cancelled (load->cancellable))
    g_atomic_int_inc (&decodes_dropped);
  else
    {
      g_atomic_int_inc (&decodes_run);
      load->texture = decode (load, &load->error);
    }
  g_idle_add_full (G_PRIORITY_DEFAULT, on_decode_done, load, NULL);
}

/* the latest asked first */
static gint
latest_first (gconstpointer a, gconstpointer b, gpointer data)
{
  const Load *x = a, *y = b;

  return x->seq < y->seq ? 1 : x->seq > y->seq ? -1 : 0;
}

static void
decoders_push (Load *load)
{
  if (!decoders)
    {
      /* threads of its own: their lower priority is not handed on to other pools' work */
      decoders = g_thread_pool_new (decode_in_thread, NULL, DECODERS, TRUE, NULL);
      g_thread_pool_set_sort_function (decoders, latest_first, NULL);
    }
  g_thread_pool_push (decoders, load, NULL);
}

/* pushed once this turn of the main loop is over: a list flung past a row has let its load go by then, so that the
 * decoders drop it rather than start it */
static gboolean
push_when_idle (gpointer data)
{
  decoders_push (data);
  return G_SOURCE_REMOVE;
}

void
pod_texture_load (const char *slot, const char *url, int px, GCancellable *cancellable,
                  GAsyncReadyCallback callback, gpointer data)
{
  GTask *task = g_task_new (NULL, cancellable, callback, data);
  g_autofree char *key = NULL;
  GdkTexture *known;
  Load *load;
  Waiter *w;

  g_task_set_source_tag (task, pod_texture_load);
  if (!url || !*url)
    {
      g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "no picture");
      g_object_unref (task);
      return;
    }
  if (!slot || !*slot)
    slot = url;
  /* the cache's folders named before a decoder asks */
  covers ();
  px = texture_size (px);
  key = texture_key (slot, px);
  known = cache_lookup (key);
  if (known)
    {
      g_task_return_pointer (task, g_object_ref (known), g_object_unref);
      g_object_unref (task);
      return;
    }
  if (g_task_return_error_if_cancelled (task))
    {
      g_object_unref (task);
      return;
    }
  if (!loads)
    loads = g_hash_table_new_full (g_str_hash, g_str_equal, NULL, (GDestroyNotify) load_unref);
  load = g_hash_table_lookup (loads, key);
  /* the same slot asked for with another picture (its feed names a new one): a load of its own */
  if (load && g_strcmp0 (load->url, url))
    {
      load_forget (load);
      load = NULL;
    }
  if (!load)
    {
      load = g_new0 (Load, 1);
      load->refs = 1;
      load->key = g_steal_pointer (&key);
      load->slot = g_strdup (slot);
      load->url = g_strdup (url);
      load->px = px;
      load->cancellable = g_cancellable_new ();
      g_hash_table_insert (loads, load->key, load);
      /* the files are read on the decoders' threads too: none on the window's */
      g_idle_add_full (G_PRIORITY_DEFAULT, push_when_idle, load_ref (load), NULL);
    }
  load->seq = ++load_seq;
  w = g_new0 (Waiter, 1);
  w->task = task;
  w->load = load;
  load->waiters = g_list_prepend (load->waiters, w);
  load->live++;
  if (cancellable)
    {
      w->cancellable = g_object_ref (cancellable);
      w->handler = g_cancellable_connect (cancellable, G_CALLBACK (on_waiter_cancelled), w, NULL);
    }
}

GdkTexture *
pod_texture_load_finish (GAsyncResult *result, GError **error)
{
  return g_task_propagate_pointer (G_TASK (result), error);
}

void
pod_texture_counts (guint *run, guint *dropped)
{
  *run = g_atomic_int_get (&decodes_run);
  *dropped = g_atomic_int_get (&decodes_dropped);
}

void
pod_texture_cache_clear (void)
{
  while (textures.length)
    cached_free (g_queue_pop_head (&textures));
}

/* ---- PodCover ------------------------------------------------------------------------------------------------- */

struct _PodCover {
  GtkWidget     parent_instance;
  int           size;
  double        radius;
  char         *slot, *url;     /* the picture: its slot in the cache, its address */
  char         *fb_slot, *fb_url;  /* its podcast's cover, shown while the picture is not there or cannot be had */
  char         *title;
  GdkTexture   *texture;
  gboolean      fallback;       /* the texture is the podcast's cover */
  GCancellable *cancellable;    /* the picture loading; NULL once loaded */
  GCancellable *fb_cancellable; /* the podcast's cover loading */
  int           loaded_px;
  gboolean      failed;         /* the picture could not be had (until it changes, or the network comes back) */
  gboolean      fb_failed;
  gboolean      listening;      /* to the cache's "changed" and "retry" */
};

G_DEFINE_FINAL_TYPE (PodCover, pod_cover, GTK_TYPE_WIDGET)

GdkRGBA
pod_tint_for (const char *title)
{
  static const char *const tints[] = { "#8E24AA", "#3949AB", "#00897B", "#F4511E", "#6D4C41", "#039BE5", "#7CB342",
                                       "#D81B60", "#5E35B1", "#FB8C00" };
  GdkRGBA rgba;
  guint hash = title ? g_str_hash (title) : 0;

  gdk_rgba_parse (&rgba, tints[hash % G_N_ELEMENTS (tints)]);
  return rgba;
}

static char *
initial_of (const char *title)
{
  gunichar c;

  if (!title)
    return g_strdup ("");
  /* past "The " and the like: the name's first letter */
  while (*title && !g_unichar_isalnum (g_utf8_get_char (title)))
    title = g_utf8_next_char (title);
  if (!*title)
    return g_strdup ("");
  c = g_unichar_toupper (g_utf8_get_char (title));
  return g_ucs4_to_utf8 (&c, 1, NULL, NULL, NULL);
}

static void
show (PodCover *self, GdkTexture *texture, gboolean fallback)
{
  if (self->texture != texture || self->fallback != fallback)
    gtk_widget_queue_draw (GTK_WIDGET (self));
  g_set_object (&self->texture, texture);
  self->fallback = fallback;
}

static void load_fallback (PodCover *self, int px);

static void
on_texture (GObject *source, GAsyncResult *result, gpointer data)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (GdkTexture) texture = pod_texture_load_finish (result, &error);
  PodCover *self = POD_COVER (data);

  if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
      /* loaded (or not to be): another pod_cover_set of the same picture asks again */
      g_clear_object (&self->cancellable);
      if (texture)
        {
          show (self, texture, FALSE);
          /* the podcast's cover no longer wanted */
          g_cancellable_cancel (self->fb_cancellable);
          g_clear_object (&self->fb_cancellable);
        }
      else
        {
          /* not asked for again by the same picture's updates: the podcast's cover, else the placeholder, stays */
          self->failed = TRUE;
          if (!self->fallback)
            load_fallback (self, self->loaded_px);
        }
    }
  g_object_unref (self);
}

static void
on_fallback_texture (GObject *source, GAsyncResult *result, gpointer data)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (GdkTexture) texture = pod_texture_load_finish (result, &error);
  PodCover *self = POD_COVER (data);

  if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
      g_clear_object (&self->fb_cancellable);
      /* the picture itself not there yet (or not to be had) */
      if (texture && (!self->texture || self->fallback))
        show (self, texture, TRUE);
      else if (!texture)
        self->fb_failed = TRUE;
    }
  g_object_unref (self);
}

static void
load (PodCover *self, int px)
{
  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  if (!self->url)
    return;
  self->loaded_px = px;
  self->cancellable = g_cancellable_new ();
  pod_texture_load (self->slot, self->url, px, self->cancellable, on_texture, g_object_ref (self));
}

/* the podcast's cover, while the picture is not there: from memory at once, else loaded */
static void
load_fallback (PodCover *self, int px)
{
  g_autofree char *key = NULL;
  GdkTexture *known;

  if (!self->fb_url || self->fb_cancellable || self->fb_failed || (self->texture && !self->fallback))
    return;
  key = texture_key (self->fb_slot, texture_size (px));
  known = cache_lookup (key);
  if (known)
    {
      show (self, known, TRUE);
      return;
    }
  self->fb_cancellable = g_cancellable_new ();
  pod_texture_load (self->fb_slot, self->fb_url, px, self->fb_cancellable, on_fallback_texture,
                    g_object_ref (self));
}

/* the size it will be drawn at: its own, or (filling) what it has now, else a tile's; larger once drawn larger */
static int
wanted_px (PodCover *self)
{
  int px = (self->size > 0 ? self->size : MAX (gtk_widget_get_width (GTK_WIDGET (self)), 120)) * 3;

  return MAX (px, self->loaded_px);
}

/* the picture shown as soon as can be: from memory at once, else the podcast's cover from memory while it loads */
static void
start (PodCover *self)
{
  int px = wanted_px (self);
  int rounded = texture_size (px);
  g_autofree char *key = NULL;
  GdkTexture *known;

  if (!self->url)
    {
      load_fallback (self, px);
      return;
    }
  if (self->cancellable || self->failed)
    return;
  key = texture_key (self->slot, rounded);
  known = cache_lookup (key);
  if (known)
    {
      /* at once, from memory: no placeholder flashing as a list recycles its rows */
      show (self, known, FALSE);
      self->loaded_px = rounded;
      return;
    }
  load (self, px);
  if (!self->texture || self->fallback)
    load_fallback (self, px);
}

/* a picture it shows (or stands in with) is another now: loaded again, what it shows staying until then */
static void
on_slot_changed (PodCovers *covers, const char *slot, PodCover *self)
{
  if (!g_strcmp0 (slot, self->slot) && !self->cancellable)
    {
      self->failed = FALSE;
      load (self, wanted_px (self));
    }
  if (!g_strcmp0 (slot, self->fb_slot))
    {
      self->fb_failed = FALSE;
      if (!self->fb_cancellable && (!self->texture || self->fallback))
        load_fallback (self, wanted_px (self));
    }
}

/* the network back: what could not be had asked for again */
static void
on_retry (PodCovers *covers, PodCover *self)
{
  gboolean fallback_failed = self->fb_failed;

  self->fb_failed = FALSE;
  if (self->failed)
    {
      self->failed = FALSE;
      start (self);
    }
  else if (fallback_failed && (!self->texture || self->fallback))
    load_fallback (self, wanted_px (self));
}

static void
pod_cover_measure (GtkWidget *widget, GtkOrientation orientation, int for_size, int *minimum, int *natural,
                   int *minimum_baseline, int *natural_baseline)
{
  PodCover *self = POD_COVER (widget);

  if (self->size > 0)
    *minimum = *natural = self->size;
  else
    {
      /* square: as tall as it is wide */
      *minimum = 24;
      *natural = for_size > 0 ? for_size : 96;
      if (orientation == GTK_ORIENTATION_VERTICAL && for_size > 0)
        *minimum = for_size;
    }
}

static GtkSizeRequestMode
pod_cover_get_request_mode (GtkWidget *widget)
{
  return POD_COVER (widget)->size > 0 ? GTK_SIZE_REQUEST_CONSTANT_SIZE : GTK_SIZE_REQUEST_HEIGHT_FOR_WIDTH;
}

static void
pod_cover_snapshot (GtkWidget *widget, GtkSnapshot *snapshot)
{
  PodCover *self = POD_COVER (widget);
  int w = gtk_widget_get_width (widget), h = gtk_widget_get_height (widget);
  float side = MIN (w, h);
  graphene_rect_t box = GRAPHENE_RECT_INIT ((w - side) / 2, (h - side) / 2, side, side);
  GskRoundedRect clip;
  int px = (int) (side * vibeos_device_scale (widget));

  if (side <= 0)
    return;
  /* drawn larger than it was loaded for (a tile on a wider screen): loaded again, larger */
  if (self->url && !self->failed && px > self->loaded_px * 1.2 && self->loaded_px < 800)
    load (self, px);
  gsk_rounded_rect_init_from_rect (&clip, &box, self->radius >= 0 ? self->radius : side / 8);
  gtk_snapshot_push_rounded_clip (snapshot, &clip);
  if (self->texture)
    gtk_snapshot_append_scaled_texture (snapshot, self->texture, GSK_SCALING_FILTER_TRILINEAR, &box);
  else
    {
      GdkRGBA tint = pod_tint_for (self->title);
      g_autofree char *initial = initial_of (self->title);

      gtk_snapshot_append_color (snapshot, &tint, &box);
      if (*initial)
        {
          PangoLayout *layout = gtk_widget_create_pango_layout (widget, initial);
          PangoFontDescription *font = pango_font_description_from_string ("sans 600");
          GdkRGBA white = { 1, 1, 1, 0.92 };
          int lw, lh;

          pango_font_description_set_absolute_size (font, side * 0.45 * PANGO_SCALE);
          pango_layout_set_font_description (layout, font);
          pango_layout_get_pixel_size (layout, &lw, &lh);
          gtk_snapshot_save (snapshot);
          gtk_snapshot_translate (snapshot, &GRAPHENE_POINT_INIT (box.origin.x + (side - lw) / 2,
                                                                  box.origin.y + (side - lh) / 2));
          gtk_snapshot_append_layout (snapshot, layout, &white);
          gtk_snapshot_restore (snapshot);
          pango_font_description_free (font);
          g_object_unref (layout);
        }
    }
  gtk_snapshot_pop (snapshot);
}

static void
pod_cover_dispose (GObject *object)
{
  PodCover *self = POD_COVER (object);

  g_cancellable_cancel (self->cancellable);
  g_clear_object (&self->cancellable);
  g_cancellable_cancel (self->fb_cancellable);
  g_clear_object (&self->fb_cancellable);
  g_clear_object (&self->texture);
  G_OBJECT_CLASS (pod_cover_parent_class)->dispose (object);
}

static void
pod_cover_finalize (GObject *object)
{
  PodCover *self = POD_COVER (object);

  g_free (self->slot);
  g_free (self->url);
  g_free (self->fb_slot);
  g_free (self->fb_url);
  g_free (self->title);
  G_OBJECT_CLASS (pod_cover_parent_class)->finalize (object);
}

static void
pod_cover_class_init (PodCoverClass *klass)
{
  GtkWidgetClass *widget_class = GTK_WIDGET_CLASS (klass);

  G_OBJECT_CLASS (klass)->dispose = pod_cover_dispose;
  G_OBJECT_CLASS (klass)->finalize = pod_cover_finalize;
  widget_class->measure = pod_cover_measure;
  widget_class->get_request_mode = pod_cover_get_request_mode;
  widget_class->snapshot = pod_cover_snapshot;
  gtk_widget_class_set_css_name (widget_class, "podcover");
  gtk_widget_class_set_accessible_role (widget_class, GTK_ACCESSIBLE_ROLE_IMG);
}

static void
pod_cover_init (PodCover *self)
{
  self->radius = -1;
  gtk_widget_add_css_class (GTK_WIDGET (self), "pod-cover");
}

GtkWidget *
pod_cover_new (int size)
{
  PodCover *self = g_object_new (POD_TYPE_COVER, NULL);

  self->size = size;
  return GTK_WIDGET (self);
}

GdkTexture *
pod_cover_get_texture (PodCover *self)
{
  return self->texture;
}

gboolean
pod_cover_shows_fallback (PodCover *self)
{
  return self->texture && self->fallback;
}

void
pod_cover_set_radius (PodCover *self, double radius)
{
  self->radius = radius;
  gtk_widget_queue_draw (GTK_WIDGET (self));
}

static gboolean
replace (char **field, const char *value)
{
  if (!g_strcmp0 (*field, value))
    return FALSE;
  g_free (*field);
  *field = g_strdup (value);
  return TRUE;
}

void
pod_cover_set_picture (PodCover *self, const char *slot, const char *url, const char *fallback_slot,
                       const char *fallback_url, const char *title)
{
  gboolean new_picture, new_fallback;

  if (url && !*url)
    url = NULL;
  if (!url)
    slot = NULL;
  else if (!slot || !*slot)
    slot = url;
  if (fallback_url && !*fallback_url)
    fallback_url = NULL;
  if (!fallback_url || !g_strcmp0 (fallback_slot, slot))
    fallback_slot = fallback_url = NULL;
  else if (!fallback_slot || !*fallback_slot)
    fallback_slot = fallback_url;
  /* the same, or the same picture still loading (a row updated as its episode downloads): left as it is */
  if (!g_strcmp0 (slot, self->slot) && !g_strcmp0 (url, self->url) && !g_strcmp0 (fallback_slot, self->fb_slot)
      && !g_strcmp0 (fallback_url, self->fb_url) && !g_strcmp0 (title, self->title)
      && ((self->texture && !self->fallback) || !self->url || self->cancellable || self->failed))
    return;
  if (!self->listening)
    {
      self->listening = TRUE;
      g_signal_connect_object (covers (), "changed", G_CALLBACK (on_slot_changed), self, 0);
      g_signal_connect_object (covers (), "retry", G_CALLBACK (on_retry), self, 0);
    }
  if (replace (&self->title, title) && title)
    gtk_accessible_update_property (GTK_ACCESSIBLE (self), GTK_ACCESSIBLE_PROPERTY_LABEL, title, -1);
  new_picture = replace (&self->slot, slot) | replace (&self->url, url);
  new_fallback = replace (&self->fb_slot, fallback_slot) | replace (&self->fb_url, fallback_url);
  if (new_picture)
    {
      /* the last picture's load dropped, and what it showed */
      g_cancellable_cancel (self->cancellable);
      g_clear_object (&self->cancellable);
      self->failed = FALSE;
      if (!self->fallback || new_fallback)
        g_clear_object (&self->texture);
    }
  if (new_fallback)
    {
      g_cancellable_cancel (self->fb_cancellable);
      g_clear_object (&self->fb_cancellable);
      self->fb_failed = FALSE;
      if (self->fallback)
        g_clear_object (&self->texture);
    }
  gtk_widget_queue_draw (GTK_WIDGET (self));
  start (self);
}

void
pod_cover_set (PodCover *self, const char *url, const char *title)
{
  pod_cover_set_picture (self, url, url, NULL, NULL, title);
}

void
pod_cover_set_feed (PodCover *self, PodFeed *feed)
{
  g_autofree char *slot = feed ? pod_covers_feed_slot (feed->url) : NULL;

  pod_cover_set_picture (self, slot, feed ? feed->image : NULL, NULL, NULL, feed ? pod_feed_get_title (feed) : NULL);
}

void
pod_cover_set_episode (PodCover *self, PodEpisode *episode, const char *picture, const char *title)
{
  g_autofree char *slot = NULL, *fallback = NULL;
  const char *url = NULL, *fallback_url = NULL;

  if (episode)
    pod_covers_episode (episode, &slot, &url, &fallback, &fallback_url);
  /* another picture (a chapter's) in its place: the episode's own stands in for it meanwhile */
  if (picture && *picture && g_strcmp0 (picture, url))
    {
      pod_cover_set_picture (self, picture, picture, slot ? slot : fallback, slot ? url : fallback_url,
                             title ? title : episode ? episode->feed_title : NULL);
      return;
    }
  pod_cover_set_picture (self, slot, url, fallback, fallback_url,
                         title ? title : episode ? episode->feed_title : NULL);
}

/* ---- the texts -------------------------------------------------------------------------------------------------- */

char *
pod_format_time (gint64 ms)
{
  gint64 s = MAX (ms, 0) / 1000;

  if (s >= 3600)
    return g_strdup_printf ("%" G_GINT64_FORMAT ":%02d:%02d", s / 3600, (int) (s / 60 % 60), (int) (s % 60));
  return g_strdup_printf ("%d:%02d", (int) (s / 60), (int) (s % 60));
}

char *
pod_format_duration (gint64 ms)
{
  gint64 minutes = (ms + 30000) / 60000;

  if (ms <= 0)
    return g_strdup ("");
  if (ms < 60000)
    /* TRANSLATORS: a length in seconds, short */
    return g_strdup_printf (_("%d s"), (int) (ms / 1000));
  if (minutes < 60)
    /* TRANSLATORS: a length in minutes, short */
    return g_strdup_printf (_("%d min"), (int) minutes);
  if (minutes % 60 == 0)
    /* TRANSLATORS: a length in hours, short */
    return g_strdup_printf (_("%d hr"), (int) (minutes / 60));
  /* TRANSLATORS: a length in hours and minutes, short */
  return g_strdup_printf (_("%d hr %d min"), (int) (minutes / 60), (int) (minutes % 60));
}

char *
pod_format_date (gint64 unix_seconds)
{
  g_autoptr (GDateTime) when = NULL;
  g_autoptr (GDateTime) now = g_date_time_new_now_local ();
  int days;

  if (unix_seconds <= 0)
    return g_strdup ("");
  when = g_date_time_new_from_unix_local (unix_seconds);
  {
    g_autoptr (GDateTime) a = g_date_time_new_local (g_date_time_get_year (when), g_date_time_get_month (when),
                                                     g_date_time_get_day_of_month (when), 0, 0, 0);
    g_autoptr (GDateTime) b = g_date_time_new_local (g_date_time_get_year (now), g_date_time_get_month (now),
                                                     g_date_time_get_day_of_month (now), 0, 0, 0);

    days = (int) (g_date_time_difference (b, a) / G_TIME_SPAN_DAY);
  }
  if (days == 0)
    return g_strdup (_("Today"));
  if (days == 1)
    return g_strdup (_("Yesterday"));
  if (g_date_time_get_year (when) == g_date_time_get_year (now))
    /* TRANSLATORS: an episode's date this year, as strftime has it: "3 Dec" */
    return g_date_time_format (when, _("%-d %b"));
  /* TRANSLATORS: an episode's date in another year, as strftime has it: "3 Dec 2025" */
  return g_date_time_format (when, _("%-d %b %Y"));
}

char *
pod_format_size (gint64 bytes)
{
  if (bytes <= 0)
    return g_strdup ("");
  return g_format_size_full (bytes, G_FORMAT_SIZE_DEFAULT);
}

char *
pod_episode_meta (PodEpisode *episode)
{
  g_autofree char *date = pod_format_date (episode->pub_date);
  g_autofree char *length = NULL;
  g_autofree char *size = pod_format_size (episode->downloaded > 0 ? episode->downloaded : episode->size);
  GString *out = g_string_new (date);

  /* in progress: what is left, as the original's list says it */
  if (pod_episode_in_progress (episode) && episode->duration_ms > episode->position_ms)
    {
      g_autofree char *left = pod_format_duration (episode->duration_ms - episode->position_ms);

      /* TRANSLATORS: the time left of an episode heard in part: "12 min left" */
      length = g_strdup_printf (_("%s left"), left);
    }
  else
    length = pod_format_duration (episode->duration_ms);
  if (*length)
    g_string_append_printf (out, "%s%s", out->len ? " · " : "", length);
  if (*size && (pod_episode_is_downloaded (episode) || episode->size > 0))
    g_string_append_printf (out, "%s%s", out->len ? " · " : "", size);
  return g_string_free (out, FALSE);
}

/* ---- PodEpisodeRow ------------------------------------------------------------------------------------------------ */

struct _PodEpisodeRow {
  GtkWidget    parent_instance;
  PodRowFlags  flags;
  PodEpisode  *episode;
  gulong       changed_id, progress_id;
  const char  *icon;            /* the end button's, as set */
  GtkWidget   *press, *box, *handle, *cover, *podcast, *title, *meta_box, *meta, *dot, *progress;
  GtkWidget   *icon_queue, *icon_download, *icon_star, *icon_video;
  GtkWidget   *action, *action_icon, *ring, *check;
  gboolean     selecting;
};

enum { ROW_ACTIVATE, ROW_MENU, ROW_TOGGLED, N_ROW_SIGNALS };
static guint row_signals[N_ROW_SIGNALS];

G_DEFINE_FINAL_TYPE (PodEpisodeRow, pod_episode_row, GTK_TYPE_WIDGET)

/* the download's ring round the end button */
#define POD_TYPE_RING (pod_ring_get_type ())
G_DECLARE_FINAL_TYPE (PodRing, pod_ring, POD, RING, GtkWidget)

struct _PodRing {
  GtkWidget parent_instance;
  double    fraction;           /* < 0: none */
};

G_DEFINE_FINAL_TYPE (PodRing, pod_ring, GTK_TYPE_WIDGET)

static void
pod_ring_snapshot (GtkWidget *widget, GtkSnapshot *snapshot)
{
  PodRing *self = POD_RING (widget);
  int w = gtk_widget_get_width (widget), h = gtk_widget_get_height (widget);
  double r = MIN (w, h) / 2.0 - 4;
  cairo_t *cr;
  GdkRGBA track = vibeos_color (VIBEOS_SURFACE_CONTAINER_HIGHEST), fill = vibeos_color (VIBEOS_PRIMARY);

  if (self->fraction < 0 || r <= 0)
    return;
  cr = gtk_snapshot_append_cairo (snapshot, &GRAPHENE_RECT_INIT (0, 0, w, h));
  cairo_set_line_width (cr, 2.5);
  gdk_cairo_set_source_rgba (cr, &track);
  cairo_arc (cr, w / 2.0, h / 2.0, r, 0, 2 * G_PI);
  cairo_stroke (cr);
  gdk_cairo_set_source_rgba (cr, &fill);
  cairo_set_line_cap (cr, CAIRO_LINE_CAP_ROUND);
  cairo_arc (cr, w / 2.0, h / 2.0, r, -G_PI / 2, -G_PI / 2 + 2 * G_PI * MAX (self->fraction, 0.02));
  cairo_stroke (cr);
  cairo_destroy (cr);
}

static void
pod_ring_class_init (PodRingClass *klass)
{
  GTK_WIDGET_CLASS (klass)->snapshot = pod_ring_snapshot;
}

static void
pod_ring_init (PodRing *self)
{
  self->fraction = -1;
  gtk_widget_set_can_target (GTK_WIDGET (self), FALSE);
}

static void
ring_set (GtkWidget *ring, double fraction)
{
  if (POD_RING (ring)->fraction != fraction)
    {
      POD_RING (ring)->fraction = fraction;
      gtk_widget_queue_draw (ring);
    }
}

static GtkWidget *
meta_icon (const char *name)
{
  GtkWidget *icon = gtk_image_new_from_icon_name (name);

  gtk_widget_add_css_class (icon, "pod-meta-icon");
  gtk_widget_set_valign (icon, GTK_ALIGN_CENTER);
  gtk_widget_set_visible (icon, FALSE);
  return icon;
}

static void
ring_update (PodEpisodeRow *self)
{
  PodEpisode *e = self->episode;

  ring_set (self->ring, e->download == POD_DOWNLOAD_RUNNING ? e->progress : e->download == POD_DOWNLOAD_QUEUED ? 0 : -1);
}

static void
update_row (PodEpisodeRow *self)
{
  PodEpisode *e = self->episode;
  PodPlayer *player = pod_player_get_default ();
  PodEpisode *playing = pod_player_get_episode (player);
  gboolean current = e && playing && playing->id == e->id;
  gboolean downloading = e && (e->download == POD_DOWNLOAD_RUNNING || e->download == POD_DOWNLOAD_QUEUED);
  const char *icon, *label;
  g_autofree char *meta = NULL;

  if (!e)
    return;
  gtk_widget_set_visible (self->cover, (self->flags & POD_ROW_COVER) != 0);
  if (self->flags & POD_ROW_COVER)
    pod_cover_set_episode (POD_COVER (self->cover), e, NULL, NULL);
  gtk_widget_set_visible (self->handle, (self->flags & POD_ROW_HANDLE) != 0);
  gtk_widget_set_visible (self->podcast, (self->flags & POD_ROW_PODCAST) && e->feed_title);
  gtk_label_set_text (GTK_LABEL (self->podcast), e->feed_title ? e->feed_title : "");
  gtk_label_set_text (GTK_LABEL (self->title), e->title ? e->title : "");
  meta = pod_episode_meta (e);
  gtk_label_set_text (GTK_LABEL (self->meta), meta);
  gtk_widget_set_visible (self->dot, e->state == POD_STATE_NEW);
  gtk_widget_set_visible (self->icon_queue, e->in_queue);
  gtk_widget_set_visible (self->icon_download, pod_episode_is_downloaded (e));
  gtk_widget_set_visible (self->icon_star, e->favorite);
  gtk_widget_set_visible (self->icon_video, pod_episode_is_video (e));
  if (pod_episode_in_progress (e) && e->duration_ms > 0)
    {
      gtk_progress_bar_set_fraction (GTK_PROGRESS_BAR (self->progress), (double) e->position_ms / e->duration_ms);
      gtk_widget_set_visible (self->progress, TRUE);
    }
  else
    gtk_widget_set_visible (self->progress, FALSE);
  if (e->state == POD_STATE_PLAYED)
    gtk_widget_add_css_class (GTK_WIDGET (self), "pod-played");
  else
    gtk_widget_remove_css_class (GTK_WIDGET (self), "pod-played");
  if (current)
    gtk_widget_add_css_class (GTK_WIDGET (self), "pod-current");
  else
    gtk_widget_remove_css_class (GTK_WIDGET (self), "pod-current");

  /* the end button, as the original's: what a tap does next */
  if (current && pod_player_is_playing (player))
    icon = "pod-pause-symbolic", label = _("Pause");
  else if (downloading)
    icon = "pod-cancel-symbolic", label = _("Cancel download");
  else if (pod_episode_is_downloaded (e) || current)
    icon = "pod-play-symbolic", label = _("Play");
  else if (g_settings_get_boolean (pod_settings (), "prefer-streaming") || pod_episode_is_video (e))
    icon = "pod-stream-symbolic", label = _("Stream");
  else
    icon = "pod-download-symbolic", label = _("Download");
  /* set again, a GtkImage is cleared and sized again, and the list laid out again: only when it is another */
  if (g_strcmp0 (self->icon, icon))
    {
      self->icon = icon;
      gtk_image_set_from_icon_name (GTK_IMAGE (self->action_icon), icon);
      gtk_accessible_update_property (GTK_ACCESSIBLE (self->action), GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
    }
  if (current || downloading)
    gtk_widget_add_css_class (self->action, "pod-accent");
  else
    gtk_widget_remove_css_class (self->action, "pod-accent");
  ring_update (self);
  gtk_widget_set_visible (self->action, !self->selecting && !(self->flags & POD_ROW_NO_ACTION));
  gtk_widget_set_visible (self->check, self->selecting);
  {
    g_autofree char *described = g_strdup_printf ("%s, %s", e->title ? e->title : "", meta);

    gtk_accessible_update_property (GTK_ACCESSIBLE (self->press), GTK_ACCESSIBLE_PROPERTY_LABEL, described, -1);
  }
}

static void
on_episode_changed (PodEpisode *e, PodEpisodeRow *self)
{
  update_row (self);
}

/* a download's progress: the ring alone redrawn, nothing laid out again */
static void
on_episode_progress (PodEpisode *e, PodEpisodeRow *self)
{
  ring_update (self);
}

static void
on_player_changed (PodPlayer *player, PodEpisodeRow *self)
{
  update_row (self);
}

static void
on_action_clicked (GtkWidget *button, PodEpisodeRow *self)
{
  if (self->episode)
    pod_action_primary (GTK_WIDGET (self), self->episode);
}

static void
on_pressed (GtkWidget *press, PodEpisodeRow *self)
{
  if (self->selecting)
    g_signal_emit (self, row_signals[ROW_TOGGLED], 0);
  else
    g_signal_emit (self, row_signals[ROW_ACTIVATE], 0);
}

static void
on_long_pressed (GtkWidget *press, PodEpisodeRow *self)
{
  g_signal_emit (self, row_signals[ROW_MENU], 0);
}

static void
on_right_click (GtkGestureClick *gesture, int n, double x, double y, PodEpisodeRow *self)
{
  g_signal_emit (self, row_signals[ROW_MENU], 0);
}

static void
on_check_toggled (GtkCheckButton *check, PodEpisodeRow *self)
{
  if (self->selecting)
    g_signal_emit (self, row_signals[ROW_TOGGLED], 0);
}

static void
pod_episode_row_dispose (GObject *object)
{
  PodEpisodeRow *self = POD_EPISODE_ROW (object);

  pod_episode_row_set_episode (self, NULL);
  g_signal_handlers_disconnect_by_data (pod_player_get_default (), self);
  g_clear_pointer (&self->press, gtk_widget_unparent);
  G_OBJECT_CLASS (pod_episode_row_parent_class)->dispose (object);
}

static void
pod_episode_row_class_init (PodEpisodeRowClass *klass)
{
  GtkWidgetClass *widget_class = GTK_WIDGET_CLASS (klass);

  G_OBJECT_CLASS (klass)->dispose = pod_episode_row_dispose;
  gtk_widget_class_set_layout_manager_type (widget_class, GTK_TYPE_BIN_LAYOUT);
  gtk_widget_class_set_css_name (widget_class, "podepisoderow");
  gtk_widget_class_set_accessible_role (widget_class, GTK_ACCESSIBLE_ROLE_GROUP);
  row_signals[ROW_ACTIVATE] = g_signal_new ("activate", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL,
                                            NULL, G_TYPE_NONE, 0);
  row_signals[ROW_MENU] = g_signal_new ("menu", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                                        G_TYPE_NONE, 0);
  row_signals[ROW_TOGGLED] = g_signal_new ("toggled", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL,
                                           NULL, G_TYPE_NONE, 0);
}

static void
pod_episode_row_init (PodEpisodeRow *self)
{
  GtkWidget *text = gtk_box_new (GTK_ORIENTATION_VERTICAL, 2), *title_row;
  GtkGesture *right = gtk_gesture_click_new ();
  GtkWidget *action_box;

  gtk_widget_add_css_class (GTK_WIDGET (self), "pod-episode-row");
  self->box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 12);
  self->handle = gtk_image_new_from_icon_name ("pod-drag-symbolic");
  gtk_widget_add_css_class (self->handle, "pod-drag-handle");
  gtk_accessible_update_property (GTK_ACCESSIBLE (self->handle), GTK_ACCESSIBLE_PROPERTY_LABEL, _("Move"), -1);
  gtk_box_append (GTK_BOX (self->box), self->handle);
  self->cover = pod_cover_new (56);
  gtk_widget_set_valign (self->cover, GTK_ALIGN_CENTER);
  gtk_box_append (GTK_BOX (self->box), self->cover);

  self->podcast = gtk_label_new (NULL);
  gtk_widget_add_css_class (self->podcast, "pod-episode-podcast");
  gtk_label_set_xalign (GTK_LABEL (self->podcast), 0);
  gtk_label_set_ellipsize (GTK_LABEL (self->podcast), PANGO_ELLIPSIZE_END);
  gtk_box_append (GTK_BOX (text), self->podcast);
  title_row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
  self->dot = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_add_css_class (self->dot, "pod-new-dot");
  gtk_widget_set_valign (self->dot, GTK_ALIGN_CENTER);
  gtk_accessible_update_property (GTK_ACCESSIBLE (self->dot), GTK_ACCESSIBLE_PROPERTY_LABEL, _("New"), -1);
  gtk_box_append (GTK_BOX (title_row), self->dot);
  self->title = gtk_label_new (NULL);
  gtk_widget_add_css_class (self->title, "pod-episode-title");
  gtk_label_set_xalign (GTK_LABEL (self->title), 0);
  gtk_label_set_wrap (GTK_LABEL (self->title), TRUE);
  gtk_label_set_wrap_mode (GTK_LABEL (self->title), PANGO_WRAP_WORD_CHAR);
  gtk_label_set_lines (GTK_LABEL (self->title), 2);
  gtk_label_set_ellipsize (GTK_LABEL (self->title), PANGO_ELLIPSIZE_END);
  gtk_widget_set_hexpand (self->title, TRUE);
  gtk_box_append (GTK_BOX (title_row), self->title);
  gtk_box_append (GTK_BOX (text), title_row);
  self->meta_box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 2);
  self->icon_video = meta_icon ("pod-video-symbolic");
  self->icon_queue = meta_icon ("pod-queue-symbolic");
  self->icon_download = meta_icon ("pod-download-symbolic");
  self->icon_star = meta_icon ("pod-star-symbolic");
  gtk_widget_add_css_class (self->icon_star, "pod-accent");
  gtk_box_append (GTK_BOX (self->meta_box), self->icon_video);
  gtk_box_append (GTK_BOX (self->meta_box), self->icon_queue);
  gtk_box_append (GTK_BOX (self->meta_box), self->icon_download);
  gtk_box_append (GTK_BOX (self->meta_box), self->icon_star);
  self->meta = gtk_label_new (NULL);
  gtk_widget_add_css_class (self->meta, "pod-episode-meta");
  gtk_label_set_xalign (GTK_LABEL (self->meta), 0);
  gtk_label_set_ellipsize (GTK_LABEL (self->meta), PANGO_ELLIPSIZE_END);
  gtk_widget_set_margin_start (self->meta, 2);
  gtk_box_append (GTK_BOX (self->meta_box), self->meta);
  gtk_box_append (GTK_BOX (text), self->meta_box);
  self->progress = gtk_progress_bar_new ();
  gtk_widget_add_css_class (self->progress, "pod-progress");
  gtk_widget_set_margin_top (self->progress, 4);
  gtk_box_append (GTK_BOX (text), self->progress);
  gtk_widget_set_valign (text, GTK_ALIGN_CENTER);
  gtk_widget_set_hexpand (text, TRUE);
  gtk_box_append (GTK_BOX (self->box), text);

  /* the end button with the download's ring round it: an icon button's size, 48 dp round a 24 dp glyph */
  action_box = gtk_overlay_new ();
  self->action_icon = gtk_image_new_from_icon_name ("pod-download-symbolic");
  gtk_image_set_pixel_size (GTK_IMAGE (self->action_icon), 24);
  gtk_overlay_set_child (GTK_OVERLAY (action_box), self->action_icon);
  self->ring = g_object_new (POD_TYPE_RING, NULL);
  gtk_overlay_add_overlay (GTK_OVERLAY (action_box), self->ring);
  gtk_widget_set_size_request (action_box, 48, 48);
  self->action = vibeos_pressable_new (action_box);
  vibeos_pressable_set_ripple (VIBEOS_PRESSABLE (self->action), VIBEOS_RIPPLE_CIRCLE, 24);
  gtk_widget_add_css_class (self->action, "pod-row-action");
  gtk_widget_set_valign (self->action, GTK_ALIGN_CENTER);
  g_signal_connect (self->action, "clicked", G_CALLBACK (on_action_clicked), self);
  gtk_box_append (GTK_BOX (self->box), self->action);
  self->check = gtk_check_button_new ();
  gtk_widget_set_valign (self->check, GTK_ALIGN_CENTER);
  gtk_widget_set_visible (self->check, FALSE);
  gtk_widget_set_margin_end (self->check, 12);
  /* its own taps, not the row's */
  g_object_set_data (G_OBJECT (self->check), "vibeos-tappable", GINT_TO_POINTER (1));
  g_signal_connect (self->check, "toggled", G_CALLBACK (on_check_toggled), self);
  gtk_box_append (GTK_BOX (self->box), self->check);

  /* the whole row presses, with its ripple; the end button and the check box take their own taps */
  self->press = vibeos_pressable_new (self->box);
  vibeos_pressable_set_ripple (VIBEOS_PRESSABLE (self->press), VIBEOS_RIPPLE_BOUNDED, 0);
  g_signal_connect (self->press, "clicked", G_CALLBACK (on_pressed), self);
  g_signal_connect (self->press, "long-pressed", G_CALLBACK (on_long_pressed), self);
  gtk_widget_set_parent (self->press, GTK_WIDGET (self));
  gtk_gesture_single_set_button (GTK_GESTURE_SINGLE (right), GDK_BUTTON_SECONDARY);
  g_signal_connect (right, "pressed", G_CALLBACK (on_right_click), self);
  gtk_widget_add_controller (GTK_WIDGET (self), GTK_EVENT_CONTROLLER (right));
  g_signal_connect (pod_player_get_default (), "state-changed", G_CALLBACK (on_player_changed), self);
  g_signal_connect (pod_player_get_default (), "episode-changed", G_CALLBACK (on_player_changed), self);
}

GtkWidget *
pod_episode_row_new (PodRowFlags flags)
{
  PodEpisodeRow *self = g_object_new (POD_TYPE_EPISODE_ROW, NULL);

  self->flags = flags;
  return GTK_WIDGET (self);
}

void
pod_episode_row_set_flags (PodEpisodeRow *self, PodRowFlags flags)
{
  self->flags = flags;
  update_row (self);
}

void
pod_episode_row_set_episode (PodEpisodeRow *self, PodEpisode *episode)
{
  if (self->episode == episode)
    {
      update_row (self);
      return;
    }
  if (self->episode)
    {
      g_signal_handler_disconnect (self->episode, self->changed_id);
      g_signal_handler_disconnect (self->episode, self->progress_id);
      self->changed_id = self->progress_id = 0;
    }
  g_set_object (&self->episode, episode);
  if (episode)
    {
      self->changed_id = g_signal_connect (episode, "changed", G_CALLBACK (on_episode_changed), self);
      self->progress_id = g_signal_connect (episode, "progress-changed", G_CALLBACK (on_episode_progress), self);
      update_row (self);
    }
}

PodEpisode *
pod_episode_row_get_episode (PodEpisodeRow *self)
{
  return self->episode;
}

double
pod_episode_row_get_ring (PodEpisodeRow *self)
{
  return POD_RING (self->ring)->fraction;
}

void
pod_episode_row_set_selecting (PodEpisodeRow *self, gboolean selecting, gboolean selected)
{
  self->selecting = selecting;
  g_signal_handlers_block_by_func (self->check, on_check_toggled, self);
  gtk_check_button_set_active (GTK_CHECK_BUTTON (self->check), selected);
  g_signal_handlers_unblock_by_func (self->check, on_check_toggled, self);
  update_row (self);
}

GtkWidget *
pod_episode_row_get_handle (PodEpisodeRow *self)
{
  return self->handle;
}

/* ---- PodTile ------------------------------------------------------------------------------------------------- */

struct _PodTile {
  GtkWidget  parent_instance;
  PodFeed   *feed;
  GtkWidget *press, *box, *cover, *badge, *title;
};

enum { TILE_ACTIVATE, TILE_MENU, N_TILE_SIGNALS };
static guint tile_signals[N_TILE_SIGNALS];

G_DEFINE_FINAL_TYPE (PodTile, pod_tile, GTK_TYPE_WIDGET)

static void
on_tile_clicked (GtkWidget *press, PodTile *self)
{
  g_signal_emit (self, tile_signals[TILE_ACTIVATE], 0);
}

static void
on_tile_hold (GtkWidget *press, PodTile *self)
{
  g_signal_emit (self, tile_signals[TILE_MENU], 0);
}

static void
pod_tile_dispose (GObject *object)
{
  PodTile *self = POD_TILE (object);

  g_clear_object (&self->feed);
  g_clear_pointer (&self->press, gtk_widget_unparent);
  G_OBJECT_CLASS (pod_tile_parent_class)->dispose (object);
}

static void
pod_tile_class_init (PodTileClass *klass)
{
  GtkWidgetClass *widget_class = GTK_WIDGET_CLASS (klass);

  G_OBJECT_CLASS (klass)->dispose = pod_tile_dispose;
  gtk_widget_class_set_layout_manager_type (widget_class, GTK_TYPE_BIN_LAYOUT);
  gtk_widget_class_set_css_name (widget_class, "podtile");
  gtk_widget_class_set_accessible_role (widget_class, GTK_ACCESSIBLE_ROLE_GROUP);
  tile_signals[TILE_ACTIVATE] = g_signal_new ("activate", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST, 0, NULL,
                                              NULL, NULL, G_TYPE_NONE, 0);
  tile_signals[TILE_MENU] = g_signal_new ("menu", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                                          G_TYPE_NONE, 0);
}

static void
pod_tile_init (PodTile *self)
{
  GtkWidget *overlay = gtk_overlay_new ();

  self->box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 6);
  self->cover = pod_cover_new (0);
  gtk_overlay_set_child (GTK_OVERLAY (overlay), self->cover);
  self->badge = gtk_label_new (NULL);
  gtk_widget_add_css_class (self->badge, "pod-badge");
  gtk_widget_set_halign (self->badge, GTK_ALIGN_END);
  gtk_widget_set_valign (self->badge, GTK_ALIGN_START);
  gtk_widget_set_margin_top (self->badge, 6);
  gtk_widget_set_margin_end (self->badge, 6);
  gtk_overlay_add_overlay (GTK_OVERLAY (overlay), self->badge);
  gtk_box_append (GTK_BOX (self->box), overlay);
  self->title = gtk_label_new (NULL);
  gtk_widget_add_css_class (self->title, "pod-tile-title");
  gtk_label_set_xalign (GTK_LABEL (self->title), 0);
  gtk_label_set_lines (GTK_LABEL (self->title), 2);
  gtk_label_set_wrap (GTK_LABEL (self->title), TRUE);
  gtk_label_set_ellipsize (GTK_LABEL (self->title), PANGO_ELLIPSIZE_END);
  gtk_box_append (GTK_BOX (self->box), self->title);
  self->press = vibeos_pressable_new (self->box);
  vibeos_pressable_set_ripple (VIBEOS_PRESSABLE (self->press), VIBEOS_RIPPLE_BOUNDED, 12);
  g_signal_connect (self->press, "clicked", G_CALLBACK (on_tile_clicked), self);
  g_signal_connect (self->press, "long-pressed", G_CALLBACK (on_tile_hold), self);
  gtk_widget_set_parent (self->press, GTK_WIDGET (self));
}

GtkWidget *
pod_tile_new (void)
{
  return g_object_new (POD_TYPE_TILE, NULL);
}

void
pod_tile_set_feed (PodTile *self, PodFeed *feed, guint count, gboolean show_title)
{
  const char *title = feed ? pod_feed_get_title (feed) : "";

  g_set_object (&self->feed, feed);
  pod_cover_set_feed (POD_COVER (self->cover), feed);
  if (count)
    {
      g_autofree char *text = g_strdup_printf ("%u", count);

      gtk_label_set_text (GTK_LABEL (self->badge), text);
    }
  gtk_widget_set_visible (self->badge, count > 0);
  gtk_label_set_text (GTK_LABEL (self->title), title);
  gtk_widget_set_visible (self->title, show_title);
  gtk_accessible_update_property (GTK_ACCESSIBLE (self->press), GTK_ACCESSIBLE_PROPERTY_LABEL, title, -1);
}

PodFeed *
pod_tile_get_feed (PodTile *self)
{
  return self->feed;
}

/* ---- the rest ------------------------------------------------------------------------------------------------- */

GtkWidget *
pod_empty_new (const char *icon_name, const char *title, const char *text)
{
  GtkWidget *box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
  GtkWidget *icon = gtk_image_new_from_icon_name (icon_name);
  GtkWidget *t = gtk_label_new (title), *l = gtk_label_new (text);

  gtk_widget_add_css_class (box, "pod-empty");
  gtk_widget_set_valign (box, GTK_ALIGN_CENTER);
  gtk_widget_set_vexpand (box, TRUE);
  gtk_box_append (GTK_BOX (box), icon);
  gtk_widget_add_css_class (t, "pod-empty-title");
  gtk_label_set_wrap (GTK_LABEL (t), TRUE);
  gtk_label_set_justify (GTK_LABEL (t), GTK_JUSTIFY_CENTER);
  gtk_box_append (GTK_BOX (box), t);
  gtk_widget_add_css_class (l, "pod-empty-text");
  gtk_label_set_wrap (GTK_LABEL (l), TRUE);
  gtk_label_set_justify (GTK_LABEL (l), GTK_JUSTIFY_CENTER);
  gtk_widget_set_visible (l, text && *text);
  gtk_box_append (GTK_BOX (box), l);
  return box;
}

GtkWidget *
pod_chip_new (const char *label)
{
  GtkWidget *chip = gtk_toggle_button_new_with_label (label);

  gtk_widget_add_css_class (chip, "vibeos-chip");
  gtk_widget_add_css_class (chip, "flat");
  return chip;
}

GtkWidget *
pod_clamp (GtkWidget *child)
{
  return vibeos_clamp_new (child, 840);
}

GtkWidget *
pod_scroll_new (GtkWidget *child)
{
  GtkWidget *scroll = spongy_scroll_view_new ();

  spongy_scroll_view_set_child (SPONGY_SCROLL_VIEW (scroll), child);
  gtk_widget_set_vexpand (scroll, TRUE);
  gtk_widget_set_hexpand (scroll, TRUE);
  return scroll;
}

/* ---- text with links ---------------------------------------------------------------------------------------------- *
 *
 * GtkLabel claims every touch that starts on a selectable label or on one with links, at the press, before it can be
 * a drag: the page's scroll view under it is then refused the touch, and a drag selects text (or does nothing)
 * instead of scrolling. So these labels are not selectable and their links are not GtkLabel's: the markup's <a>
 * become underlined text in the theme's primary colour, their places in the text kept, and a tap (a press and release
 * that did not become the page's drag) on one emits "activate-link" with its address, as GtkLabel's own would. */

typedef struct {
  int   start, end;             /* bytes of the label's text */
  char *uri;
} TextLink;

typedef struct {
  GString *out;
  GArray  *links;
  gsize    offset;              /* bytes of text so far */
  char    *color;
  int      in_link;             /* the open <a>'s index in `links`, -1 */
} TextParse;

static void
text_link_clear (gpointer data)
{
  g_free (((TextLink *) data)->uri);
}

static void
text_start (GMarkupParseContext *context, const char *name, const char **names, const char **values, gpointer data,
            GError **error)
{
  TextParse *t = data;

  if (!strcmp (name, "markup"))
    return;
  if (!strcmp (name, "a"))
    {
      TextLink link = { (int) t->offset, (int) t->offset, NULL };

      for (guint i = 0; names[i]; i++)
        if (!strcmp (names[i], "href"))
          link.uri = g_strdup (values[i]);
      g_array_append_val (t->links, link);
      t->in_link = t->links->len - 1;
      g_string_append_printf (t->out, "<span underline=\"single\" foreground=\"%s\">", t->color);
      return;
    }
  g_string_append_printf (t->out, "<%s", name);
  for (guint i = 0; names[i]; i++)
    {
      g_autofree char *value = g_markup_escape_text (values[i], -1);

      g_string_append_printf (t->out, " %s=\"%s\"", names[i], value);
    }
  g_string_append_c (t->out, '>');
}

static void
text_end (GMarkupParseContext *context, const char *name, gpointer data, GError **error)
{
  TextParse *t = data;

  if (!strcmp (name, "markup"))
    return;
  if (!strcmp (name, "a"))
    {
      if (t->in_link >= 0)
        g_array_index (t->links, TextLink, t->in_link).end = (int) t->offset;
      t->in_link = -1;
      g_string_append (t->out, "</span>");
      return;
    }
  g_string_append_printf (t->out, "</%s>", name);
}

static void
text_text (GMarkupParseContext *context, const char *text, gsize len, gpointer data, GError **error)
{
  TextParse *t = data;
  g_autofree char *escaped = g_markup_escape_text (text, (gssize) len);

  g_string_append (t->out, escaped);
  t->offset += len;
}

static void
text_apply (GtkLabel *label)
{
  const char *markup = g_object_get_data (G_OBJECT (label), "pod-text-markup");
  static const GMarkupParser parser = { text_start, text_end, text_text, NULL, NULL };
  GdkRGBA primary = vibeos_color (VIBEOS_PRIMARY);
  g_autofree char *wrapped = g_strconcat ("<markup>", markup ? markup : "", "</markup>", NULL);
  TextParse t = { g_string_new (NULL), g_array_new (FALSE, TRUE, sizeof (TextLink)), 0, NULL, -1 };
  g_autoptr (GMarkupParseContext) context = g_markup_parse_context_new (&parser, 0, &t, NULL);
  g_autoptr (GError) error = NULL;

  g_array_set_clear_func (t.links, text_link_clear);
  t.color = g_strdup_printf ("#%02x%02x%02x", (int) round (primary.red * 255), (int) round (primary.green * 255),
                             (int) round (primary.blue * 255));
  if (g_markup_parse_context_parse (context, wrapped, -1, &error) && g_markup_parse_context_end_parse (context, &error))
    gtk_label_set_markup (label, t.out->str);
  else
    {
      /* not markup after all: its text as it is, with no links */
      g_debug ("text with links: %s", error->message);
      g_array_set_size (t.links, 0);
      gtk_label_set_text (label, markup ? markup : "");
    }
  g_object_set_data_full (G_OBJECT (label), "pod-text-links", t.links, (GDestroyNotify) g_array_unref);
  g_string_free (t.out, TRUE);
  g_free (t.color);
}

const char *
pod_text_link_at (GtkLabel *label, double x, double y)
{
  GArray *links = g_object_get_data (G_OBJECT (label), "pod-text-links");
  PangoLayout *layout;
  int lx, ly, index, trailing;

  if (!links || !links->len)
    return NULL;
  layout = gtk_label_get_layout (label);
  gtk_label_get_layout_offsets (label, &lx, &ly);
  if (!pango_layout_xy_to_index (layout, (int) ((x - lx) * PANGO_SCALE), (int) ((y - ly) * PANGO_SCALE), &index,
                                 &trailing))
    return NULL;
  for (guint i = 0; i < links->len; i++)
    {
      TextLink *link = &g_array_index (links, TextLink, i);

      if (link->uri && index >= link->start && index < link->end)
        return link->uri;
    }
  return NULL;
}

static void
on_text_released (GtkGestureClick *click, int n_press, double x, double y, GtkLabel *label)
{
  const char *uri = n_press == 1 ? pod_text_link_at (label, x, y) : NULL;
  g_autofree char *copy = g_strdup (uri);
  gboolean handled = FALSE;

  if (!copy)
    return;
  gtk_gesture_set_state (GTK_GESTURE (click), GTK_EVENT_SEQUENCE_CLAIMED);
  g_signal_emit_by_name (label, "activate-link", copy, &handled);
}

/* a mouse over a link: the pointing hand */
static void
on_text_motion (GtkEventControllerMotion *motion, double x, double y, GtkLabel *label)
{
  gtk_widget_set_cursor_from_name (GTK_WIDGET (label), pod_text_link_at (label, x, y) ? "pointer" : NULL);
}

void
pod_text_set_markup (GtkLabel *label, const char *markup)
{
  g_return_if_fail (GTK_IS_LABEL (label));
  gtk_label_set_selectable (label, FALSE);
  g_object_set_data_full (G_OBJECT (label), "pod-text-markup", g_strdup (markup), g_free);
  if (!g_object_get_data (G_OBJECT (label), "pod-text"))
    {
      GtkGesture *click = gtk_gesture_click_new ();
      GtkEventController *motion = gtk_event_controller_motion_new ();

      g_object_set_data (G_OBJECT (label), "pod-text", GINT_TO_POINTER (TRUE));
      gtk_gesture_single_set_button (GTK_GESTURE_SINGLE (click), GDK_BUTTON_PRIMARY);
      g_signal_connect (click, "released", G_CALLBACK (on_text_released), label);
      gtk_widget_add_controller (GTK_WIDGET (label), GTK_EVENT_CONTROLLER (click));
      g_signal_connect (motion, "motion", G_CALLBACK (on_text_motion), label);
      gtk_widget_add_controller (GTK_WIDGET (label), motion);
      /* the links' colour follows the theme's */
      g_signal_connect_object (vibeos_theme_get_default (), "changed", G_CALLBACK (text_apply), label,
                               G_CONNECT_SWAPPED);
    }
  text_apply (label);
}
