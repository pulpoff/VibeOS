/* pod-covers: see pod-covers.h */
#define _GNU_SOURCE             /* O_NOATIME */
#include "pod-covers.h"
#include "pod-net.h"
#include "pod-settings.h"

#include <fcntl.h>
#include <glib/gstdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define IMAGE_MAX         (16 * 1024 * 1024)
#define FEED_PREFIX       "feed "
#define RETRY             3600              /* a check made: not again this hour, unless for another picture */
#define TOUCH_EVERY       3600              /* a use noted at most once an hour */
#define UNSUBSCRIBED_KEEP (7 * 24 * 3600)   /* an unsubscribed podcast's cover, after its last use */
#define STRAY_AGE         3600              /* a temporary file this old is a write that was killed */
#define ORPHAN_AGE        600               /* a small copy of no picture kept, this old */

/* the sizes pod-widgets keeps small copies at (its THUMB_MAX and below): 0.3.1's are renamed to their new names */
static const int thumb_sizes[] = { 96, 192, 400 };

struct _PodCovers {
  GObject     parent_instance;
  GHashTable *jobs;             /* "slot\nurl" -> Job */
  GHashTable *checked;          /* slot -> Attempt: checks made this run */
  guint       trims;
  guint       retry_id;
  gboolean    network_up;
};

enum { CHANGED, RETRY_SIGNAL, IDLE, N_SIGNALS };
static guint signals[N_SIGNALS];

G_DEFINE_FINAL_TYPE (PodCovers, pod_covers, G_TYPE_OBJECT)

/* the info files' reads and writes, and a 0.3.1 file taken in: one at a time, the decoders' threads included */
static GMutex lock;
static char *covers_dir, *thumbs_dir;

/* the folders, named once (whichever thread asks first; the main thread does, at pod_covers_get_default) */
static void
init_dirs (void)
{
  static gsize done;

  if (g_once_init_enter (&done))
    {
      covers_dir = g_build_filename (pod_cache_dir (), "covers", NULL);
      thumbs_dir = g_build_filename (pod_cache_dir (), "thumbs", NULL);
      g_mkdir_with_parents (covers_dir, 0700);
      g_mkdir_with_parents (thumbs_dir, 0700);
      g_once_init_leave (&done, 1);
    }
}

/* ---- names ------------------------------------------------------------------------------------------------------ */

static gboolean
is_feed_slot (const char *slot)
{
  return slot && g_str_has_prefix (slot, FEED_PREFIX);
}

static char *
hash_of (const char *text)
{
  return g_compute_checksum_for_string (G_CHECKSUM_SHA1, text, -1);
}

static char *
in_covers (const char *hash, const char *suffix)
{
  g_autofree char *name = g_strconcat (hash, suffix, NULL);

  init_dirs ();
  return g_build_filename (covers_dir, name, NULL);
}

static char *
legacy_thumb (const char *hash, int px)
{
  g_autofree char *name = g_strdup_printf ("%s-%d.png", hash, px);

  init_dirs ();
  return g_build_filename (thumbs_dir, name, NULL);
}

char *
pod_covers_feed_slot (const char *feed_url)
{
  return feed_url && *feed_url ? g_strconcat (FEED_PREFIX, feed_url, NULL) : NULL;
}

char *
pod_covers_file (const char *slot)
{
  g_autofree char *hash = hash_of (slot);

  return in_covers (hash, "");
}

char *
pod_covers_thumb (const char *sha1, int px)
{
  return legacy_thumb (sha1, px);
}

void
pod_covers_episode (PodEpisode *episode, char **slot, const char **url, char **fallback_slot,
                    const char **fallback_url)
{
  const char *own = episode->image && *episode->image ? episode->image : NULL;
  const char *podcast = episode->feed_image && *episode->feed_image ? episode->feed_image : NULL;
  char *feed_slot = pod_covers_feed_slot (episode->feed_url);

  *fallback_slot = NULL;
  *fallback_url = NULL;
  /* its podcast's picture: shown from the podcast's slot, kept whatever the feed names */
  if (!own || !g_strcmp0 (own, podcast))
    {
      *url = podcast;
      *slot = feed_slot ? feed_slot : g_strdup (podcast);
      if (!podcast)
        g_clear_pointer (slot, g_free);
      return;
    }
  *url = own;
  *slot = g_strdup (own);
  if (feed_slot && podcast)
    {
      *fallback_slot = feed_slot;
      *fallback_url = podcast;
    }
  else
    g_free (feed_slot);
}

/* ---- what is known of a slot's file ----------------------------------------------------------------------------- */

void
pod_cover_info_free (PodCoverInfo *info)
{
  if (!info)
    return;
  g_free (info->url);
  g_free (info->etag);
  g_free (info->last_modified);
  g_free (info->sha1);
  g_free (info->feed);
  g_free (info);
}

static char *
key_string (GKeyFile *kf, const char *key)
{
  char *value = g_key_file_get_string (kf, "cover", key, NULL);

  if (value && !*value)
    g_clear_pointer (&value, g_free);
  return value;
}

