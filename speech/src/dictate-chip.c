/* dictate-chip: see dictate-chip.h. */
#include "dictate-chip.h"

#include <gio/gunixsocketaddress.h>
#include <glib/gi18n-lib.h>
#include <gtk/gtk.h>
#include <json-glib/json-glib.h>
#include <libsoup/soup.h>
#include <string.h>

#define ASK_TIMEOUT_S 10
#define LOOK_AGAIN_MS 1500      /* while the service prepares a model */

/* LiquidAI's LFM3 as they publish it, 4-bit files trained for that (QAD), and the small model that drafts its words
 * (DFlash2), each at one revision: LFM Open License v1.0. The sums are Hugging Face's (their LFS ids) */
#define LIQUID "https://huggingface.co/LiquidAI/"

static const DictateFile LFM3[] = {
  { "LFM3-1.7B-QAD-Q4_0.gguf", 1049615680, "43a7d09a0e9cba91b63eb7052488b9564569bddfd65754d2e426465e572a7452",
    LIQUID "LFM3-1.7B-GGUF/resolve/cd0c74c575b5c416f3011b5b4c298077f26ca8c2/LFM3-1.7B-QAD-Q4_0.gguf" },
  { "LFM3-1.7B-DFlash2-Q4_0.gguf", 231948000, "21f902addbb3c402f022a63fc2b06f94393eccc091de3c9da7f61451ddd63707",
    LIQUID "LFM3-1.7B-DFlash2-GGUF/resolve/d061c25fbbc1c516a1e0ff077e0195bf860d2277/LFM3-1.7B-DFlash2-Q4_0.gguf" },
  { NULL }
};
static const DictateFile LFM3_VL[] = {
  { "LFM3-VL-2B-QAD-Q4_0.gguf", 1049615648, "621c455376cb96a20891697deb9975c6fb47dd5ea98ed3ad1f3b7e8f24f0b1e6",
    LIQUID "LFM3-VL-2B-GGUF/resolve/1add221a5ea6c047fcf1eaaf2d247939d7cf8849/LFM3-VL-2B-QAD-Q4_0.gguf" },
  { "mmproj-LFM3-VL-2B-F16.gguf", 378996032, "1d8e6e58eefc093e09d6332f081516e1ddbd5b35cfca7f35463fb270db230b1e",
    LIQUID "LFM3-VL-2B-GGUF/resolve/1add221a5ea6c047fcf1eaaf2d247939d7cf8849/mmproj-LFM3-VL-2B-F16.gguf" },
  { "LFM3-VL-2B-DFlash2-Q4_0.gguf", 231948064, "f6df837d96a28440f252450cabc8ba9555300eb86f68231c75ffeac9c596feeb",
    LIQUID "LFM3-VL-2B-DFlash2-GGUF/resolve/029d22bdaef815fd6ec44e9a6b01521b947a1729/LFM3-VL-2B-DFlash2-Q4_0.gguf" },
  { NULL }
};

/* TRANSLATORS: a model's licence, in the dialog that downloads it */
#define LFM_LICENCE N_("LFM Open License 1.0: free, for companies with yearly revenue below 10 million US dollars")

/* (their kind is a speech model's: a directory of its own, moved into its place whole) */
static const DictatePack PACKS[] = {
  { "chip", DICTATE_PACK_MODEL, 0, "LFM3 1.7B", LFM_LICENCE, "https://huggingface.co", "npu/" DICTATE_CHIP_WORDS,
    NULL, LFM3, .number = 1 },
  { "chip", DICTATE_PACK_MODEL, 0, "LFM3-VL 2B", LFM_LICENCE, "https://huggingface.co", "npu/" DICTATE_CHIP_EYES,
    NULL, LFM3_VL, .number = 2 },
};
#define N_PACKS G_N_ELEMENTS (PACKS)

struct _DictateChip {
  GObject parent;
  gboolean here;
  DictateChipState states[N_PACKS];     /* as the service has them */
  gboolean wanted[N_PACKS];             /* its download goes on, or waits */
  DictateDownload *download;            /* the one going on: */
  guint coming;                         /* of this pack */
  gboolean asking, again;               /* the service is being asked; and once more after it */
  guint look;                           /* a source: asked again soon */
  GApplication *held;
  guint cookie;
};

