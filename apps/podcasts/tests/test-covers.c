/* The covers kept on disk (pod-covers), against the test server, which counts the requests and answers 304 to an
 * ETag or a date it has:
 *
 * - a cover fetched once is kept, with its ETag and Last-Modified; shown again it asks nothing, and asked about when
 *   due it is asked conditionally: 304 keeps the file as it is (the same file, no new download, nothing told);
 * - a picture changed at the same address is fetched and replaced; a feed that names another picture has it fetched
 *   and put in the podcast's slot, the old one showing (its file there) until then; another token on the same
 *   picture's address is asked with its ETag and kept (304);
 * - a web page where the picture should be is not kept, and the file there stays;
 * - a file spoilt on disk is fetched again; one that came unreadable is not asked for again until it is due;
 * - a restart (a new process) finds the covers with no network asked;
 * - 0.3.1's cache (files named by their address, their small copies too) is taken in without a download;
 * - the trim keeps the limit, the least lately used first (their big files before their small copies), never removes
 *   a subscribed podcast's cover, removes an unsubscribed one's a week after its last use, and stray temporary files;
 *   one whose big file it removed is asked about conditionally for its small copies, and fetched whole when shown at
 *   another size;
 * - a fetch cancelled, and one held back over mobile data. */
#include "pod-covers.h"
#include "pod-settings.h"
#include "pod-store.h"
#include "pod-test-server.h"

#include <fcntl.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>

static PodTestServer *server;
static char *tmp;
static guint changes;
static char *last_changed;

typedef struct {
  gboolean done;
  char    *path;
  GError  *error;
} Got;

static void
on_got (GObject *source, GAsyncResult *result, gpointer data)
{
  Got *got = data;

  got->path = pod_covers_fetch_finish (POD_COVERS (source), result, &got->error);
  got->done = TRUE;
}

static Got
fetch (const char *slot, const char *url)
{
  Got got = { 0 };

  pod_covers_fetch (pod_covers_get_default (), slot, url, NULL, on_got, &got);
  g_assert_true (pod_test_wait (&got.done, 10));
  return got;
}

static void
got_clear (Got *got)
{
  g_clear_pointer (&got->path, g_free);
  g_clear_error (&got->error);
  got->done = FALSE;
}

/* the background work done */
static void
settle (void)
{
  for (int i = 0; i < 500 && pod_covers_busy (pod_covers_get_default ()); i++)
    pod_test_spin (10);
  g_assert_false (pod_covers_busy (pod_covers_get_default ()));
}

static void
on_changed (PodCovers *covers, const char *slot, gpointer data)
{
  changes++;
  g_free (last_changed);
  last_changed = g_strdup (slot);
}

static char *
art (const char *name)
{
  g_autofree char *path = g_strdup_printf ("/art/%s.png", name);

  return pod_test_server_url (server, path);
}

static guint
hits (const char *name)
{
  g_autofree char *path = g_strdup_printf ("/art/%s.png", name);

  return pod_test_server_hits (server, path);
}

static guint
not_modified (const char *name)
{
  g_autofree char *path = g_strdup_printf ("/art/%s.png", name);

  return pod_test_server_not_modified (server, path);
}

static GBytes *
slot_bytes (const char *slot)
{
  g_autofree char *path = pod_covers_file (slot);
  char *data = NULL;
  gsize length;

  if (!g_file_get_contents (path, &data, &length, NULL))
    return NULL;
  return g_bytes_new_take (data, length);
}

static gboolean
slot_is (const char *slot, const char *name, int version)
{
  g_autoptr (GBytes) have = slot_bytes (slot);
  g_autoptr (GBytes) want = pod_test_png (64, pod_test_art_colour (name, version));

  return have && g_bytes_equal (have, want);
}

static ino_t
inode_of (const char *slot)
{
  g_autofree char *path = pod_covers_file (slot);
  struct stat st;

  return stat (path, &st) == 0 ? st.st_ino : 0;
}

/* the slot's info changed as a test needs it (an older check, no validators) */
static void
edit_info (const char *slot, gint64 checked, gboolean drop_etag, gboolean drop_date)
{
  g_autofree char *file = pod_covers_file (slot);
  g_autofree char *path = g_strconcat (file, ".info", NULL);
  g_autoptr (GKeyFile) kf = g_key_file_new ();

  g_assert_true (g_key_file_load_from_file (kf, path, G_KEY_FILE_NONE, NULL));
  g_key_file_set_int64 (kf, "cover", "checked", checked);
  if (drop_etag)
    g_key_file_remove_key (kf, "cover", "etag", NULL);
  if (drop_date)
    g_key_file_remove_key (kf, "cover", "last-modified", NULL);
  g_assert_true (g_key_file_save_to_file (kf, path, NULL));
}

static gint64
now_s (void)
{
  return g_get_real_time () / G_USEC_PER_SEC;
}

/* ---- kept, asked about, 304 -------------------------------------------------------------------------------- */