/* `quiet`: read without its access time set (the trim's reads are no use of it) */
static PodCoverInfo *
info_read_full (const char *path, gboolean quiet)
{
  g_autoptr (GKeyFile) kf = g_key_file_new ();
  PodCoverInfo *info;
  char data[8192];
  ssize_t length;
  int fd = quiet ? open (path, O_RDONLY | O_CLOEXEC | O_NOATIME) : -1;

  if (fd < 0)
    fd = open (path, O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    return NULL;
  length = read (fd, data, sizeof data);
  close (fd);
  if (length <= 0 || !g_key_file_load_from_data (kf, data, (gsize) length, G_KEY_FILE_NONE, NULL))
    return NULL;
  info = g_new0 (PodCoverInfo, 1);
  info->url = key_string (kf, "url");
  info->etag = key_string (kf, "etag");
  info->last_modified = key_string (kf, "last-modified");
  info->sha1 = key_string (kf, "sha1");
  info->feed = key_string (kf, "feed");
  info->size = g_key_file_get_int64 (kf, "cover", "size", NULL);
  info->checked = g_key_file_get_int64 (kf, "cover", "checked", NULL);
  info->bad = g_key_file_get_boolean (kf, "cover", "bad", NULL);
  if (!info->url)
    g_clear_pointer (&info, pod_cover_info_free);
  return info;
}

static PodCoverInfo *
info_read (const char *path)
{
  return info_read_full (path, FALSE);
}

static PodCoverInfo *
info_read_slot (const char *slot)
{
  g_autofree char *hash = hash_of (slot);
  g_autofree char *path = in_covers (hash, ".info");

  return info_read (path);
}

static void
key_set (GKeyFile *kf, const char *key, const char *value)
{
  if (value && *value)
    g_key_file_set_string (kf, "cover", key, value);
}

static gboolean
info_write (const char *slot, const PodCoverInfo *info)
{
  g_autofree char *hash = hash_of (slot);
  g_autofree char *path = in_covers (hash, ".info");
  g_autoptr (GKeyFile) kf = g_key_file_new ();
  g_autofree char *data = NULL;
  gsize length;

  key_set (kf, "slot", slot);
  key_set (kf, "url", info->url);
  key_set (kf, "etag", info->etag);
  key_set (kf, "last-modified", info->last_modified);
  key_set (kf, "sha1", info->sha1);
  key_set (kf, "feed", info->feed);
  g_key_file_set_int64 (kf, "cover", "size", info->size);
  g_key_file_set_int64 (kf, "cover", "checked", info->checked);
  if (info->bad)
    g_key_file_set_boolean (kf, "cover", "bad", TRUE);
  data = g_key_file_to_data (kf, &length, NULL);
  g_mkdir_with_parents (covers_dir, 0700);
  return g_file_set_contents_full (path, data, length, G_FILE_SET_CONTENTS_CONSISTENT, 0600, NULL);
}

static gint64
now_s (void)
{
  return g_get_real_time () / G_USEC_PER_SEC;
}

gboolean
pod_cover_info_due (const PodCoverInfo *info, const char *slot, const char *url)
{
  gint64 now = now_s ();

  if (!info)
    return TRUE;
  if (url && g_str_has_prefix (url, "file://"))
    return FALSE;
  /* the feed names another picture */
  if (url && g_strcmp0 (info->url, url))
    return TRUE;
  /* a clock that was set back counts as due, not as never */
  return now - info->checked >= (is_feed_slot (slot) ? POD_COVERS_RECHECK : POD_COVERS_RECHECK_OTHER)
         || info->checked > now + 3600;
}

static char *
sha1_of_file (const char *path, gint64 *size)
{
  g_autofree char *data = NULL;
  gsize length;

  if (!g_file_get_contents (path, &data, &length, NULL))
    return NULL;
  *size = (gint64) length;
  return g_compute_checksum_for_data (G_CHECKSUM_SHA1, (const guchar *) data, length);
}

/* a file from 0.3.1 and before: its SHA-1 noted, its small copies (named by `legacy`) given their new names */
static PodCoverInfo *
adopt (const char *slot, const char *url, const char *file, const char *legacy, gboolean known)
{
  PodCoverInfo *info = g_new0 (PodCoverInfo, 1);
  GStatBuf st;

  info->sha1 = sha1_of_file (file, &info->size);
  if (!info->sha1)
    {
      pod_cover_info_free (info);
      return NULL;
    }
  info->url = g_strdup (is_feed_slot (slot) ? url : slot);
  info->feed = is_feed_slot (slot) ? g_strdup (slot + strlen (FEED_PREFIX)) : NULL;
  /* the address it came from is known: asked about once it is as old as a checked one would be; a podcast's file
   * that lost its info (a write killed between the two) is asked about soon */
  info->checked = known && g_stat (file, &st) == 0 ? (gint64) st.st_mtime : 0;
  for (guint i = 0; i < G_N_ELEMENTS (thumb_sizes); i++)
    {
      g_autofree char *old = legacy_thumb (legacy, thumb_sizes[i]);
      g_autofree char *now = pod_covers_thumb (info->sha1, thumb_sizes[i]);

      if (!g_file_test (old, G_FILE_TEST_EXISTS))
        continue;
      if (g_file_test (now, G_FILE_TEST_EXISTS) || g_rename (old, now) != 0)
        g_unlink (old);
    }
  info_write (slot, info);
  return info;
}

PodCoverInfo *
pod_covers_open (const char *slot, const char *url)
{
  g_autofree char *hash = hash_of (slot);
  g_autofree char *file = in_covers (hash, ""), *info_path = in_covers (hash, ".info");
  g_autofree char *legacy = NULL;
  PodCoverInfo *info;
  gboolean known = !is_feed_slot (slot);

  g_mutex_lock (&lock);
  info = info_read (info_path);
  if (!info && is_feed_slot (slot) && url && *url && !g_file_test (file, G_FILE_TEST_EXISTS))
    {
      /* a podcast's cover kept under its picture's address (0.3.1, or a preview before Subscribe): the podcast's
       * now, the same file under both names (a directory's or a preview's list may show it by its address) */
      g_autofree char *old_hash = hash_of (url);
      g_autofree char *old_file = in_covers (old_hash, ""), *old_info = in_covers (old_hash, ".info");

      if (g_file_test (old_file, G_FILE_TEST_EXISTS) && (link (old_file, file) == 0 || g_rename (old_file, file) == 0))
        {
          info = info_read (old_info);
          if (info)
            {
              g_free (info->feed);
              info->feed = g_strdup (slot + strlen (FEED_PREFIX));
              info_write (slot, info);
            }
          legacy = g_steal_pointer (&old_hash);
          known = TRUE;
        }
    }
  if (!info && g_file_test (file, G_FILE_TEST_EXISTS))
    info = adopt (slot, url, file, legacy ? legacy : hash, known);
  g_mutex_unlock (&lock);
  return info;
}

void
pod_covers_note (const char *slot, const char *sha1, gint64 size)
{
  PodCoverInfo *info;

  g_mutex_lock (&lock);
  info = info_read_slot (slot);
  if (info && g_strcmp0 (info->sha1, sha1))
    {
      g_free (info->sha1);
      info->sha1 = g_strdup (sha1);
      info->size = size;
      /* the validators were another picture's: asked about whole, and soon */
      g_clear_pointer (&info->etag, g_free);
      g_clear_pointer (&info->last_modified, g_free);
      info->checked = 0;
      info->bad = FALSE;
      info_write (slot, info);
    }
  g_mutex_unlock (&lock);
  pod_cover_info_free (info);
}

void
pod_covers_broken (const char *slot, gboolean fresh)
{
  g_autofree char *file = pod_covers_file (slot);
  PodCoverInfo *info;

  g_mutex_lock (&lock);
  info = info_read_slot (slot);
  if (fresh)
    {
      /* as it came: not asked for again until it is due */
      if (info)
        {
          info->bad = TRUE;
          info->checked = now_s ();
          info_write (slot, info);
        }
    }
  else
    {
      /* spoilt on disk: fetched again whole */
      g_unlink (file);
      if (info)
        {
          g_clear_pointer (&info->etag, g_free);
          g_clear_pointer (&info->last_modified, g_free);
          info_write (slot, info);
        }
    }
  g_mutex_unlock (&lock);
  g_message ("The picture %s could not be read%s", slot, fresh ? ", as it came" : "; it is fetched again");
  pod_cover_info_free (info);
}

void
pod_covers_touch (const char *slot)
{
  g_autofree char *hash = hash_of (slot);
  g_autofree char *path = in_covers (hash, ".info");
  struct stat st;
  gint64 now = now_s ();

  /* the last use is the info's access time, set as such: kept whatever the file system's atime options */
  if (stat (path, &st) == 0 && st.st_atime < now - TOUCH_EVERY)
    {
      struct timespec times[2] = { { .tv_sec = now, .tv_nsec = 0 }, { .tv_sec = 0, .tv_nsec = UTIME_OMIT } };

      utimensat (AT_FDCWD, path, times, 0);
    }
}

char *
pod_covers_episode_file (PodEpisode *episode)
{
  g_autofree char *slot = NULL, *fallback = NULL;
  const char *url, *fallback_url;
  const char *slots[2];

  pod_covers_episode (episode, &slot, &url, &fallback, &fallback_url);
  slots[0] = slot;
  slots[1] = fallback;
  for (guint i = 0; i < G_N_ELEMENTS (slots); i++)
    {
      g_autofree char *path = NULL;

      if (!slots[i])
        continue;
      path = pod_covers_file (slots[i]);
      if (g_file_test (path, G_FILE_TEST_EXISTS))
        return g_steal_pointer (&path);
    }
  return NULL;
}

/* ---- what came: a picture? ------------------------------------------------------------------------------------- */

static gboolean
is_picture (GBytes *bytes)
{
  gsize n;
  const guchar *b = g_bytes_get_data (bytes, &n);

  if (n < 4)
    return FALSE;
  if (!memcmp (b, "\x89PNG", 4) || (b[0] == 0xff && b[1] == 0xd8 && b[2] == 0xff) || !memcmp (b, "GIF8", 4)
      || !memcmp (b, "II*\0", 4) || !memcmp (b, "MM\0*", 4) || !memcmp (b, "\0\0\1\0", 4)
      || (b[0] == 'B' && b[1] == 'M') || (b[0] == 0xff && b[1] == 0x0a))
    return TRUE;
  if (n >= 12 && ((!memcmp (b, "RIFF", 4) && !memcmp (b + 8, "WEBP", 4)) || !memcmp (b + 4, "ftyp", 4)
                  || !memcmp (b, "\0\0\0\x0cJXL ", 8)))
    return TRUE;
  /* SVG: an XML document whose start has an <svg> element, and no web page */
  {
    g_autofree char *head = g_ascii_strdown ((const char *) b, MIN (n, 4096));
    const char *t = head;

    if (n >= 3 && b[0] == 0xef && b[1] == 0xbb && b[2] == 0xbf)
      t += 3;
    while (*t && g_ascii_isspace (*t))
      t++;
    if ((g_str_has_prefix (t, "<svg") || g_str_has_prefix (t, "<?xml")) && strstr (t, "<svg")
        && !strstr (t, "<html"))
      return TRUE;
  }
  return FALSE;
}

/* ---- fetching -------------------------------------------------------------------------------------------------- */

typedef struct {
  gint64 when;                  /* monotonic µs */
  char  *url;
} Attempt;

static void
attempt_free (gpointer data)
{
  Attempt *a = data;

  g_free (a->url);
  g_free (a);
}

typedef struct {
  PodCovers    *owner;
  char         *key, *slot, *url, *file;
  GList        *waiters;          /* Waiter */
  guint         live;             /* waiters not cancelled */
  gboolean      background;       /* a check: goes on whatever the waiters do */
  gboolean      only_if_due;      /* a check not forced: no network when the file is not due */
  GCancellable *cancellable;
  PodCoverInfo *info;             /* what was there, from the thread */
  gboolean      usable;           /* a file there that is a picture */
  gboolean      copies;           /* its file trimmed away, its small copies there: a check is asked conditionally */
  gboolean      again;            /* asked again for the whole picture */
  PodFetch     *fetch;
  gboolean      changed;          /* the file is a picture it did not have */
  GError       *error;
} Job;

typedef struct {
  GTask        *task;           /* NULL once answered */
  GCancellable *cancellable;
  gulong        handler;
  Job          *job;
} Waiter;

static void
job_free (Job *job)
{
  g_free (job->key);
  g_free (job->slot);
  g_free (job->url);
  g_free (job->file);
  g_clear_object (&job->cancellable);
  pod_cover_info_free (job->info);
  g_clear_pointer (&job->fetch, pod_fetch_free);
  g_clear_error (&job->error);
  g_free (job);
}

static void
maybe_idle (PodCovers *self)
{
  if (!pod_covers_busy (self))
    g_signal_emit (self, signals[IDLE], 0);
}

/* done: every waiter answered, "changed" told */
static void
job_finish (Job *job)
{
  PodCovers *self = job->owner;
  GList *waiters = g_steal_pointer (&job->waiters);
  gboolean there = g_file_test (job->file, G_FILE_TEST_EXISTS) && job->usable;

  g_hash_table_steal (self->jobs, job->key);
  for (GList *l = waiters; l; l = l->next)
    {
      Waiter *w = l->data;

      if (w->handler)
        g_cancellable_disconnect (w->cancellable, w->handler);
      if (w->task)
        {
          /* the file there, if what came could not replace it (no network, not over mobile data, the server's
           * trouble) */
          if (there)
            g_task_return_pointer (w->task, g_strdup (job->file), g_free);
          else
            g_task_return_error (w->task, job->error ? g_error_copy (job->error)
                                                     : g_error_new_literal (G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
                                                                            "no picture"));
          g_object_unref (w->task);
        }
      g_clear_object (&w->cancellable);
      g_free (w);
    }
  g_list_free (waiters);
  if (job->changed)
    g_signal_emit (self, signals[CHANGED], 0, job->slot);
  job_free (job);
  maybe_idle (self);
}

static void
job_fail (Job *job, GError *error)
{
  if (!job->error)
    job->error = error;
  else
    g_error_free (error);
  job_finish (job);
}

/* the answer kept, off the main thread: written whole, and only when it is another picture */
static void
store_in_thread (GTask *task, gpointer source, gpointer data, GCancellable *cancellable)
{
  Job *job = data;
  PodFetch *fetch = job->fetch;
  PodCoverInfo *info;
  gint64 now = now_s ();

  if (fetch->status == 304 || !fetch->body)
    {
      g_mutex_lock (&lock);
      info = info_read_slot (job->slot);
      if (info && (g_file_test (job->file, G_FILE_TEST_EXISTS) || job->copies))
        {
          /* not modified: the file (or its small copies) kept, under the address asked for */
          g_free (info->url);
          info->url = g_strdup (job->url);
          if (fetch->etag)
            {
              g_free (info->etag);
              info->etag = g_strdup (fetch->etag);
            }
          if (fetch->last_modified)
            {
              g_free (info->last_modified);
              info->last_modified = g_strdup (fetch->last_modified);
            }
          info->checked = now;
          info_write (job->slot, info);
        }
      g_mutex_unlock (&lock);
      pod_cover_info_free (info);
      g_task_return_boolean (task, TRUE);
      return;
    }
  if (!is_picture (fetch->body))
    {
      /* a web page (a sign-in, an error) where the picture should be: not kept, the file there stays */
      g_mutex_lock (&lock);
      info = info_read_slot (job->slot);
      if (info)
        {
          info->checked = now;
          info_write (job->slot, info);
        }
      g_mutex_unlock (&lock);
      pod_cover_info_free (info);
      g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "%s is not a picture (%s)", job->url,
                               fetch->content_type ? fetch->content_type : "no type");
      return;
    }
  {
    gsize size;
    const guchar *bytes = g_bytes_get_data (fetch->body, &size);
    g_autofree char *sha1 = g_compute_checksum_for_data (G_CHECKSUM_SHA1, bytes, size);
    g_autofree char *before = NULL;
    gboolean same;
    GError *error = NULL;

    g_mutex_lock (&lock);
    info = info_read_slot (job->slot);
    g_mutex_unlock (&lock);
    if (info && info->sha1)
      before = g_strdup (info->sha1);
    else if (g_file_test (job->file, G_FILE_TEST_EXISTS))
      {
        gint64 unused;

        before = sha1_of_file (job->file, &unused);
      }
    same = before && !strcmp (before, sha1);
    /* another picture (or the file had been let go): written whole beside the old one, then put in its place */
    if (!same || !g_file_test (job->file, G_FILE_TEST_EXISTS))
      {
        g_mkdir_with_parents (covers_dir, 0700);
        if (!g_file_set_contents_full (job->file, (const char *) bytes, size, G_FILE_SET_CONTENTS_CONSISTENT, 0600,
                                       &error))
          {
            pod_cover_info_free (info);
            g_task_return_error (task, error);
            return;
          }
      }
    if (!info)
      info = g_new0 (PodCoverInfo, 1);
    g_free (info->url);
    info->url = g_strdup (job->url);
    g_free (info->etag);
    info->etag = g_strdup (fetch->etag);
    g_free (info->last_modified);
    info->last_modified = g_strdup (fetch->last_modified);
    g_free (info->sha1);
    info->sha1 = g_strdup (sha1);
    g_free (info->feed);
    info->feed = is_feed_slot (job->slot) ? g_strdup (job->slot + strlen (FEED_PREFIX)) : NULL;
    info->size = (gint64) size;
    info->checked = now;
    /* another picture than the one that could not be read; the same one stays so */
    info->bad = same && info->bad;
    g_mutex_lock (&lock);
    info_write (job->slot, info);
    g_mutex_unlock (&lock);
    job->changed = !same;
    job->usable = !info->bad;
    pod_cover_info_free (info);
  }
  g_task_return_boolean (task, TRUE);
}