enum { SIGNAL_CHANGED, SIGNAL_FAILED, N_SIGNALS };
static guint signals[N_SIGNALS];

G_DEFINE_FINAL_TYPE (DictateChip, dictate_chip, G_TYPE_OBJECT)

GSocketConnectable *
dictate_chip_address (void)
{
  g_autofree char *path = g_build_filename (g_get_user_runtime_dir (), "vibeos-npu", "api", NULL);

  return G_SOCKET_CONNECTABLE (g_unix_socket_address_new (path));
}

static const char *
id_at (guint i)
{
  return PACKS[i].place + strlen ("npu/");
}

/* -1: no such model */
static int
index_of (const char *id)
{
  for (guint i = 0; id && i < N_PACKS; i++)
    if (g_str_equal (id_at (i), id))
      return i;
  return -1;
}

const DictatePack *
dictate_chip_pack (const char *id)
{
  int i = index_of (id);

  return i < 0 ? NULL : &PACKS[i];
}

const char *
dictate_chip_licence (const char *id)
{
  const DictatePack *pack = dictate_chip_pack (id);

  return pack ? _(pack->licence) : NULL;
}

static void
changed (DictateChip *self)
{
  g_signal_emit (self, signals[SIGNAL_CHANGED], 0);
}

/* ---------------- the service ---------------- */

/* {"chip": "DSP", "data": [{"id": "lfm3", "state": "ready"}, …]}: whether there is a chip, and the states */
static gboolean
read_answer (GBytes *bytes, DictateChipState *states)
{
  static const struct { const char *name; DictateChipState state; } NAMES[] = {
    { "absent", DICTATE_CHIP_ABSENT }, { "waiting", DICTATE_CHIP_PREPARING }, { "preparing", DICTATE_CHIP_PREPARING },
    { "ready", DICTATE_CHIP_READY }, { "failed", DICTATE_CHIP_FAILED },
  };
  g_autoptr (JsonParser) parser = json_parser_new ();
  JsonNode *root;
  JsonObject *o;
  JsonArray *data;

  if (!json_parser_load_from_data (parser, g_bytes_get_data (bytes, NULL), g_bytes_get_size (bytes), NULL))
    return FALSE;
  root = json_parser_get_root (parser);
  o = root && JSON_NODE_HOLDS_OBJECT (root) ? json_node_get_object (root) : NULL;
  if (!o || !*json_object_get_string_member_with_default (o, "chip", "") || !json_object_has_member (o, "data")
      || !JSON_NODE_HOLDS_ARRAY (json_object_get_member (o, "data")))
    return FALSE;
  data = json_object_get_array_member (o, "data");
  for (guint k = 0; k < json_array_get_length (data); k++)
    {
      JsonNode *node = json_array_get_element (data, k);
      JsonObject *model = JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
      int i = model ? index_of (json_object_get_string_member_with_default (model, "id", NULL)) : -1;
      const char *state = model ? json_object_get_string_member_with_default (model, "state", "") : "";

      for (guint n = 0; i >= 0 && n < G_N_ELEMENTS (NAMES); n++)
        if (g_str_equal (NAMES[n].name, state))
          states[i] = NAMES[n].state;
    }
  return TRUE;
}

static gboolean
on_look_again (gpointer data)
{
  DictateChip *self = data;

  self->look = 0;
  dictate_chip_refresh (self);
  return G_SOURCE_REMOVE;
}

