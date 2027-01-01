/* dictate-npu: hearing and speaking on the phone's neural processor, through the service that owns it: an address on
 * the phone itself, in the usual protocol (POST audio/transcriptions, audio/speech). The Galaxy S10e has one
 * (npu/exynos9820).
 *
 * A model of its is a directory like any other's, in vibeos-dictate/models or voices/LANGUAGE (and brain, for the one
 * Vibe chats with), with npu.json in it, so that the lists, the choices and the automatic order of dictate-models.h
 * and dictate-voice-find.h hold for it too:
 *   { "url": "http://127.0.0.1:8000/v1",       where the service listens; DICTATE_NPU_CHIP_URL: on the chip's socket
 *     "title": "Parakeet TDT 0.6B v3", "licence": "CC BY 4.0",
 *     "voice": "ru", "voices": ["F", "M"],      a voice's: its name there, and who speaks
 *     "model": "lfm3-1.7b" }                     a chat model's: its name there
 * Only an address on the phone is taken: no such file can send the microphone anywhere else.
 *
 * The models of the phone's own chip that the service vibeos-npu runs (dictate-chip.h, which downloads them) need no
 * npu.json: they lie in vibeos-dictate/npu/ID, for every language they know, from the moment the service has put them
 * into the chip's form (dictate_npu_chip ()); their service is on the session's socket, not at an address, or on the
 * system's where only root may open the chip (dictate_npu_address ()).
 *
 * The service starts with the first request, which then takes some seconds, and ends when nobody asks for a while.
 * Every call blocks: they are for the engine's and the voice's own threads. */
#pragma once

#include <gio/gio.h>

G_BEGIN_DECLS

typedef struct {
  char *url;            /* without a slash at its end */
  char *title;          /* for the user, a name (not translated) */
  char *licence;        /* NULL: not said */
  char *voice;          /* a voice's name at the service, NULL for a recogniser */
  char *model;          /* a chat model's name at the service, NULL for the others */
  char **voices;        /* who speaks: "F", "M"; NULL for a recogniser */
} DictateNpu;

/* the service vibeos-npu's API, for libsoup: a name nobody resolves, since the session connects to its socket,
 * dictate_npu_address () ("remote-connectable"): $XDG_RUNTIME_DIR/vibeos-npu/api, else /run/vibeos-npu/api where that
 * one is there and the session's is not */
#define DICTATE_NPU_CHIP_URL "http://vibeos-npu/v1"
GSocketConnectable *dictate_npu_address (void);

/* the ids of the chip's models that hear and speak: their directories' names in vibeos-dictate/npu */
#define DICTATE_NPU_HEARING "fastconformer"
#define DICTATE_NPU_RUSSIAN "tiny-voca-ru"
#define DICTATE_NPU_ENGLISH "tiny-voca-en"
/* the id of the one that hears `language` (`voice`: speaks it), on the phone or not; NULL where there is none */
const char  *dictate_npu_chip_id (const char *language, gboolean voice);
/* its directory once it can be used, NULL before */
char        *dictate_npu_chip    (const char *language, gboolean voice);
/* the file in a chip's voice's directory that is there once it can be used: what dictate_voice_load () takes */
#define DICTATE_NPU_VOICE_FILE "voice.bin"

/* npu.json is in `dir`, or it is a model of the chip's that can be used */
gboolean     dictate_npu_in    (const char *dir);
/* what it says; NULL with `error` when it cannot be read, or names an address that is not the phone's own */
DictateNpu  *dictate_npu_read  (const char *dir, GError **error);
void         dictate_npu_free  (DictateNpu *self);

/* the service started, if it sleeps, without waiting for it: the connection, to be dropped later; NULL for none */
GIOStream   *dictate_npu_wake  (const DictateNpu *self);
/* the words of `n` samples (16 kHz, mono, -1..1), trimmed, "" for none; NULL with `error`. `language` (a code, or NULL):
 * what is spoken, for the chip's model, which knows many and writes with the letters of that one then. `quick`: the
 * sentence goes on, and this is its text so far; the chip takes twice the care with a whole one */
char        *dictate_npu_hear  (const DictateNpu *self, const char *language, gboolean quick, const float *samples,
                                guint n, GError **error);
/* the tokens `ids` (gint64) with their `stress` (gint64) spoken by `speaker`; the samples (24 kHz, -1..1) appended to
 * `out` (float); G_IO_ERROR_MESSAGE_TOO_LARGE when they are too many, or last too long, for one utterance */
gboolean     dictate_npu_speak (const DictateNpu *self, gint64 speaker, GArray *ids, GArray *stress, double speed,
                                GArray *out, GError **error);
#define DICTATE_NPU_VOICE_RATE 24000

G_DEFINE_AUTOPTR_CLEANUP_FUNC (DictateNpu, dictate_npu_free)

G_END_DECLS