static void
on_stored (GObject *source, GAsyncResult *result, gpointer data)
{
  Job *job = data;
  GError *error = NULL;

  if (!g_task_propagate_boolean (G_TASK (result), &error))
    {
      g_message ("The picture %s was not kept: %s", job->url, error->message);
      job_fail (job, error);
      return;
    }
  /* 304, or a picture written */
  job->usable = job->usable || g_file_test (job->file, G_FILE_TEST_EXISTS);
  job_finish (job);
}

static void
on_fetched (GObject *source, GAsyncResult *result, gpointer data)
{
  Job *job = data;
  GError *error = NULL;
  GTask *store;

  job->fetch = pod_net_fetch_finish (result, &error);
  if (!job->fetch)
    {
      if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
        g_debug ("The picture %s could not be had: %s", job->url, error->message);
      job_fail (job, error);
      return;
    }
  /* asked about for its small copies alone, and meanwhile asked for to be shown at another size: the whole picture */
  if (!job->fetch->body && job->waiters && !job->again && !g_file_test (job->file, G_FILE_TEST_EXISTS))
    {
      job->again = TRUE;
      g_clear_pointer (&job->fetch, pod_fetch_free);
      pod_net_fetch (job->url, NULL, NULL, IMAGE_MAX, job->cancellable, on_fetched, job);
      return;
    }
  /* not cancelled from here on: a picture that came is kept */
  store = g_task_new (NULL, NULL, on_stored, job);
  g_task_set_task_data (store, job, NULL);
  g_task_run_in_thread (store, store_in_thread);
  g_object_unref (store);
}