static void
test_kept_and_not_modified (void)
{
  PodCovers *covers = pod_covers_get_default ();
  g_autofree char *slot = pod_covers_feed_slot ("https://example.org/a.xml");
  g_autofree char *url = art ("a");
  g_autofree char *file = pod_covers_file (slot);
  g_autoptr (PodCoverInfo) info = NULL;
  g_autoptr (GBytes) bytes = NULL;
  g_autofree char *sha1 = NULL;
  guint changes0 = changes;
  ino_t inode;
  Got got;

  got = fetch (slot, url);
  g_assert_no_error (got.error);
  g_assert_cmpstr (got.path, ==, file);
  g_assert_true (slot_is (slot, "a", 1));
  g_assert_cmpuint (hits ("a"), ==, 1);
  /* it came: told */
  g_assert_cmpuint (changes, ==, changes0 + 1);
  g_assert_cmpstr (last_changed, ==, slot);
  got_clear (&got);
  info = pod_covers_open (slot, url);
  bytes = slot_bytes (slot);
  sha1 = g_compute_checksum_for_bytes (G_CHECKSUM_SHA1, bytes);
  g_assert_nonnull (info);
  g_assert_cmpstr (info->url, ==, url);
  g_assert_cmpstr (info->etag, ==, "\"art-a-v1\"");
  g_assert_nonnull (info->last_modified);
  g_assert_cmpstr (info->sha1, ==, sha1);
  g_assert_cmpstr (info->feed, ==, "https://example.org/a.xml");
  g_assert_cmpint (info->size, ==, (gint64) g_bytes_get_size (bytes));
  g_assert_false (info->bad);
  g_assert_false (pod_cover_info_due (info, slot, url));
  /* shown again, not due: nothing asked */
  pod_covers_check (covers, slot, url, FALSE);
  settle ();
  g_assert_cmpuint (hits ("a"), ==, 1);
  /* asked about (forced): with its ETag; 304 keeps the very file, nothing downloaded, nothing told */
  inode = inode_of (slot);
  pod_covers_check (covers, slot, url, TRUE);
  settle ();
  g_assert_cmpuint (hits ("a"), ==, 2);
  g_assert_cmpuint (not_modified ("a"), ==, 1);
  g_assert_cmpuint (inode_of (slot), ==, inode);
  g_assert_true (slot_is (slot, "a", 1));
  g_assert_cmpuint (changes, ==, changes0 + 1);
  /* fetched for a view while it is there: asked conditionally, 304 again */
  got = fetch (slot, url);
  g_assert_no_error (got.error);
  g_assert_cmpuint (not_modified ("a"), ==, 2);
  g_assert_cmpuint (inode_of (slot), ==, inode);
  got_clear (&got);
}

static void
test_due (void)
{
  PodCovers *covers = pod_covers_get_default ();
  g_autofree char *slot = pod_covers_feed_slot ("https://example.org/due.xml");
  g_autofree char *url = art ("due");
  g_autofree char *episode = art ("due-episode");
  PodCoverInfo info = { 0 };
  ino_t inode;
  Got got;

  /* a podcast's cover is due after about a day, another picture after a week */
  info.url = url;
  info.checked = now_s () - 21 * 3600;
  g_assert_true (pod_cover_info_due (&info, slot, url));
  g_assert_false (pod_cover_info_due (&info, episode, url));
  info.checked = now_s () - 8 * 24 * 3600;
  g_assert_true (pod_cover_info_due (&info, episode, url));
  info.checked = now_s () - 3600;
  g_assert_false (pod_cover_info_due (&info, slot, url));
  /* another picture named: due at once */
  g_assert_true (pod_cover_info_due (&info, slot, episode));
  /* a clock set back a day after the check */
  info.checked = now_s () + 24 * 3600;
  g_assert_true (pod_cover_info_due (&info, slot, url));

  /* a cover a day old asked about by its being shown: If-None-Match, 304 */
  got = fetch (slot, url);
  g_assert_no_error (got.error);
  got_clear (&got);
  inode = inode_of (slot);
  edit_info (slot, now_s () - 2 * 24 * 3600, FALSE, FALSE);
  pod_covers_check (covers, slot, url, FALSE);
  settle ();
  g_assert_cmpuint (hits ("due"), ==, 2);
  g_assert_cmpuint (not_modified ("due"), ==, 1);
  g_assert_cmpuint (inode_of (slot), ==, inode);
  /* not again this hour, whatever is asked */
  edit_info (slot, now_s () - 2 * 24 * 3600, FALSE, FALSE);
  pod_covers_check (covers, slot, url, FALSE);
  settle ();
  g_assert_cmpuint (hits ("due"), ==, 2);
  /* with its date only (no ETag came): If-Modified-Since, 304 */
  edit_info (slot, now_s () - 2 * 24 * 3600, TRUE, FALSE);
  pod_covers_check (covers, slot, url, TRUE);
  settle ();
  g_assert_cmpuint (not_modified ("due"), ==, 2);
  /* with neither (0.3.1's files): the time it came, which is after the server's Last-Modified: 304 */
  edit_info (slot, now_s () - 2 * 24 * 3600, TRUE, TRUE);
  pod_covers_check (covers, slot, url, TRUE);
  settle ();
  g_assert_cmpuint (not_modified ("due"), ==, 3);
  g_assert_cmpuint (inode_of (slot), ==, inode);
  g_assert_cmpuint (hits ("due"), ==, 4);
}

