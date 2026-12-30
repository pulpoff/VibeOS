/* Settings' Extra fonts page (Wallpaper and style, Extra fonts): vibeos-fonts-extra's fonts, an optional package from
 * Software. The package holds none of them (their designers do not let others pass them on): the page lists them with
 * their designers and licences, opens each one's FontSpace page in the Browser for its user to download its zip, and
 * has the package's helper (vibeos-fonts-extra, which checks a zip against the sha256 sums VibeOS took) install a zip
 * that is in Downloads: as it arrives while the page is open, or on Install downloaded font. Remove takes a font
 * away. The fonts go to the user's own fonts (~/.local/share/fonts/vibeos-extra); Font offers them once installed. */
#pragma once

#include "ns-ui.h"

G_BEGIN_DECLS

/* whether vibeos-fonts-extra is installed (its helper is on the PATH) */
gboolean ns_fonts_extra_available (void);
void     ns_page_extra_fonts (GtkWidget *row, gpointer data);
/* `changed` runs with `widget` after the page installed or removed a font (fontconfig then has it, or no longer),
 * for as long as `widget` lives: the Font picker, built again */
void     ns_fonts_extra_watch (GtkWidget *widget, void (*changed) (GtkWidget *widget));

G_END_DECLS