/* `a` and `b` the same but for their query: the same picture asked for with another token or size */
static gboolean
same_but_query (const char *a, const char *b)
{
  g_autoptr (GUri) x = a ? g_uri_parse (a, G_URI_FLAGS_NONE, NULL) : NULL;
  g_autoptr (GUri) y = b ? g_uri_parse (b, G_URI_FLAGS_NONE, NULL) : NULL;

  return x && y && !g_strcmp0 (g_uri_get_scheme (x), g_uri_get_scheme (y))
         && !g_strcmp0 (g_uri_get_host (x), g_uri_get_host (y)) && g_uri_get_port (x) == g_uri_get_port (y)
         && !g_strcmp0 (g_uri_get_path (x), g_uri_get_path (y));
}

static void
on_prepared (GObject *source, GAsyncResult *result, gpointer data)
{
  Job *job = data;
  PodCoverInfo *info = job->info;
  const char *etag = NULL, *last_modified = NULL;
  g_autofree char *since = NULL;

  g_task_propagate_boolean (G_TASK (result), NULL);
  if (g_cancellable_is_cancelled (job->cancellable))
    {
      job_fail (job, g_error_new_literal (G_IO_ERROR, G_IO_ERROR_CANCELLED, "cancelled"));
      return;
    }
  /* a check, and the file is not due: nothing asked */
  if (job->only_if_due && (job->usable || job->copies) && !pod_cover_info_due (info, job->slot, job->url))
    {
      job_finish (job);
      return;
    }
  if (!pod_settings_net_allowed (POD_NET_IMAGES))
    {
      job_fail (job, g_error_new_literal (G_IO_ERROR, G_IO_ERROR_NETWORK_UNREACHABLE, "not over mobile data"));
      return;
    }
  /* asked conditionally only for a file there to keep, or for a check of the small copies the trim left (the same
   * picture, as their name is its bytes') */
  if ((job->usable || (job->copies && !job->waiters)) && info)
    {
      if (!g_strcmp0 (info->url, job->url))
        {
          etag = info->etag;
          last_modified = info->last_modified;
          /* no validators came with it: the time it came (the server's Last-Modified would be older) */
          if (!etag && !last_modified && info->checked > 0)
            {
              g_autoptr (GDateTime) when = g_date_time_new_from_unix_utc (info->checked);

              since = when ? soup_date_time_to_string (when, SOUP_DATE_HTTP) : NULL;
              last_modified = since;
            }
        }
      /* the same picture with another token or size: its ETag says whether it is the same, a date would not */
      else if (same_but_query (info->url, job->url))
        etag = info->etag;
    }
  pod_net_fetch (job->url, etag, last_modified, IMAGE_MAX, job->cancellable, on_fetched, job);
}