static void
on_answered (GObject *source, GAsyncResult *result, gpointer data)
{
  g_autoptr (DictateChip) self = data;
  g_autoptr (GError) error = NULL;
  g_autoptr (GBytes) bytes = soup_session_send_and_read_finish (SOUP_SESSION (source), result, &error);
  DictateChipState states[N_PACKS] = { 0 };
  gboolean preparing = FALSE;

  self->asking = FALSE;
  /* (no socket: a phone without the package, or without the chip) */
  self->here = bytes && read_answer (bytes, states);
  if (!self->here)
    g_debug ("chip: %s", error ? error->message : "none this phone's service knows");
  for (guint i = 0; i < N_PACKS; i++)
    {
      self->states[i] = self->here ? states[i] : DICTATE_CHIP_UNKNOWN;
      preparing |= self->states[i] == DICTATE_CHIP_PREPARING;
    }
  changed (self);
  if (self->again)
    dictate_chip_refresh (self);
  else if (preparing && !self->look)
    self->look = g_timeout_add (LOOK_AGAIN_MS, on_look_again, self);
}

static void
ask (DictateChip *self, const char *url)
{
  g_autoptr (SoupSession) session = NULL;
  g_autoptr (SoupMessage) msg = NULL;
  g_autoptr (GSocketConnectable) address = NULL;

  self->again = self->asking;
  if (self->asking)
    return;
  self->asking = TRUE;
  address = dictate_chip_address ();
  session = soup_session_new_with_options ("remote-connectable", address, "timeout", ASK_TIMEOUT_S, NULL);
  msg = soup_message_new (SOUP_METHOD_GET, url);
  soup_session_send_and_read_async (session, msg, G_PRIORITY_DEFAULT, NULL, on_answered, g_object_ref (self));
}

void
dictate_chip_refresh (DictateChip *self)
{
  ask (self, DICTATE_CHIP_URL "/models");
}

void
dictate_chip_retry (DictateChip *self)
{
  ask (self, DICTATE_CHIP_URL "/models?again");
}

gboolean
dictate_chip_is_here (DictateChip *self)
{
  return self->here;
}

/* ---------------- the downloads ---------------- */

/* the app stays, and the phone awake, while there is something to come */
static void
hold (DictateChip *self, gboolean on)
{
  GApplication *app = g_application_get_default ();

  if (on && !self->held && app)
    {
      self->held = g_object_ref (app);
      g_application_hold (app);
      if (GTK_IS_APPLICATION (app))
        self->cookie = gtk_application_inhibit (GTK_APPLICATION (app), NULL, GTK_APPLICATION_INHIBIT_SUSPEND,
                                                _("A model is being downloaded"));
    }
  else if (!on && self->held)
    {
      if (self->cookie)
        gtk_application_uninhibit (GTK_APPLICATION (self->held), self->cookie);
      self->cookie = 0;
      g_application_release (self->held);
      g_clear_object (&self->held);
    }
}

static void next_download (DictateChip *self);

static void
on_progress (DictateDownload *download, DictateChip *self)
{
  changed (self);
}

static void
on_finished (DictateDownload *download, DictateChip *self)
{
  guint i = self->coming;
  DictateDownloadState state = dictate_download_get_state (download);
  g_autofree char *why = g_strdup (dictate_download_get_error (download));

  self->wanted[i] = FALSE;
  g_signal_handlers_disconnect_by_data (download, self);
  g_clear_object (&self->download);
  if (state == DICTATE_DOWNLOAD_DONE)
    {
      /* asked for its list, the service sees them and begins */
      self->states[i] = DICTATE_CHIP_PREPARING;
      dictate_chip_refresh (self);
    }
  next_download (self);
  changed (self);
  if (state == DICTATE_DOWNLOAD_FAILED)
    g_signal_emit (self, signals[SIGNAL_FAILED], 0, id_at (i), why);
}

static void
next_download (DictateChip *self)
{
  const DictatePack *pack;

  if (self->download)
    return;
  for (self->coming = 0; self->coming < N_PACKS && !self->wanted[self->coming]; self->coming++)
    ;
  hold (self, self->coming < N_PACKS);
  if (self->coming == N_PACKS)
    return;
  pack = &PACKS[self->coming];
  self->download = dictate_download_new (&pack, 1);
  g_signal_connect (self->download, "progress", G_CALLBACK (on_progress), self);
  g_signal_connect (self->download, "finished", G_CALLBACK (on_finished), self);
  dictate_download_start (self->download);
}

