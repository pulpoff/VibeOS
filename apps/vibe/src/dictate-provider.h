/* dictate-provider: whose model Vibe chats with. VibeOS's own server (the talk-brain setting), unless the user chose
 * another in Settings, Chat model (dictate-chat-page.h). The choice is kept in ~/.config/vibeos/vibe.conf, 0600, with
 * a group for each provider, so that going from one to another and back loses nothing:
 *
 *   [chat]
 *   provider=ds4
 *   [ds4]
 *   url=http://192.168.1.20:8000/v1
 *   session=2
 *   [zai]
 *   key=...
 *   model=glm-5.4
 *
 * (key, model and url under [chat] itself, as the file was once written by hand, are the chosen provider's.)
 *
 * provider is claude, openai, deepseek, zai, ds4 or phone; key is an API key of one's own account; Claude, GLM and ds4
 * have a model when none is named. ds4 is no company but a server of the user's own (ds4-server, with DeepSeek V4.1 Flash
 * 1214): it needs no key, and has an address. phone is a model on the phone's own neural processor, where one is
 * installed (npu.json in vibeos-dictate/brain, dictate-npu.h): it has nothing to set, and answers without a network;
 * to everything else in Vibe it is a server of the user's own. What Vibe reads on the phone to answer then goes to that
 * company, or that server. A key is never logged, and never sent anywhere but to its own provider. A provider is never sent the
 * phone's id or secret: those are for VibeOS's server alone (dictate-device.h). */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

typedef enum {
  DICTATE_API_OPENAI,           /* POST <url>/chat/completions, Authorization: Bearer <key> */
  DICTATE_API_CLAUDE,           /* POST <url>/messages, x-api-key: <key> (dictate-claude.h) */
} DictateApi;

/* what a model is told about thinking before it answers. Its thoughts count against the reply's tokens, which are few
 * (a spoken answer): a model that thinks at length in them says nothing */
typedef enum {
  DICTATE_THINKING_DEFAULT,     /* nothing: the model's own way */
  DICTATE_THINKING_OFF,         /* "thinking": {"type": "disabled"} */
  DICTATE_THINKING_LOW,         /* "reasoning_effort": "low", and more tokens: for a model that always thinks */
} DictateThinking;

typedef struct {
  const char *id;               /* "claude": provider= in vibe.conf */
  const char *name;             /* "Claude" */
  const char *company;          /* "Anthropic": who gets what Vibe reads */
  const char *url;              /* the API's base */
  const char *keys_at;          /* where the user makes a key, or NULL */
  const char *model;            /* the model when none is chosen, or NULL: one must be */
  DictateApi api;
  gboolean own;                 /* the user's own server: it has an address to set, and a key is optional */
  gboolean phone;               /* and it is this phone: no address to set, no key, no network */
} DictateProvider;

const DictateProvider *dictate_providers        (guint *n);
/* NULL for "vibeos", "" and anything unknown */
const DictateProvider *dictate_provider_by_id   (const char *id);
/* the one vibe.conf names, read now, or NULL: VibeOS's server */
const DictateProvider *dictate_provider_chosen  (void);
/* the provider whose API is at `url`, or NULL (VibeOS's server, or a model on the phone) */
const DictateProvider *dictate_provider_for_url (const char *url);
/* it can be chosen: all but the phone's own model, which must be installed */
gboolean               dictate_provider_offered (const DictateProvider *provider);
/* the phone's own model as its maker calls it ("LFM3 1.7B"), NULL where none is installed */
char                  *dictate_provider_phone_model (void);
/* its API's base: the provider's, vibe.conf's url for a server of the user's own, or VIBE_<ID>_URL in the environment
 * (the tests) */
char                  *dictate_provider_url     (const DictateProvider *provider);
/* the user's key for it, or NULL */
char                  *dictate_provider_key     (const DictateProvider *provider);
/* the model chosen for it, else the provider's default, else NULL */
char                  *dictate_provider_model   (const DictateProvider *provider);
/* which of the conversations a server of the user's own keeps ready is this phone's: "1" (as none was chosen) to
 * "8"; NULL for a company's, and for the phone's own model, which has this conversation alone. It goes with every
 * request, so that the phone comes back to the same one */
#define DICTATE_PROVIDER_SESSIONS 8
char                  *dictate_provider_session (const DictateProvider *provider);
/* has what it needs to be asked: a model, and a key unless it is the user's own server */
gboolean               dictate_provider_ready   (const DictateProvider *provider);
/* Vibe chats with it from the next question on; NULL: with VibeOS's server */
gboolean               dictate_provider_choose  (const DictateProvider *provider, GError **error);
/* its "key", "model", "url" or "session" kept; NULL or "" removes it */
gboolean               dictate_provider_set     (const DictateProvider *provider, const char *name,
                                                 const char *value, GError **error);
/* an address as a person types it on a phone, made an API's base, or NULL when it is none: "192.168.1.20" is
 * http://192.168.1.20:8000/v1 (ds4-server's own port), and "https://mac.example" is https://mac.example/v1 */
char                  *dictate_provider_clean_url (const char *typed);
/* what to tell `model` of this provider about thinking */
DictateThinking        dictate_provider_thinking (const DictateProvider *provider, const char *model);

G_END_DECLS