static void
prepare_in_thread (GTask *task, gpointer source, gpointer data, GCancellable *cancellable)
{
  Job *job = data;

  job->info = pod_covers_open (job->slot, job->url);
  job->usable = g_file_test (job->file, G_FILE_TEST_EXISTS) && !(job->info && job->info->bad);
  if (!job->usable && job->info && job->info->sha1 && !job->info->bad)
    for (guint i = 0; i < G_N_ELEMENTS (thumb_sizes) && !job->copies; i++)
      {
        g_autofree char *thumb = pod_covers_thumb (job->info->sha1, thumb_sizes[i]);

        job->copies = g_file_test (thumb, G_FILE_TEST_EXISTS);
      }
  g_task_return_boolean (task, TRUE);
}

static Job *
job_get (PodCovers *self, const char *slot, const char *url)
{
  g_autofree char *key = g_strconcat (slot, "\n", url, NULL);
  Job *job = g_hash_table_lookup (self->jobs, key);
  GTask *prepare;

  if (job)
    return job;
  job = g_new0 (Job, 1);
  job->owner = self;
  job->key = g_steal_pointer (&key);
  job->slot = g_strdup (slot);
  job->url = g_strdup (url);
  job->file = pod_covers_file (slot);
  job->only_if_due = TRUE;
  job->cancellable = g_cancellable_new ();
  g_hash_table_insert (self->jobs, job->key, job);
  prepare = g_task_new (NULL, NULL, on_prepared, job);
  g_task_set_task_data (prepare, job, NULL);
  g_task_run_in_thread (prepare, prepare_in_thread);
  g_object_unref (prepare);
  return job;
}

