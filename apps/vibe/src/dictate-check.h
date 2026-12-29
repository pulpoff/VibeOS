/* dictate-check: whether a model's server (dictate-provider.h) answers where it should, in the protocol Vibe speaks:
 * the test in Settings, Chat model. It asks as Vibe does (the same address, key, model and streaming), in four steps,
 * each only when the one before went through:
 *
 *   SERVER  something answers at the address, and takes the key
 *   MODEL   it is a model server: its /models is a list of models, with the one Vibe is to use
 *   REPLY   a short question is answered in server-sent events that Vibe can read, up to their proper end
 *   TOOLS   asked to, the model calls a tool, by its name and with arguments that are JSON
 *
 * What is sent is written here, fixed: nothing of the user's or the phone's. It never uses VibeOS's own server. */
#pragma once

#include "dictate-provider.h"

#include <gio/gio.h>

G_BEGIN_DECLS

typedef enum {
  DICTATE_CHECK_SERVER,
  DICTATE_CHECK_MODEL,
  DICTATE_CHECK_REPLY,
  DICTATE_CHECK_TOOLS,
  DICTATE_CHECK_N_STEPS
} DictateCheckStep;

typedef enum {
  DICTATE_CHECK_WAITING,        /* not come to; it stays so after a step that failed */
  DICTATE_CHECK_RUNNING,
  DICTATE_CHECK_GOOD,
  DICTATE_CHECK_WARNING,        /* Vibe can chat, but something is not as it should be */
  DICTATE_CHECK_BAD,
} DictateCheckState;

/* a step's news, on the thread that checks; `detail` is a sentence for the user */
typedef void (*DictateCheckNews) (DictateCheckStep step, DictateCheckState state, const char *detail, gpointer data);

/* the test, which takes as long as the server does: on a thread of its own. Whether Vibe can chat with it */
gboolean dictate_check_run    (const DictateProvider *provider, DictateCheckNews news, gpointer data,
                               GCancellable *cancellable);
/* the names of the models it has, or NULL with an error worded for the user; blocks, as above */
GStrv    dictate_check_models (const DictateProvider *provider, GCancellable *cancellable, GError **error);

G_END_DECLS
