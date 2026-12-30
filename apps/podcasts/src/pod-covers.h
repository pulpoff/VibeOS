/* pod-covers: the pictures kept on disk, in pod_cache_dir ()/covers, as a podcast app keeps them: a cover seen once
 * is shown from there at every start, with no network, and asked for again only when it may have changed.
 *
 * A picture is kept under a slot. A podcast's cover is kept under its podcast (pod_covers_feed_slot: its feed's
 * address), whatever picture its feed names: when the feed names another one, the old one shows until the new one
 * has come, and is then replaced by it. Any other picture (an episode's own, a chapter's, a directory's) is kept under
 * its own address. A slot is two files, both written whole (a temporary file renamed, so that a killed app never
 * leaves half a file):
 *
 *   covers/HASH        the picture as its server sent it (HASH: the SHA-1 of the slot, which for a picture kept under
 *                      its address is the name 0.3.1 and before gave it, so their files are kept)
 *   covers/HASH.info   the address it came from, its ETag and Last-Modified, the SHA-1 of its bytes, and when its
 *                      server was last asked about it
 *
 * and its small copies, made by the lists (pod-widgets), are thumbs/SHA1-PX.png, named by the picture's own bytes:
 * the same picture under many addresses (an episode's copy of its podcast's cover) is made small once, and a picture
 * replaced never leaves a small copy of the old one in use.
 *
 * - A picture is asked for again conditionally (If-None-Match, If-Modified-Since; 304 keeps the file): a podcast's
 *   when POD_COVERS_RECHECK has passed (about a day), when its feed is refreshed after that, and at once when the
 *   feed names another picture (with its ETag still, when only the address's query differs: a token, a size); any
 *   other picture when POD_COVERS_RECHECK_OTHER has passed (a week). Only ever in the background, never on every
 *   view, and over mobile data only as mobile-images allows. A picture that comes as it was changes nothing.
 * - What comes has to be a picture (PNG, JPEG, GIF, WebP, AVIF/HEIF, BMP, TIFF, ICO, JPEG XL, SVG): a web page in its
 *   place (a sign-in, an error, a captive portal) is not kept, and the file there stays.
 * - A file that cannot be read as a picture (pod_covers_broken) is fetched again once; one that came so is not asked
 *   for again until it is due.
 * - pod_covers_trim keeps the covers and their small copies under POD_COVERS_LIMIT (100 MB; POD_COVERS_LIMIT in the
 *   environment sets other bytes), the least lately used first: a picture's file before its small copies, which go
 *   on showing it in the lists (and are asked about conditionally when due, as the same bytes). A subscribed podcast's cover is never removed; an unsubscribed one's a week after it
 *   was last shown. Stray temporary files (a write killed half way) go too. */
#pragma once

#include <gio/gio.h>

#include "pod-store.h"

G_BEGIN_DECLS

#define POD_COVERS_LIMIT         (100 * 1024 * 1024)
#define POD_COVERS_RECHECK       (20 * 3600)            /* a podcast's cover: about a day */
#define POD_COVERS_RECHECK_OTHER (7 * 24 * 3600)        /* an episode's or a chapter's picture: a week */

#define POD_TYPE_COVERS (pod_covers_get_type ())
G_DECLARE_FINAL_TYPE (PodCovers, pod_covers, POD, COVERS, GObject)

PodCovers  *pod_covers_get_default (void);

/* a podcast's slot, by its feed's address */
char       *pod_covers_feed_slot   (const char *feed_url);
/* the slot and address an episode's picture is shown from: its own picture under its address, or (when it has none,
 * or the one it names is its podcast's) its podcast's slot. `fallback_slot` and `fallback_url` (may be NULL): its
 * podcast's, to show while its own is not there; NULL when the picture is the podcast's. */
void        pod_covers_episode     (PodEpisode *episode, char **slot, const char **url, char **fallback_slot,
                                    const char **fallback_url);
/* the file an episode's picture is in now (its own, else its podcast's), for the media controls; NULL for none */
char       *pod_covers_episode_file (PodEpisode *episode);

