/* dictate-chip: the models that run on this phone's own chip (its DSP or NPU), behind the user service vibeos-npu.
 *
 * The service listens on a socket of the session, $XDG_RUNTIME_DIR/vibeos-npu/api, and speaks HTTP with the paths of
 * OpenAI's API (npu/API.md); systemd starts it with the first request, and it leaves, its memory with it, when nobody
 * has asked for a few minutes. It has no network: what is asked of it stays on the phone. A phone whose chip it does
 * not know, or one without the package vibeos-npu, has no models here (dictate_chip_is_here ()).
 *
 * A model is a pack (dictate-download.h), its files as their makers publish them, each pinned by its size and
 * SHA-256, into vibeos-dictate/npu/ID under the user's data directory. The service then puts them into the chip's own
 * form, once, which takes it a minute, and removes the originals.
 *
 * DictateChip is what an app's pages show of it: one for the process, on the main thread. A download goes on when the
 * page it was started from has gone (the app is held until it is over, and the phone kept awake); only one comes at a
 * time, the next waits. */
#pragma once

#include "dictate-download.h"
#include "dictate-npu.h"

#include <gio/gio.h>

G_BEGIN_DECLS

/* the service's API: dictate-npu.h's, which hears and speaks through it */
#define DICTATE_CHIP_URL     DICTATE_NPU_CHIP_URL
#define dictate_chip_address dictate_npu_address
/* the models' ids; those that hear and speak (DICTATE_NPU_HEARING, …) belong to the languages they know:
 * dictate_npu_chip_id () */
#define DICTATE_CHIP_WORDS "lfm3"       /* a language model with tools */
#define DICTATE_CHIP_EYES  "lfm3-vl"    /* one that looks at pictures */

typedef enum {
  DICTATE_CHIP_UNKNOWN,         /* not asked yet, or no such chip */
  DICTATE_CHIP_ABSENT,          /* it can be downloaded */
  DICTATE_CHIP_DOWNLOADING,     /* or waiting for the one before it */
  DICTATE_CHIP_PREPARING,       /* the service is at it */
  DICTATE_CHIP_READY,
  DICTATE_CHIP_FAILED,          /* it was downloaded, and the service could not use it (dictate_chip_retry ()) */
} DictateChipState;

#define DICTATE_TYPE_CHIP (dictate_chip_get_type ())
G_DECLARE_FINAL_TYPE (DictateChip, dictate_chip, DICTATE, CHIP, GObject)

/* the process's one; the service has not been asked yet */
DictateChip       *dictate_chip_get_default (void);
/* asks the service what there is; "changed" once it has answered, and as long as a model is being prepared */
void               dictate_chip_refresh     (DictateChip *self);
/* this phone has a chip the service knows (FALSE until it has answered) */
gboolean           dictate_chip_is_here     (DictateChip *self);
DictateChipState   dictate_chip_get_state   (DictateChip *self, const char *id);
/* a line for the user: "Downloading: 412 MB of 1.3 GB", "1.3 GB to download", "Getting ready…", "On the phone" */
char              *dictate_chip_describe    (DictateChip *self, const char *id);
/* its pack: the name, the licence, the size */
const DictatePack *dictate_chip_pack        (const char *id);
const char        *dictate_chip_licence     (const char *id);        /* in the user's language */
void               dictate_chip_download    (DictateChip *self, const char *id);
/* stops its download; what came of it goes */
void               dictate_chip_cancel      (DictateChip *self, const char *id);
/* one that failed to be made ready is tried once more */
void               dictate_chip_retry       (DictateChip *self);
/* it lies among the user's files, downloaded: FALSE for one that came with the system (a phone's own package may bring
 * its models), which is not Vibe's to remove */
gboolean           dictate_chip_is_downloaded (const char *id);
/* takes it off the phone */
gboolean           dictate_chip_remove      (DictateChip *self, const char *id, GError **error);

/* Signals, on the main thread:
 *   "changed" (): a model's state, or how much of it has come
 *   "failed" (const char *id, const char *why): its download failed; `why` is for the user */

G_END_DECLS
