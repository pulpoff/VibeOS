/* Settings' fonts: see ns-fonts.h */
#include "ns-fonts.h"

#include <fontconfig/fontconfig.h>
#include <string.h>

/* Google Sans Flex where fonts-vibeos-sansflex is installed (the shell's own font), then what the image ships: Roboto
 * Flex (fonts-vibeos-robotoflex: the whole system in it, the shell too), Inter (fonts-inter-variable, its variable
 * face: "Inter Variable" to fontconfig), Pretendard (fonts-pretendard: Korean with a Latin drawn from Inter's, a family
 * of its own), Selawik (fonts-vibeos-selawik: Microsoft's, metric-compatible with Segoe UI), Noto Sans Hebrew
 * (fonts-vibeos-noto-hebrew: Hebrew and Latin; also the system's Hebrew beside any font, 56-vibeos-roboto.conf), Heebo
 * (fonts-vibeos-heebo: Hebrew and Latin), Adwaita Sans (GNOME's), DejaVu (fonts-dejavu-core), four of URW's base 35
 * (fonts-urw-base35: Nimbus Sans, URW Gothic, C059, P052), Quicksand (fonts-quicksand) and the display faces of
 * fonts-vibeos-display (Exo 2, Orbitron, Audiowide). A font not installed is not offered. Left out: monospaced, script
 * and CJK-only faces, the apps' VibeOS Roboto (Roboto Flex: "System" sets the apps in it and the shell in Google Sans
 * Flex, "Roboto Flex" both in it), and URW Bookman (owner, 2026-12-30), which fonts-urw-base35 still installs: a user
 * who picked it before keeps it, the page then shows no font checked, as it does for a font picked that lacks the
 * language's letters. */
const char *const ns_fonts[] = { "Google Sans Flex", "Roboto Flex", "Inter Variable", "Pretendard", "Selawik",
                                 "Noto Sans Hebrew", "Heebo", "Adwaita Sans", "DejaVu Sans", "Nimbus Sans",
                                 "URW Gothic", "Quicksand", "Exo 2", "Orbitron", "Audiowide", "DejaVu Serif", "C059",
                                 "P052", NULL };

char *
ns_font_label (const char *family)
{
  static const char suffix[] = " Variable";
  gsize length;

  g_return_val_if_fail (family != NULL, NULL);
  length = strlen (family);
  if (length > strlen (suffix) && g_str_has_suffix (family, suffix))
    return g_strndup (family, length - strlen (suffix));
  return g_strdup (family);
}

gboolean
ns_font_covers (const char *family, const char *lang)
{
  g_autofree char *code = g_strdup (lang);
  FcPattern *pattern;
  FcObjectSet *objects;
  FcFontSet *set;
  gboolean covers = FALSE;

  g_return_val_if_fail (family != NULL && lang != NULL, FALSE);
  /* fontconfig's languages: "pt-br", not "pt_BR" */
  for (char *p = code; *p; p++)
    *p = *p == '_' ? '-' : g_ascii_tolower (*p);
  pattern = FcPatternBuild (NULL, FC_FAMILY, FcTypeString, (const FcChar8 *) family, (char *) NULL);
  objects = FcObjectSetBuild (FC_FAMILY, FC_LANG, (char *) NULL);
  set = FcFontList (NULL, pattern, objects);
  for (int i = 0; set && i < set->nfont && !covers; i++)
    {
      FcLangSet *langs = NULL;

      if (FcPatternGetLangSet (set->fonts[i], FC_LANG, 0, &langs) == FcResultMatch)
        covers = FcLangSetHasLang (langs, (const FcChar8 *) code) != FcLangDifferentLang;
    }
  if (set)
    FcFontSetDestroy (set);
  FcObjectSetDestroy (objects);
  FcPatternDestroy (pattern);
  return covers;
}

GPtrArray *
ns_font_choices (const char *const *families, const char *lang)
{
  GPtrArray *choices = g_ptr_array_new ();

  for (const char *const *f = families; *f; f++)
    if (ns_font_covers (*f, lang))
      g_ptr_array_add (choices, (gpointer) *f);
  return choices;
}

char *
ns_font_language (void)
{
  const char *name = g_get_language_names ()[0];
  gsize length = strcspn (name, ".@");

  if (length == 0 || !strncmp (name, "C", length) || !strncmp (name, "POSIX", length))
    return g_strdup ("en");
  return g_strndup (name, length);
}
