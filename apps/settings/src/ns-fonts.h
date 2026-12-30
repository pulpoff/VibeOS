/* Settings' fonts (Wallpaper and style, below Color): the families offered, and which of them can show the language
 * Settings is in. A face is offered only when one is installed with every letter of the language (fontconfig's
 * language coverage), so that its preview, written in the language's alphabet, is the face's own and never a
 * fallback's (vibeos-fonts-extra's decorative faces have a rule of their own: ns_fonts_extra). "System" is not a
 * family: Settings always offers it. */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

/* the families Settings offers, sans-serif then serif, NULL-terminated: the image's fonts fit for a phone's text */
extern const char *const ns_fonts[];

/* the name Settings shows for `family`: the family without fontconfig's " Variable" (Debian's Inter is "Inter
 * Variable", so that a static Inter beside it never stands in for it), "Inter" to the user */
char      *ns_font_label    (const char *family);
/* whether a face of `family` is installed with the letters of `lang` (a language as gettext names it: "ru",
 * "pt_BR"; fontconfig's other territory counts) */
gboolean   ns_font_covers   (const char *family, const char *lang);
/* of `families` (NULL-terminated), the ones ns_font_covers for `lang`, in their order */
GPtrArray *ns_font_choices  (const char *const *families, const char *lang);
/* the language Settings is shown in, as ns_font_covers takes it: the first of the session's languages, "en" for C */
char      *ns_font_language (void);

/* vibeos-fonts-extra's decorative families, offered after ns_fonts where installed, NULL-terminated: an optional
 * package from Software, whose faces have the Latin alphabet without its accented letters, so ns_font_covers takes
 * them by ns_font_covers_alphabet's rule */
extern const char *const ns_fonts_extra[];
/* whether a face of `family` is installed with every letter of `lang` but the Latin ones beyond A to Z (ä, ß, é, ł),
 * which the system's font then draws for it, letter by letter: a language written in Latin letters, so English,
 * German or Polish, never Russian, Ukrainian or Hebrew */
gboolean   ns_font_covers_alphabet (const char *family, const char *lang);

G_END_DECLS