void
dictate_chip_download (DictateChip *self, const char *id)
{
  int i = index_of (id);

  g_return_if_fail (i >= 0);
  if (self->wanted[i] || self->states[i] == DICTATE_CHIP_READY || self->states[i] == DICTATE_CHIP_PREPARING)
    return;
  self->wanted[i] = TRUE;
  next_download (self);
  changed (self);
}

void
dictate_chip_cancel (DictateChip *self, const char *id)
{
  int i = index_of (id);

  if (i < 0 || !self->wanted[i])
    return;
  /* (its end is told by "finished") */
  if (self->download && self->coming == (guint) i)
    dictate_download_cancel (self->download);
  else
    self->wanted[i] = FALSE;
  changed (self);
}

gboolean
dictate_chip_remove (DictateChip *self, const char *id, GError **error)
{
  int i = index_of (id);
  gboolean removed = i >= 0 && dictate_download_remove_pack (&PACKS[i], error);

  dictate_chip_refresh (self);
  return removed;
}

DictateChipState
dictate_chip_get_state (DictateChip *self, const char *id)
{
  int i = index_of (id);

  return i < 0 ? DICTATE_CHIP_UNKNOWN : self->wanted[i] ? DICTATE_CHIP_DOWNLOADING : self->states[i];
}

char *
dictate_chip_describe (DictateChip *self, const char *id)
{
  int i = index_of (id);
  g_autofree char *size = i < 0 ? NULL : g_format_size (dictate_pack_size (&PACKS[i]));

  switch (dictate_chip_get_state (self, id))
    {
    case DICTATE_CHIP_ABSENT:
      /* TRANSLATORS: a model that is not on the phone yet; %s is a size: 1.3 GB */
      return g_strdup_printf (_("%s to download"), size);
    case DICTATE_CHIP_DOWNLOADING:
      if (self->download && self->coming == (guint) i)
        {
          g_autofree char *got = g_format_size (dictate_download_get_received (self->download));

          if (dictate_download_get_state (self->download) == DICTATE_DOWNLOAD_FETCHING)
            /* TRANSLATORS: two sizes: Downloading: 412 MB of 1.3 GB */
            return g_strdup_printf (_("Downloading: %s of %s"), got, size);
          return g_strdup (_("Installing…"));
        }
      /* TRANSLATORS: a model whose download has not begun, since another's goes on */
      return g_strdup (_("Waits for the other download"));
    case DICTATE_CHIP_PREPARING:
      /* TRANSLATORS: a model just downloaded is put into the form the phone's chip needs */
      return g_strdup (_("Getting ready, about a minute…"));
    case DICTATE_CHIP_READY:
      return g_strdup (_("On the phone"));
    case DICTATE_CHIP_FAILED:
      return g_strdup (_("It could not be made ready. Tap to try again"));
    case DICTATE_CHIP_UNKNOWN:
    default:
      return g_strdup (_("Not available on this phone"));
    }
}

/* ---------------- the object ---------------- */

DictateChip *
dictate_chip_get_default (void)
{
  static DictateChip *chip;

  if (!chip)
    chip = g_object_new (DICTATE_TYPE_CHIP, NULL);
  return chip;
}

static void
dictate_chip_finalize (GObject *object)
{
  DictateChip *self = DICTATE_CHIP (object);

  g_clear_handle_id (&self->look, g_source_remove);
  if (self->download)
    g_signal_handlers_disconnect_by_data (self->download, self);
  g_clear_object (&self->download);
  hold (self, FALSE);
  G_OBJECT_CLASS (dictate_chip_parent_class)->finalize (object);
}

static void
dictate_chip_class_init (DictateChipClass *klass)
{
  G_OBJECT_CLASS (klass)->finalize = dictate_chip_finalize;
  signals[SIGNAL_CHANGED] = g_signal_new ("changed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL,
                                          NULL, G_TYPE_NONE, 0);
  signals[SIGNAL_FAILED] = g_signal_new ("failed", G_TYPE_FROM_CLASS (klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL,
                                         NULL, G_TYPE_NONE, 2, G_TYPE_STRING, G_TYPE_STRING);
}

static void
dictate_chip_init (DictateChip *self)
{
}