/* a waiter stopped waiting: answered at once; the fetch cancelled when none waits and no check wants it */
static void
on_waiter_cancelled (GCancellable *cancellable, gpointer data)
{
  Waiter *w = data;
  Job *job = w->job;
  GTask *task = g_steal_pointer (&w->task);

  if (!task)
    return;
  g_task_return_error_if_cancelled (task);
  g_object_unref (task);
  if (--job->live == 0 && !job->background)
    g_cancellable_cancel (job->cancellable);
}

void
pod_covers_fetch (PodCovers *self, const char *slot, const char *url, GCancellable *cancellable,
                  GAsyncReadyCallback callback, gpointer data)
{
  GTask *task = g_task_new (self, cancellable, callback, data);
  Waiter *w;
  Job *job;

  g_task_set_source_tag (task, pod_covers_fetch);
  if (!url || !*url)
    {
      g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "no picture");
      g_object_unref (task);
      return;
    }
  /* a local file (a test's, a folder's cover) is its own */
  if (g_str_has_prefix (url, "file://"))
    {
      char *local = g_filename_from_uri (url, NULL, NULL);

      if (local)
        g_task_return_pointer (task, local, g_free);
      else
        g_task_return_new_error (task, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "%s is no file", url);
      g_object_unref (task);
      return;
    }
  if (g_task_return_error_if_cancelled (task))
    {
      g_object_unref (task);
      return;
    }
  job = job_get (self, slot ? slot : url, url);
  /* asked for to be shown: whether or not it is due */
  job->only_if_due = FALSE;
  w = g_new0 (Waiter, 1);
  w->task = task;
  w->job = job;
  job->waiters = g_list_prepend (job->waiters, w);
  job->live++;
  if (cancellable)
    {
      w->cancellable = g_object_ref (cancellable);
      w->handler = g_cancellable_connect (cancellable, G_CALLBACK (on_waiter_cancelled), w, NULL);
    }
}

char *
pod_covers_fetch_finish (PodCovers *self, GAsyncResult *result, GError **error)
{
  return g_task_propagate_pointer (G_TASK (result), error);
}

void
pod_covers_check (PodCovers *self, const char *slot, const char *url, gboolean force)
{
  Attempt *last;
  Job *job;

  if (!url || !*url || g_str_has_prefix (url, "file://"))
    return;
  if (!slot)
    slot = url;
  last = g_hash_table_lookup (self->checked, slot);
  if (!force && last && !g_strcmp0 (last->url, url)
      && g_get_monotonic_time () - last->when < (gint64) RETRY * G_USEC_PER_SEC)
    return;
  last = g_new0 (Attempt, 1);
  last->when = g_get_monotonic_time ();
  last->url = g_strdup (url);
  g_hash_table_replace (self->checked, g_strdup (slot), last);
  job = job_get (self, slot, url);
  job->background = TRUE;
  if (force)
    job->only_if_due = FALSE;
}

void
pod_covers_feed_refreshed (PodCovers *self, const char *feed_url, const char *image)
{
  g_autofree char *slot = pod_covers_feed_slot (feed_url);

  if (slot && image && *image)
    pod_covers_check (self, slot, image, FALSE);
}

/* ---- the trim ---------------------------------------------------------------------------------------------------- */

typedef struct {
  char    *hash;
  gint64   data_size, info_size;
  gint64   used;                /* the latest access to its files */
  char    *sha1, *feed;
  gboolean has_data, has_info, keep, removed;
} Slot;

typedef struct {
  char   *path;
  gint64  size;
} Thumb;

typedef struct {
  GHashTable *keep;             /* slot hashes never removed */
  guint64     limit;
  guint64     kept;
} Trim;

static void
slot_free (gpointer data)
{
  Slot *s = data;

  g_free (s->hash);
  g_free (s->sha1);
  g_free (s->feed);
  g_free (s);
}

static void
thumb_free (gpointer data)
{
  Thumb *t = data;

  g_free (t->path);
  g_free (t);
}

static void
trim_free (gpointer data)
{
  Trim *t = data;

  g_hash_table_unref (t->keep);
  g_free (t);
}

static gboolean
is_hex40 (const char *name, gsize length)
{
  if (length != 40)
    return FALSE;
  for (gsize i = 0; i < length; i++)
    if (!g_ascii_isxdigit (name[i]))
      return FALSE;
  return TRUE;
}

static Slot *
slot_of (GHashTable *slots, const char *hash)
{
  Slot *s = g_hash_table_lookup (slots, hash);

  if (!s)
    {
      s = g_new0 (Slot, 1);
      s->hash = g_strdup (hash);
      g_hash_table_insert (slots, s->hash, s);
    }
  return s;
}

static gint
least_used_first (gconstpointer a, gconstpointer b)
{
  const Slot *x = *(Slot *const *) a, *y = *(Slot *const *) b;

  return x->used < y->used ? -1 : x->used > y->used ? 1 : 0;
}

/* the small copies of a picture no slot shows any more */
static gint64
remove_thumbs (GHashTable *thumbs, GHashTable *refs, const char *key)
{
  GPtrArray *list;
  gint64 freed = 0;
  guint n;

  if (!key)
    return 0;
  n = GPOINTER_TO_UINT (g_hash_table_lookup (refs, key));
  if (n > 1)
    {
      g_hash_table_insert (refs, g_strdup (key), GUINT_TO_POINTER (n - 1));
      return 0;
    }
  g_hash_table_remove (refs, key);
  list = g_hash_table_lookup (thumbs, key);
  for (guint i = 0; list && i < list->len; i++)
    {
      Thumb *t = list->pdata[i];

      if (g_unlink (t->path) == 0)
        freed += t->size;
    }
  g_hash_table_remove (thumbs, key);
  return freed;
}

