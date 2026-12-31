/* vibe-photo: a photo to ask Vibe about: picked in the Gallery (its pick mode, vibeos.Gallery.Picker1), or just taken
 * with the Camera, which gives none back: once the user is back from it, the newest photo it saved is the one. */
#pragma once

#include <gtk/gtk.h>

G_BEGIN_DECLS

/* `jpeg`: the photo, upright and small enough for a question (to be freed), or NULL with what went wrong, for the
 * user. Not called when nothing was picked, nor once `anchor` has gone */
typedef void (*VibePhotoReady) (GBytes *jpeg, const char *error, gpointer data);

/* the menu next to `anchor`: Choose from Gallery, Take photo */
void    vibe_photo_ask   (GtkWidget *anchor, VibePhotoReady ready, gpointer data);
/* the picture at `path` made so; NULL with `error` */
GBytes *vibe_photo_small (const char *path, GError **error);

G_END_DECLS
