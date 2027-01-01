/* dictate-chip-dialog: see dictate-chip-dialog.h. */
#include "dictate-chip-dialog.h"

#include <glib/gi18n.h>

#define LARGE 100000000         /* bytes: one to have over Wi-Fi */

static const char *
what_it_does (const char *id)
{
  if (g_str_equal (id, DICTATE_CHIP_WORDS))
    return _("Vibe's answers are then made on this phone by its own chip, even without the internet. What you say stays "
             "on the phone; only a web search or the weather asks the internet. The model is small: it is good at "
             "doing things on the phone and at short answers, and it knows less than VibeOS's.");
  if (g_str_equal (id, DICTATE_CHIP_EYES))
    return _("With it, Vibe on this phone looks at photos and answers questions about them.");
  if (g_str_equal (id, DICTATE_NPU_HEARING))
    /* TRANSLATORS: about a speech recognition model that runs on the phone's own chip; the languages are those of
     * VibeOS it knows */
    return _("Speech becomes text on the phone's own chip, with capitals and punctuation, without the internet. One "
             "model for German, English, Spanish, French, Italian, Russian and Ukrainian: it is there for each of them.");
  /* TRANSLATORS: about a voice that runs on the phone's own chip */
  return _("The voice runs on the phone's own chip, without the internet, and begins to speak at once.");
}

/* what the model is, where it comes from, and what can be done with it as it is */
VibeosDialog *
dictate_chip_dialog_new (const char *id)
{
  const DictatePack *pack = dictate_chip_pack (id);
  DictateChipState state = dictate_chip_get_state (dictate_chip_get_default (), id);
  g_autofree char *size = g_format_size (dictate_pack_size (pack)), *host = dictate_pack_host (pack);
  /* TRANSLATORS: a dialog's title; %s is a model's name (LFM3 1.7B) */
  g_autofree char *title = state == DICTATE_CHIP_ABSENT ? g_strdup_printf (C_("model", "Download %s?"), pack->title)
                                                        : g_strdup (pack->title);
  const char *what = what_it_does (id);
  /* TRANSLATORS: in the dialog about a model: its size, its licence, and where it comes from: 1.3 GB · LFM Open
   * License 1.0 … · from huggingface.co */
  g_autofree char *facts = g_strdup_printf (_("%s · %s · from %s"), size, dictate_chip_licence (id), host);
  g_autofree char *message = NULL;
  VibeosDialog *dialog = vibeos_dialog_new (title);

  if (state == DICTATE_CHIP_ABSENT && dictate_pack_size (pack) > LARGE)
    message = g_strdup_printf ("%s\n\n%s\n\n%s", what, _("Use Wi-Fi: it is large. You can go on using the phone while "
                                                         "it comes."), facts);
  else if (state == DICTATE_CHIP_READY && !dictate_chip_is_downloaded (id))
    /* (it came with the system: no size and no place it was downloaded from) */
    message = g_strdup_printf ("%s\n\n%s", what, dictate_chip_licence (id));
  else
    message = g_strdup_printf ("%s\n\n%s", what, facts);
  vibeos_dialog_set_message (dialog, message);
  if (state == DICTATE_CHIP_DOWNLOADING)
    {
      vibeos_dialog_add_button (dialog, _("Stop the download"), DICTATE_CHIP_RESPONSE_STOP);
      vibeos_dialog_add_button (dialog, _("Close"), VIBEOS_RESPONSE_CANCEL);
    }
  else if (state == DICTATE_CHIP_ABSENT)
    {
      vibeos_dialog_add_button (dialog, _("Cancel"), VIBEOS_RESPONSE_CANCEL);
      vibeos_dialog_add_button (dialog, _("Download"), VIBEOS_RESPONSE_OK);
    }
  else
    {
      if (dictate_chip_is_downloaded (id))
        vibeos_dialog_add_button (dialog, _("Remove"), DICTATE_CHIP_RESPONSE_REMOVE);
      vibeos_dialog_add_button (dialog, _("Close"), VIBEOS_RESPONSE_CANCEL);
    }
  g_object_set_data_full (G_OBJECT (dialog), "dictate-chip", g_strdup (id), g_free);
  return dialog;
}

const char *
dictate_chip_dialog_id (VibeosDialog *dialog)
{
  return g_object_get_data (G_OBJECT (dialog), "dictate-chip");
}

gboolean
dictate_chip_dialog_answer (VibeosDialog *dialog, int response, GError **error)
{
  DictateChip *chip = dictate_chip_get_default ();
  const char *id = dictate_chip_dialog_id (dialog);

  if (response == VIBEOS_RESPONSE_OK)
    dictate_chip_download (chip, id);
  else if (response == DICTATE_CHIP_RESPONSE_STOP)
    /* (nothing, if it is all there by now) */
    dictate_chip_cancel (chip, id);
  else if (response == DICTATE_CHIP_RESPONSE_REMOVE)
    return dictate_chip_remove (chip, id, error);
  return TRUE;
}