static gint64
remove_slot (Slot *s, GHashTable *thumbs, GHashTable *refs)
{
  gint64 freed = 0;

  if (s->removed)
    return 0;
  s->removed = TRUE;
  if (s->has_data)
    {
      g_autofree char *path = in_covers (s->hash, "");

      if (g_unlink (path) == 0)
        freed += s->data_size;
      s->has_data = FALSE;
    }
  if (s->has_info)
    {
      g_autofree char *path = in_covers (s->hash, ".info");

      if (g_unlink (path) == 0)
        freed += s->info_size;
      s->has_info = FALSE;
    }
  freed += remove_thumbs (thumbs, refs, s->sha1);
  /* 0.3.1's small copies, named by the slot */
  freed += remove_thumbs (thumbs, refs, s->hash);
  return freed;
}

static void
trim_in_thread (GTask *task, gpointer source, gpointer data, GCancellable *cancellable)
{
  Trim *trim = data;
  g_autoptr (GHashTable) slots = g_hash_table_new_full (g_str_hash, g_str_equal, NULL, slot_free);
  g_autoptr (GHashTable) thumbs = g_hash_table_new_full (g_str_hash, g_str_equal, g_free,
                                                         (GDestroyNotify) g_ptr_array_unref);
  g_autoptr (GHashTable) refs = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  g_autoptr (GPtrArray) order = g_ptr_array_new ();
  gint64 now = now_s (), total = 0, target;
  const char *dirs[2];
  GHashTableIter iter;
  gpointer value;

  /* not under the lock: every file is written whole, so a write meanwhile is either seen or not, and a decoder that
   * finds a file gone fetches it again */
  init_dirs ();
  dirs[0] = covers_dir;
  dirs[1] = thumbs_dir;
  for (guint d = 0; d < G_N_ELEMENTS (dirs); d++)
    {
      g_autoptr (GDir) dir = g_dir_open (dirs[d], 0, NULL);
      const char *name;

      while (dir && (name = g_dir_read_name (dir)))
        {
          g_autofree char *path = g_build_filename (dirs[d], name, NULL);
          gsize length = strlen (name);
          struct stat st;

          if (lstat (path, &st) != 0 || !S_ISREG (st.st_mode))
            continue;
          total += st.st_size;
          if (d == 0 && is_hex40 (name, length))
            {
              Slot *s = slot_of (slots, name);

              s->has_data = TRUE;
              s->data_size = st.st_size;
              s->used = MAX (s->used, (gint64) st.st_atime);
            }
          else if (d == 0 && length == 45 && g_str_has_suffix (name, ".info") && is_hex40 (name, 40))
            {
              g_autofree char *hash = g_strndup (name, 40);
              Slot *s = slot_of (slots, hash);
              PodCoverInfo *info = info_read_full (path, TRUE);

              s->has_info = TRUE;
              s->info_size = st.st_size;
              s->used = MAX (s->used, (gint64) st.st_atime);
              if (info)
                {
                  s->sha1 = g_strdup (info->sha1);
                  s->feed = g_strdup (info->feed);
                }
              pod_cover_info_free (info);
            }
          else if (d == 1 && length > 45 && is_hex40 (name, 40) && name[40] == '-' && g_str_has_suffix (name, ".png"))
            {
              g_autofree char *key = g_strndup (name, 40);
              GPtrArray *list = g_hash_table_lookup (thumbs, key);
              Thumb *t = g_new0 (Thumb, 1);

              if (!list)
                {
                  list = g_ptr_array_new_with_free_func (thumb_free);
                  g_hash_table_insert (thumbs, g_strdup (key), list);
                }
              t->path = g_steal_pointer (&path);
              t->size = st.st_size;
              g_ptr_array_add (list, t);
            }
          else if (st.st_mtime < now - STRAY_AGE && g_unlink (path) == 0)
            /* a temporary file of a write that was killed */
            total -= st.st_size;
        }
    }
  /* which slots show each picture's small copies */
  g_hash_table_iter_init (&iter, slots);
  while (g_hash_table_iter_next (&iter, NULL, &value))
    {
      Slot *s = value;
      const char *keys[] = { s->sha1, s->hash };

      s->keep = g_hash_table_contains (trim->keep, s->hash);
      for (guint i = 0; i < G_N_ELEMENTS (keys); i++)
        if (keys[i] && g_hash_table_contains (thumbs, keys[i]))
          g_hash_table_insert (refs, g_strdup (keys[i]),
                               GUINT_TO_POINTER (GPOINTER_TO_UINT (g_hash_table_lookup (refs, keys[i])) + 1));
      g_ptr_array_add (order, s);
    }
  /* small copies of no picture kept (replaced, or a slot gone), unless just made */
  {
    g_autoptr (GPtrArray) orphans = g_ptr_array_new_with_free_func (g_free);

    g_hash_table_iter_init (&iter, thumbs);
    while (g_hash_table_iter_next (&iter, &value, NULL))
      if (!g_hash_table_contains (refs, value))
        g_ptr_array_add (orphans, g_strdup (value));
    for (guint i = 0; i < orphans->len; i++)
      {
        GPtrArray *list = g_hash_table_lookup (thumbs, orphans->pdata[i]);
        gboolean old = TRUE;

        for (guint j = 0; j < list->len; j++)
          {
            GStatBuf st;

            if (g_stat (((Thumb *) list->pdata[j])->path, &st) == 0 && st.st_mtime >= now - ORPHAN_AGE)
              old = FALSE;
          }
        if (old)
          total -= remove_thumbs (thumbs, refs, orphans->pdata[i]);
      }
  }
  /* an unsubscribed podcast's cover, a week after it was last shown */
  for (guint i = 0; i < order->len; i++)
    {
      Slot *s = order->pdata[i];

      if (s->feed && !s->keep && s->used < now - UNSUBSCRIBED_KEEP)
        total -= remove_slot (s, thumbs, refs);
    }
  /* over the limit: down to 90 % of it, the least lately used first: their files, which the lists' small copies
   * stand in for, then the rest of them */
  target = (gint64) (trim->limit / 10 * 9);
  if (total > (gint64) trim->limit)
    {
      g_ptr_array_sort (order, least_used_first);
      for (guint i = 0; i < order->len && total > target; i++)
        {
          Slot *s = order->pdata[i];
          g_autofree char *path = in_covers (s->hash, "");

          if (s->keep || !s->has_data || !s->has_info || !s->sha1)
            continue;
          if (g_unlink (path) == 0)
            total -= s->data_size;
          s->has_data = FALSE;
        }
      for (guint i = 0; i < order->len && total > target; i++)
        {
          Slot *s = order->pdata[i];

          if (!s->keep)
            total -= remove_slot (s, thumbs, refs);
        }
    }
  trim->kept = (guint64) MAX (total, 0);
  g_task_return_boolean (task, TRUE);
}