/* the slot's file, whether it is there or not */
char       *pod_covers_file        (const char *slot);
/* the small copy, `px` pixels across, of the picture whose bytes' SHA-1 is `sha1` */
char       *pod_covers_thumb       (const char *sha1, int px);

/* what is known of a slot's file */
typedef struct {
  char    *url;                 /* the address it came from */
  char    *etag, *last_modified;
  char    *sha1;                /* of its bytes; NULL until they were read */
  char    *feed;                /* a podcast's: its feed's address */
  gint64   size;
  gint64   checked;             /* when it came, or its server was last asked about it (Unix seconds) */
  gboolean bad;                 /* it came, and could not be read as a picture */
} PodCoverInfo;

void        pod_cover_info_free    (PodCoverInfo *info);
G_DEFINE_AUTOPTR_CLEANUP_FUNC (PodCoverInfo, pod_cover_info_free)
/* whether its server is to be asked about it again (`url` is the picture wanted now) */
gboolean    pod_cover_info_due     (const PodCoverInfo *info, const char *slot, const char *url);

/* For the decoders, on their own threads (these do not touch the main loop):
 * - the slot opened: what is known of its file, NULL when there is none. A file from 0.3.1 and before (named by its
 *   address, with no .info) is taken in here: its SHA-1 noted and its small copies renamed to their new names, and a
 *   podcast's cover kept under its address moved to its podcast's slot (`url`: the picture wanted);
 * - its bytes found to be `sha1` (they were another picture than noted: a file replaced by another process);
 * - its file could not be read as a picture: removed to be fetched again, or (`fresh`: it had just come) kept as one
 *   that is not to be asked for again until it is due;
 * - it was shown: its last use noted (at most once an hour), for the trim. */
PodCoverInfo *pod_covers_open      (const char *slot, const char *url);
void        pod_covers_note        (const char *slot, const char *sha1, gint64 size);
void        pod_covers_broken      (const char *slot, gboolean fresh);
void        pod_covers_touch       (const char *slot);

/* The picture at `url` into the slot's file, for a cover that has none to show (or one that could not be read): the
 * file's path when it is there, or NULL and `error`. Fetched however many ask for it at once; cancelled when all who
 * asked have cancelled (unless a check also wants it). A file:// address is its own file, never copied. */
void        pod_covers_fetch       (PodCovers *self, const char *slot, const char *url, GCancellable *cancellable,
                                    GAsyncReadyCallback callback, gpointer data);
char       *pod_covers_fetch_finish (PodCovers *self, GAsyncResult *result, GError **error);
/* The slot's file asked about in the background, when it is due (`force`: whether or not), or fetched when there is
 * none: "changed" when it came as another picture. Not again within an hour after it failed, unless `url` is new. */
void        pod_covers_check       (PodCovers *self, const char *slot, const char *url, gboolean force);
/* a podcast's feed refreshed: its cover fetched when it is not there yet or the feed names another one, asked about
 * when it is due */
void        pod_covers_feed_refreshed (PodCovers *self, const char *feed_url, const char *image);

/* the limit kept (see above), with the subscribed podcasts' feed addresses (NULL-terminated), in the background */
void        pod_covers_trim_async  (PodCovers *self, const char *const *feed_urls, GCancellable *cancellable,
                                    GAsyncReadyCallback callback, gpointer data);
/* the bytes kept after it */
gboolean    pod_covers_trim_finish (PodCovers *self, GAsyncResult *result, guint64 *kept, GError **error);
/* the same, with the store's subscriptions, the result ignored */
void        pod_covers_trim        (PodCovers *self);

/* fetches, checks or a trim running */
gboolean    pod_covers_busy        (PodCovers *self);

/* Signals: "changed" (const char *slot): the slot's file is a picture it did not have before (it came, or replaced
 * another); "retry" (): the network came back, or mobile-images changed, for pictures that could not be had;
 * "idle" (): nothing runs any more */

G_END_DECLS