/* ---- replaced -------------------------------------------------------------------------------------------- */

static void
test_replaced (void)
{
  PodCovers *covers = pod_covers_get_default ();
  g_autofree char *slot = pod_covers_feed_slot ("https://example.org/r.xml");
  g_autofree char *url = art ("r");
  g_autoptr (PodCoverInfo) info = NULL;
  guint changes0;
  Got got;

  got = fetch (slot, url);
  g_assert_no_error (got.error);
  got_clear (&got);
  changes0 = changes;
  /* the same address, another picture: its new ETag, the file replaced, told */
  pod_test_server_set_art (server, "r", 2);
  pod_covers_check (covers, slot, url, TRUE);
  settle ();
  g_assert_cmpuint (hits ("r"), ==, 2);
  g_assert_cmpuint (not_modified ("r"), ==, 0);
  g_assert_true (slot_is (slot, "r", 2));
  g_assert_cmpuint (changes, ==, changes0 + 1);
  g_assert_cmpstr (last_changed, ==, slot);
  info = pod_covers_open (slot, url);
  g_assert_cmpstr (info->etag, ==, "\"art-r-v2\"");
}

static void
test_new_address (void)
{
  PodCovers *covers = pod_covers_get_default ();
  const char *feed = "https://example.org/n.xml";
  g_autofree char *slot = pod_covers_feed_slot (feed);
  g_autofree char *old = art ("n-old"), *now = art ("n-new");
  g_autofree char *token = g_strconcat (now, "?token=2", NULL);
  g_autoptr (PodCoverInfo) info = NULL, after = NULL;
  gboolean always_there = TRUE;
  guint changes0;

  /* subscribed: the feed's refresh fetches its cover, so that it is there with no network later */
  pod_covers_feed_refreshed (covers, feed, old);
  settle ();
  g_assert_true (slot_is (slot, "n-old", 1));
  changes0 = changes;
  /* the feed names another picture: fetched (nothing to ask conditionally of another address) and put in the
   * podcast's slot; its old picture there all the while */
  pod_covers_feed_refreshed (covers, feed, now);
  while (pod_covers_busy (covers))
    {
      g_autofree char *file = pod_covers_file (slot);

      always_there = always_there && g_file_test (file, G_FILE_TEST_EXISTS);
      g_main_context_iteration (NULL, TRUE);
    }
  g_assert_true (always_there);
  g_assert_true (slot_is (slot, "n-new", 1));
  g_assert_cmpuint (hits ("n-new"), ==, 1);
  g_assert_cmpuint (changes, ==, changes0 + 1);
  info = pod_covers_open (slot, now);
  g_assert_cmpstr (info->url, ==, now);
  g_assert_false (pod_cover_info_due (info, slot, now));
  /* the same picture with another token: asked with its ETag, 304, kept under the new address */
  pod_covers_feed_refreshed (covers, feed, token);
  settle ();
  g_assert_cmpuint (hits ("n-new"), ==, 2);
  g_assert_cmpuint (not_modified ("n-new"), ==, 1);
  g_assert_cmpuint (changes, ==, changes0 + 1);
  after = pod_covers_open (slot, token);
  g_assert_cmpstr (after->url, ==, token);
  /* refreshed again, nothing new: nothing asked */
  pod_covers_feed_refreshed (covers, feed, token);
  settle ();
  g_assert_cmpuint (hits ("n-new"), ==, 2);
}

/* ---- not a picture, spoilt ------------------------------------------------------------------------------------ */