static void
trim_done (GObject *source, GAsyncResult *result, gpointer data)
{
  PodCovers *self = POD_COVERS (source);
  GTask *task = data;
  GError *error = NULL;
  Trim *trim = g_task_get_task_data (G_TASK (result));

  self->trims--;
  if (g_task_propagate_boolean (G_TASK (result), &error))
    {
      guint64 *kept = g_new (guint64, 1);

      *kept = trim->kept;
      g_task_return_pointer (task, kept, g_free);
    }
  else
    g_task_return_error (task, error);
  g_object_unref (task);
  maybe_idle (self);
}

void
pod_covers_trim_async (PodCovers *self, const char *const *keep, GCancellable *cancellable,
                       GAsyncReadyCallback callback, gpointer data)
{
  GTask *outer = g_task_new (self, cancellable, callback, data);
  GTask *task = g_task_new (self, cancellable, trim_done, outer);
  Trim *trim = g_new0 (Trim, 1);
  const char *limit = g_getenv ("POD_COVERS_LIMIT");

  trim->keep = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
  for (guint i = 0; keep && keep[i]; i++)
    g_hash_table_add (trim->keep, hash_of (keep[i]));
  trim->limit = limit && *limit ? g_ascii_strtoull (limit, NULL, 10) : POD_COVERS_LIMIT;
  g_task_set_task_data (task, trim, trim_free);
  self->trims++;
  g_task_run_in_thread (task, trim_in_thread);
  g_object_unref (task);
}

gboolean
pod_covers_trim_finish (PodCovers *self, GAsyncResult *result, guint64 *kept, GError **error)
{
  g_autofree guint64 *bytes = g_task_propagate_pointer (G_TASK (result), error);

  if (bytes && kept)
    *kept = *bytes;
  return bytes != NULL;
}

void
pod_covers_trim (PodCovers *self)
{
  g_autoptr (GPtrArray) feeds = pod_store_feeds (pod_store_get_default (), 0);
  g_autoptr (GPtrArray) keep = g_ptr_array_new_with_free_func (g_free);

  for (guint i = 0; i < feeds->len; i++)
    {
      PodFeed *feed = feeds->pdata[i];

      g_ptr_array_add (keep, pod_covers_feed_slot (feed->url));
      /* its cover as 0.3.1 kept it, not taken in yet */
      if (feed->image && *feed->image)
        g_ptr_array_add (keep, g_strdup (feed->image));
    }
  g_ptr_array_add (keep, NULL);
  pod_covers_trim_async (self, (const char *const *) keep->pdata, NULL, NULL, NULL);
}

gboolean
pod_covers_busy (PodCovers *self)
{
  return g_hash_table_size (self->jobs) > 0 || self->trims > 0;
}

/* ---- the network back ------------------------------------------------------------------------------------------ */

static gboolean
emit_retry (gpointer data)
{
  PodCovers *self = data;

  self->retry_id = 0;
  /* checks that failed may be made again */
  g_hash_table_remove_all (self->checked);
  g_signal_emit (self, signals[RETRY_SIGNAL], 0);
  return G_SOURCE_REMOVE;
}

static void
schedule_retry (PodCovers *self)
{
  /* once for a burst of changes (a network joined tells several) */
  if (!self->retry_id)
    self->retry_id = g_timeout_add_seconds (2, emit_retry, self);
}

static void
on_network_changed (GNetworkMonitor *monitor, gboolean available, PodCovers *self)
{
  if (available)
    schedule_retry (self);
}

static void
on_images_setting (GSettings *settings, const char *key, PodCovers *self)
{
  schedule_retry (self);
}

static void
pod_covers_class_init (PodCoversClass *klass)
{
  signals[CHANGED] = g_signal_new ("changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                                   G_TYPE_NONE, 1, G_TYPE_STRING);
  signals[RETRY_SIGNAL] = g_signal_new ("retry", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                                        G_TYPE_NONE, 0);
  signals[IDLE] = g_signal_new ("idle", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
                                G_TYPE_NONE, 0);
}

static void
pod_covers_init (PodCovers *self)
{
  self->jobs = g_hash_table_new (g_str_hash, g_str_equal);
  self->checked = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, attempt_free);
}

PodCovers *
pod_covers_get_default (void)
{
  static PodCovers *covers;

  if (!covers)
    {
      init_dirs ();
      covers = g_object_new (POD_TYPE_COVERS, NULL);
      g_signal_connect (g_network_monitor_get_default (), "network-changed", G_CALLBACK (on_network_changed), covers);
      g_signal_connect (pod_settings (), "changed::mobile-images", G_CALLBACK (on_images_setting), covers);
    }
  return covers;
}
