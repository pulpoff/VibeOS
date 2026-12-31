/* dictate-chip-dialog: a model of the phone's own chip (dictate-chip.h) told about: what it does, its size, licence and
 * maker, and what can be done with it as it is: downloaded, its download stopped, removed. The chat page has it for
 * the model that answers and the one that sees, a language's Models page for those that hear and speak. */
#pragma once

#include "dictate-chip.h"

#include <vibeos.h>

G_BEGIN_DECLS

/* the dialog's answers besides VIBEOS_RESPONSE_OK (download it) and _CANCEL */
enum { DICTATE_CHIP_RESPONSE_STOP = 100, DICTATE_CHIP_RESPONSE_REMOVE };

/* not presented yet: whoever makes it answers "response", with dictate_chip_dialog_answer () for what is the same
 * everywhere */
VibeosDialog *dictate_chip_dialog_new    (const char *id);
const char   *dictate_chip_dialog_id     (VibeosDialog *dialog);
/* does what `response` asks for (the download goes on without the page); FALSE with `error` when it could not be
 * removed */
gboolean      dictate_chip_dialog_answer (VibeosDialog *dialog, int response, GError **error);

G_END_DECLS
