/* dictate-en: English for tiny-voca's English voice on the neural processor (dictate-npu.h): espeak-ng's American
 * phonemes (dictate-phonemes.h) as the voice's tokens. */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

/* the next utterance of `ipa` (espeak-ng's "en-us", multi-letter phonemes joined by '^', the clauses' marks in it):
 * its tokens with <bos> and <eos> in `ids`, 1 for a main stress and 2 for a second one in `stress` (both gint64,
 * emptied first), `*ipa` moved past it. An utterance is a sentence, or as much of one as `most` tokens hold, cut after
 * a clause's mark, else at a space. FALSE at the end */
gboolean           dictate_en_next    (const char **ipa, guint most, GArray *ids, GArray *stress);
/* the voice's symbols, in their ids' order (`n` of them) */
const char *const *dictate_en_symbols (guint *n);

G_END_DECLS
