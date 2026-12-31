/* dictate-npu: hearing and speaking on the phone's neural processor, through the service that owns it: an address on
 * the phone itself, in the usual protocol (POST audio/transcriptions, audio/speech). The Galaxy S10e has one (lfm/npu).
 *
 * A model of its is a directory like any other's, in vibeos-dictate/models or voices/LANGUAGE (and brain, for the one
 * Vibe chats with), with npu.json in it, so that the lists, the choices and the automatic order of dictate-models.h
 * and dictate-voice-find.h hold for it too:
 *   { "url": "http://127.0.0.1:8000/v1",       where the service listens
 *     "title": "Parakeet TDT 0.6B v3", "licence": "CC BY 4.0",
 *     "voice": "ru", "voices": ["F", "M"],      a voice's: its name there, and who speaks
 *     "model": "lfm3-1.7b" }                     a chat model's: its name there
 * Only an address on the phone is taken: no such file can send the microphone anywhere else.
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

/* npu.json is in `dir` */
gboolean     dictate_npu_in    (const char *dir);
/* what it says; NULL with `error` when it cannot be read, or names an address that is not the phone's own */
DictateNpu  *dictate_npu_read  (const char *dir, GError **error);
void         dictate_npu_free  (DictateNpu *self);

/* the service started, if it sleeps, without waiting for it: the connection, to be dropped later; NULL for none */
GIOStream   *dictate_npu_wake  (const DictateNpu *self);
/* the words of `n` samples (16 kHz, mono, -1..1), trimmed, "" for none; NULL with `error` */
char        *dictate_npu_hear  (const DictateNpu *self, const float *samples, guint n, GError **error);
/* the tokens `ids` (gint64) with their `stress` (gint64) spoken by `speaker`; the samples (24 kHz, -1..1) appended to
 * `out` (float); G_IO_ERROR_MESSAGE_TOO_LARGE when they are too many, or last too long, for one utterance */
gboolean     dictate_npu_speak (const DictateNpu *self, gint64 speaker, GArray *ids, GArray *stress, double speed,
                                GArray *out, GError **error);
#define DICTATE_NPU_VOICE_RATE 24000

G_DEFINE_AUTOPTR_CLEANUP_FUNC (DictateNpu, dictate_npu_free)

G_END_DECLS