static void
test_not_a_picture (void)
{
  PodCovers *covers = pod_covers_get_default ();
  g_autofree char *page = pod_test_server_url (server, "/art-page/x.png");
  g_autofree char *page_file = pod_covers_file (page);
  const char *feed = "https://example.org/p.xml";
  g_autofree char *slot = pod_covers_feed_slot (feed);
  g_autofree char *url = art ("p");
  g_autoptr (PodCoverInfo) info = NULL;
  guint changes0;
  Got got;

  /* a sign-in page where the picture should be: not kept */
  got = fetch (NULL, page);
  g_assert_error (got.error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
  g_assert_false (g_file_test (page_file, G_FILE_TEST_EXISTS));
  got_clear (&got);
  /* a cover there, and the feed names a page: the cover stays as it was */
  got = fetch (slot, url);
  got_clear (&got);
  changes0 = changes;
  pod_covers_feed_refreshed (covers, feed, page);
  settle ();
  g_assert_true (slot_is (slot, "p", 1));
  g_assert_cmpuint (changes, ==, changes0);
  info = pod_covers_open (slot, url);
  g_assert_cmpstr (info->url, ==, url);
}

static void
test_spoilt (void)
{
  PodCovers *covers = pod_covers_get_default ();
  g_autofree char *url = art ("s");
  g_autofree char *file = pod_covers_file (url);
  g_autoptr (PodCoverInfo) info = NULL, bad = NULL;
  Got got;

  got = fetch (NULL, url);
  g_assert_no_error (got.error);
  got_clear (&got);
  /* spoilt on disk (as a decoder finds it): removed and fetched again whole, not asked for conditionally */
  g_assert_true (g_file_set_contents (file, "spoilt", -1, NULL));
  pod_covers_broken (url, FALSE);
  g_assert_false (g_file_test (file, G_FILE_TEST_EXISTS));
  got = fetch (NULL, url);
  g_assert_no_error (got.error);
  g_assert_cmpstr (got.path, ==, file);
  g_assert_cmpuint (hits ("s"), ==, 2);
  g_assert_cmpuint (not_modified ("s"), ==, 0);
  g_assert_true (slot_is (url, "s", 1));
  got_clear (&got);
  /* one that came and could not be read: kept as such, not asked for again until it is due */
  pod_covers_broken (url, TRUE);
  bad = pod_covers_open (url, url);
  g_assert_true (bad->bad);
  g_assert_false (pod_cover_info_due (bad, url, url));
  /* asked again (due) and another picture came: no longer bad, told */
  pod_test_server_set_art (server, "s", 2);
  pod_covers_check (covers, url, url, TRUE);
  settle ();
  info = pod_covers_open (url, url);
  g_assert_false (info->bad);
  g_assert_true (slot_is (url, "s", 2));
  g_assert_cmpstr (last_changed, ==, url);
}

/* ---- a restart -------------------------------------------------------------------------------------------- */

static void
test_restart (void)
{
  const char *feed = "https://example.org/restart.xml";
  g_autofree char *slot = pod_covers_feed_slot (feed);

  if (g_test_subprocess ())
    {
      /* a new process: nothing of the last run in memory, and no server to ask */
      PodCovers *covers = pod_covers_get_default ();
      const char *url = g_getenv ("POD_TEST_COVERS_URL"), *episode = g_getenv ("POD_TEST_COVERS_EPISODE");
      g_autoptr (PodCoverInfo) info = pod_covers_open (slot, url);
      g_autoptr (PodCoverInfo) own = pod_covers_open (episode, episode);
      g_autoptr (GBytes) bytes = slot_bytes (slot);
      g_autofree char *sha1 = g_compute_checksum_for_bytes (G_CHECKSUM_SHA1, bytes);

      g_assert_nonnull (info);
      g_assert_nonnull (own);
      g_assert_cmpstr (info->sha1, ==, sha1);
      g_assert_false (pod_cover_info_due (info, slot, url));
      g_assert_false (pod_cover_info_due (own, episode, episode));
      /* shown: nothing asked */
      pod_covers_check (covers, slot, url, FALSE);
      pod_covers_check (covers, episode, episode, FALSE);
      settle ();
      g_assert_nonnull (slot_bytes (slot));
      g_assert_nonnull (slot_bytes (episode));
      return;
    }
  {
    g_autofree char *url = art ("restart");
    g_autofree char *episode = art ("restart-episode");
    guint before;
    Got got;

    got = fetch (slot, url);
    g_assert_no_error (got.error);
    got_clear (&got);
    got = fetch (NULL, episode);
    g_assert_no_error (got.error);
    got_clear (&got);
    before = hits ("restart") + hits ("restart-episode");
    g_setenv ("POD_TEST_COVERS_DIR", tmp, TRUE);
    g_setenv ("POD_TEST_COVERS_URL", url, TRUE);
    g_setenv ("POD_TEST_COVERS_EPISODE", episode, TRUE);
    g_test_trap_subprocess (NULL, 20 * G_USEC_PER_SEC, G_TEST_SUBPROCESS_INHERIT_STDERR);
    g_test_trap_assert_passed ();
    g_unsetenv ("POD_TEST_COVERS_DIR");
    /* any request it made is answered now: there was none */
    pod_test_spin (300);
    g_assert_cmpuint (hits ("restart") + hits ("restart-episode"), ==, before);
  }
}

/* ---- 0.3.1's cache ----------------------------------------------------------------------------------------- */

static void
write_file (const char *path, GBytes *bytes)
{
  g_autofree char *dir = g_path_get_dirname (path);

  g_mkdir_with_parents (dir, 0700);
  g_assert_true (g_file_set_contents (path, g_bytes_get_data (bytes, NULL), (gssize) g_bytes_get_size (bytes), NULL));
}

static void
test_legacy (void)
{
  const char *url = "https://example.org/old-cover.png", *episode = "https://example.org/old-episode.png";
  const char *feed = "https://example.org/old.xml";
  g_autofree char *slot = pod_covers_feed_slot (feed);
  g_autofree char *hash = g_compute_checksum_for_string (G_CHECKSUM_SHA1, url, -1);
  g_autofree char *thumb_name = g_strdup_printf ("%s-192.png", hash);
  g_autofree char *old_thumb = g_build_filename (pod_cache_dir (), "thumbs", thumb_name, NULL);
  g_autofree char *old_file = pod_covers_file (url);
  g_autoptr (GBytes) png = pod_test_png (32, 0x336699), small = pod_test_png (8, 0x336699);
  g_autoptr (GBytes) other = pod_test_png (32, 0x993366);
  g_autofree char *sha1 = g_compute_checksum_for_bytes (G_CHECKSUM_SHA1, png);
  g_autofree char *new_thumb = pod_covers_thumb (sha1, 192);
  g_autofree char *episode_file = pod_covers_file (episode);
  g_autoptr (PodCoverInfo) info = NULL, own = NULL;

  /* as 0.3.1 left them: the picture named by its address, its small copy too, no info */
  write_file (old_file, png);
  write_file (old_thumb, small);
  write_file (episode_file, other);
  /* the podcast's cover taken into its slot: no network */
  info = pod_covers_open (slot, url);
  g_assert_nonnull (info);
  g_assert_cmpstr (info->url, ==, url);
  g_assert_cmpstr (info->sha1, ==, sha1);
  g_assert_cmpstr (info->feed, ==, feed);
  g_assert_false (pod_cover_info_due (info, slot, url));
  {
    g_autoptr (GBytes) moved = slot_bytes (slot);

    g_assert_true (g_bytes_equal (moved, png));
  }
  /* the address's file stays (a directory's list may show it), the small copy has its new name */
  g_assert_true (g_file_test (old_file, G_FILE_TEST_EXISTS));
  g_assert_false (g_file_test (old_thumb, G_FILE_TEST_EXISTS));
  g_assert_true (g_file_test (new_thumb, G_FILE_TEST_EXISTS));
  /* an episode's picture under its address: taken in where it is */
  own = pod_covers_open (episode, episode);
  g_assert_nonnull (own);
  g_assert_cmpstr (own->url, ==, episode);
  g_assert_null (own->feed);
  g_assert_false (pod_cover_info_due (own, episode, episode));
}

/* ---- the trim ----------------------------------------------------------------------------------------------- */

static void
set_used (const char *slot, gint64 age)
{
  g_autofree char *file = pod_covers_file (slot);
  g_autofree char *info = g_strconcat (file, ".info", NULL);
  struct timespec times[2] = { { .tv_sec = now_s () - age }, { .tv_nsec = UTIME_OMIT } };

  utimensat (AT_FDCWD, file, times, 0);
  utimensat (AT_FDCWD, info, times, 0);
}

/* a slot of `size` bytes and one small copy, last used `age` seconds ago; its SHA-1 */
static char *
make_slot (const char *slot, const char *url, gsize size, gint64 age)
{
  g_autofree char *file = pod_covers_file (slot);
  g_autofree char *body = g_strnfill (size, 'x');
  g_autoptr (PodCoverInfo) info = NULL;
  g_autoptr (GBytes) bytes = NULL;
  g_autoptr (GBytes) thumb = g_bytes_new_static ("thumb", 5);
  g_autofree char *thumb_path = NULL;

  /* each its own bytes */
  memcpy (body, slot, MIN (strlen (slot), size));
  bytes = g_bytes_new (body, size);
  write_file (file, bytes);
  info = pod_covers_open (slot, url);
  g_assert_nonnull (info);
  thumb_path = pod_covers_thumb (info->sha1, 192);
  write_file (thumb_path, thumb);
  set_used (slot, age);
  return g_strdup (info->sha1);
}

static gboolean
has (const char *slot, gboolean *info, gboolean *thumb, const char *sha1)
{
  g_autofree char *file = pod_covers_file (slot);
  g_autofree char *info_path = g_strconcat (file, ".info", NULL);
  g_autofree char *thumb_path = pod_covers_thumb (sha1, 192);

  *info = g_file_test (info_path, G_FILE_TEST_EXISTS);
  *thumb = g_file_test (thumb_path, G_FILE_TEST_EXISTS);
  return g_file_test (file, G_FILE_TEST_EXISTS);
}

static void
on_trimmed (GObject *source, GAsyncResult *result, gpointer data)
{
  guint64 *kept = data;

  g_assert_true (pod_covers_trim_finish (POD_COVERS (source), result, kept, NULL));
}

static guint64
trim (const char *const *keep, guint64 limit)
{
  g_autofree char *bytes = g_strdup_printf ("%" G_GUINT64_FORMAT, limit);
  guint64 kept = G_MAXUINT64;

  g_setenv ("POD_COVERS_LIMIT", bytes, TRUE);
  pod_covers_trim_async (pod_covers_get_default (), keep, NULL, on_trimmed, &kept);
  for (int i = 0; i < 500 && kept == G_MAXUINT64; i++)
    pod_test_spin (10);
  g_assert_cmpuint (kept, !=, G_MAXUINT64);
  g_unsetenv ("POD_COVERS_LIMIT");
  return kept;
}

static void
test_trim (void)
{
  const gint64 day = 24 * 3600;
  const gsize k = 1024;
  g_autofree char *s1 = NULL, *s2 = NULL, *u1 = NULL, *u2 = NULL;
  char *e[7] = { NULL };
  g_autofree char *slot_s1 = NULL, *slot_s2 = NULL, *slot_u1 = NULL, *slot_u2 = NULL;
  g_autofree char *covers_dir = NULL, *thumbs_dir = NULL;
  g_autofree char *stray_old = NULL, *stray_new = NULL, *orphan_old = NULL, *orphan_new = NULL;
  const char *keep[3];
  gboolean info, thumb;
  guint64 kept;
  struct timespec two_hours[2] = { { .tv_sec = now_s () - 7200 }, { .tv_sec = now_s () - 7200 } };

  if (!g_test_subprocess ())
    {
      /* a cache of its own: nothing of the other tests in it */
      g_autofree char *own = g_dir_make_tmp ("pod-covers-trim-XXXXXX", NULL);

      g_setenv ("POD_TEST_COVERS_DIR", own, TRUE);
      g_test_trap_subprocess (NULL, 60 * G_USEC_PER_SEC, G_TEST_SUBPROCESS_INHERIT_STDERR);
      g_unsetenv ("POD_TEST_COVERS_DIR");
      pod_test_remove_tree (own);
      g_test_trap_assert_passed ();
      return;
    }
  slot_s1 = pod_covers_feed_slot ("https://example.org/s1.xml");
  slot_s2 = pod_covers_feed_slot ("https://example.org/s2.xml");
  slot_u1 = pod_covers_feed_slot ("https://example.org/u1.xml");
  slot_u2 = pod_covers_feed_slot ("https://example.org/u2.xml");
  /* two subscriptions, unused for a month: never removed */
  s1 = make_slot (slot_s1, "https://example.org/s1.png", 300 * k, 30 * day);
  s2 = make_slot (slot_s2, "https://example.org/s2.png", 300 * k, 30 * day);
  /* unsubscribed: one last shown 8 days ago, one yesterday */
  u1 = make_slot (slot_u1, "https://example.org/u1.png", 300 * k, 8 * day);
  u2 = make_slot (slot_u2, "https://example.org/u2.png", 300 * k, day - 600);
  /* episodes' pictures, e[n] last shown n days ago (e[1] half a day) */
  for (int n = 1; n <= 6; n++)
    {
      g_autofree char *url = g_strdup_printf ("https://example.org/e%d.png", n);

      e[n] = make_slot (url, url, 200 * k, n == 1 ? day / 2 : n * day);
    }
  covers_dir = g_build_filename (pod_cache_dir (), "covers", NULL);
  thumbs_dir = g_build_filename (pod_cache_dir (), "thumbs", NULL);
  /* a write killed half way two hours ago, and one going on */
  stray_old = g_build_filename (covers_dir, "0123456789abcdef0123456789abcdef01234567.AB12CD", NULL);
  stray_new = g_build_filename (covers_dir, "0123456789abcdef0123456789abcdef01234567.EF34GH", NULL);
  g_assert_true (g_file_set_contents (stray_old, "half", -1, NULL));
  g_assert_true (g_file_set_contents (stray_new, "half", -1, NULL));
  utimensat (AT_FDCWD, stray_old, two_hours, 0);
  /* small copies of no picture kept: an old one, and one just made */
  orphan_old = g_build_filename (thumbs_dir, "fedcba9876543210fedcba9876543210fedcba98-96.png", NULL);
  orphan_new = g_build_filename (thumbs_dir, "fedcba9876543210fedcba9876543210fedcba97-96.png", NULL);
  g_assert_true (g_file_set_contents (orphan_old, "orphan", -1, NULL));
  g_assert_true (g_file_set_contents (orphan_new, "orphan", -1, NULL));
  utimensat (AT_FDCWD, orphan_old, two_hours, 0);

  keep[0] = slot_s1;
  keep[1] = slot_s2;
  keep[2] = NULL;
  /* 2.4 MB kept, the limit 1.5 MB: the week-old unsubscribed one goes, then down to 1.35 MB */
  kept = trim (keep, 1500 * k);
  g_assert_cmpuint (kept, <=, 1500 * k);
  /* the subscriptions' covers whole */
  g_assert_true (has (slot_s1, &info, &thumb, s1) && info && thumb);
  g_assert_true (has (slot_s2, &info, &thumb, s2) && info && thumb);
  /* unsubscribed a week and more: gone, its small copy too */
  g_assert_false (has (slot_u1, &info, &thumb, u1) || info || thumb);
  /* the least lately used episodes' files went first (e6 to e3: 800 KB), their small copies and info staying for
   * the lists; the later ones kept whole */
  for (int n = 1; n <= 6; n++)
    {
      g_autofree char *url = g_strdup_printf ("https://example.org/e%d.png", n);

      g_assert_cmpint (has (url, &info, &thumb, e[n]), ==, n <= 2);
      g_assert_true (info && thumb);
    }
  g_assert_true (has (slot_u2, &info, &thumb, u2) && info && thumb);
  /* the killed write gone, the one going on not */
  g_assert_false (g_file_test (stray_old, G_FILE_TEST_EXISTS));
  g_assert_true (g_file_test (stray_new, G_FILE_TEST_EXISTS));
  g_assert_false (g_file_test (orphan_old, G_FILE_TEST_EXISTS));
  g_assert_true (g_file_test (orphan_new, G_FILE_TEST_EXISTS));

  /* a limit the subscriptions alone are over: everything else goes, they stay whole */
  kept = trim (keep, 100 * k);
  g_assert_cmpuint (kept, >=, 600 * k);
  g_assert_true (has (slot_s1, &info, &thumb, s1) && info && thumb);
  g_assert_true (has (slot_s2, &info, &thumb, s2) && info && thumb);
  g_assert_false (has (slot_u2, &info, &thumb, u2) || info || thumb);
  for (int n = 1; n <= 6; n++)
    {
      g_autofree char *url = g_strdup_printf ("https://example.org/e%d.png", n);

      g_assert_false (has (url, &info, &thumb, e[n]) || info || thumb);
    }
  for (int n = 1; n <= 6; n++)
    g_free (e[n]);
}

static void
test_trimmed (void)
{
  PodCovers *covers = pod_covers_get_default ();
  g_autofree char *url = art ("trimmed");
  g_autofree char *file = pod_covers_file (url);
  g_autoptr (PodCoverInfo) info = NULL, after = NULL;
  g_autoptr (GBytes) small = pod_test_png (8, 0x123456);
  g_autofree char *thumb = NULL;
  Got got;

  got = fetch (NULL, url);
  g_assert_no_error (got.error);
  got_clear (&got);
  info = pod_covers_open (url, url);
  thumb = pod_covers_thumb (info->sha1, 96);
  write_file (thumb, small);
  /* the trim took its big file, and it is due */
  g_assert_cmpint (g_unlink (file), ==, 0);
  edit_info (url, now_s () - 8 * 24 * 3600, FALSE, FALSE);
  /* asked about with its ETag: 304, nothing downloaded, its small copy still its picture */
  pod_covers_check (covers, url, url, FALSE);
  settle ();
  g_assert_cmpuint (hits ("trimmed"), ==, 2);
  g_assert_cmpuint (not_modified ("trimmed"), ==, 1);
  g_assert_false (g_file_test (file, G_FILE_TEST_EXISTS));
  after = pod_covers_open (url, url);
  g_assert_false (pod_cover_info_due (after, url, url));
  g_assert_cmpstr (after->sha1, ==, info->sha1);
  /* not due: nothing asked */
  pod_covers_check (covers, url, url, FALSE);
  settle ();
  g_assert_cmpuint (hits ("trimmed"), ==, 2);
  /* shown at another size: the whole picture, not asked conditionally */
  got = fetch (NULL, url);
  g_assert_no_error (got.error);
  g_assert_cmpuint (hits ("trimmed"), ==, 3);
  g_assert_cmpuint (not_modified ("trimmed"), ==, 1);
  g_assert_true (slot_is (url, "trimmed", 1));
  got_clear (&got);
}

/* ---- cancelled, mobile data -------------------------------------------------------------------------------- */

static void
on_cancelled_got (GObject *source, GAsyncResult *result, gpointer data)
{
  Got *got = data;

  got->path = pod_covers_fetch_finish (POD_COVERS (source), result, &got->error);
  got->done = TRUE;
}

static void
test_cancelled (void)
{
  g_autofree char *url = pod_test_server_url (server, "/slow.xml");
  g_autofree char *file = pod_covers_file (url);
  g_autoptr (GCancellable) cancellable = g_cancellable_new ();
  Got got = { 0 };

  pod_covers_fetch (pod_covers_get_default (), NULL, url, cancellable, on_cancelled_got, &got);
  pod_test_spin (200);
  g_cancellable_cancel (cancellable);
  g_assert_true (pod_test_wait (&got.done, 5));
  g_assert_error (got.error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
  /* the fetch let go with it */
  settle ();
  g_assert_false (g_file_test (file, G_FILE_TEST_EXISTS));
  got_clear (&got);
}

static void
test_mobile (void)
{
  g_autofree char *url = art ("mobile");
  Got got;

  g_setenv ("POD_METERED", "1", TRUE);
  g_settings_set_boolean (pod_settings (), "mobile-images", FALSE);
  got = fetch (NULL, url);
  g_assert_error (got.error, G_IO_ERROR, G_IO_ERROR_NETWORK_UNREACHABLE);
  g_assert_cmpuint (hits ("mobile"), ==, 0);
  got_clear (&got);
  /* allowed: fetched */
  g_settings_set_boolean (pod_settings (), "mobile-images", TRUE);
  got = fetch (NULL, url);
  g_assert_no_error (got.error);
  g_assert_cmpuint (hits ("mobile"), ==, 1);
  got_clear (&got);
  g_setenv ("POD_METERED", "0", TRUE);
}

/* ---- an episode's picture ------------------------------------------------------------------------------------ */

static void
test_episode (void)
{
  g_autoptr (PodEpisode) e = g_object_new (POD_TYPE_EPISODE, NULL);
  g_autofree char *slot = NULL, *fallback = NULL, *podcast = pod_covers_feed_slot ("https://example.org/ep.xml");
  g_autofree char *own = art ("ep-own"), *cover = art ("ep-cover");
  g_autofree char *file = NULL;
  const char *url, *fallback_url;
  Got got;

  e->feed_url = g_strdup ("https://example.org/ep.xml");
  e->feed_image = g_strdup (cover);
  /* none of its own: its podcast's, from the podcast's slot */
  pod_covers_episode (e, &slot, &url, &fallback, &fallback_url);
  g_assert_cmpstr (slot, ==, podcast);
  g_assert_cmpstr (url, ==, cover);
  g_assert_null (fallback);
  g_clear_pointer (&slot, g_free);
  /* its own the same as its podcast's (many feeds repeat it): the podcast's slot still */
  e->image = g_strdup (cover);
  pod_covers_episode (e, &slot, &url, &fallback, &fallback_url);
  g_assert_cmpstr (slot, ==, podcast);
  g_assert_null (fallback);
  g_clear_pointer (&slot, g_free);
  /* its own: under its address, the podcast's standing in */
  g_free (e->image);
  e->image = g_strdup (own);
  pod_covers_episode (e, &slot, &url, &fallback, &fallback_url);
  g_assert_cmpstr (slot, ==, own);
  g_assert_cmpstr (url, ==, own);
  g_assert_cmpstr (fallback, ==, podcast);
  g_assert_cmpstr (fallback_url, ==, cover);
  /* the media controls' picture: its podcast's until its own is there */
  g_assert_null (pod_covers_episode_file (e));
  got = fetch (podcast, cover);
  got_clear (&got);
  file = pod_covers_episode_file (e);
  {
    g_autofree char *podcast_file = pod_covers_file (podcast);

    g_assert_cmpstr (file, ==, podcast_file);
  }
  g_clear_pointer (&file, g_free);
  got = fetch (own, own);
  file = pod_covers_episode_file (e);
  g_assert_cmpstr (file, ==, got.path);
  got_clear (&got);
}

int
main (int argc, char **argv)
{
  const char *own = g_getenv ("POD_TEST_COVERS_DIR");
  g_autofree char *cache = NULL, *data = NULL;
  int status;

  g_test_init (&argc, &argv, NULL);
  tmp = own ? g_strdup (own) : g_dir_make_tmp ("pod-covers-XXXXXX", NULL);
  cache = g_build_filename (tmp, "cache", NULL);
  data = g_build_filename (tmp, "data", NULL);
  g_setenv ("POD_CACHE_DIR", cache, TRUE);
  g_setenv ("POD_DATA_DIR", data, TRUE);
  g_setenv ("POD_METERED", "0", TRUE);
  if (!g_test_subprocess ())
    server = pod_test_server_new ();
  g_signal_connect (pod_covers_get_default (), "changed", G_CALLBACK (on_changed), NULL);
  g_test_add_func ("/covers/kept-and-not-modified", test_kept_and_not_modified);
  g_test_add_func ("/covers/due", test_due);
  g_test_add_func ("/covers/replaced", test_replaced);
  g_test_add_func ("/covers/new-address", test_new_address);
  g_test_add_func ("/covers/not-a-picture", test_not_a_picture);
  g_test_add_func ("/covers/spoilt", test_spoilt);
  g_test_add_func ("/covers/restart", test_restart);
  g_test_add_func ("/covers/legacy", test_legacy);
  g_test_add_func ("/covers/trim", test_trim);
  g_test_add_func ("/covers/trimmed", test_trimmed);
  g_test_add_func ("/covers/cancelled", test_cancelled);
  g_test_add_func ("/covers/mobile", test_mobile);
  g_test_add_func ("/covers/episode", test_episode);
  status = g_test_run ();
  if (!g_test_subprocess ())
    {
      pod_test_server_free (server);
      pod_test_remove_tree (tmp);
    }
  g_free (last_changed);
  g_free (tmp);
  return status;
}
