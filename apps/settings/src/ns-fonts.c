/* Settings' fonts: see ns-fonts.h */
#include "ns-fonts.h"

#include <fontconfig/fontconfig.h>
#include <string.h>

/* Google Sans Flex where fonts-vibeos-sansflex is installed (the shell's own font), then what the image ships: Adwaita
 * Sans (GNOME's), DejaVu (fonts-dejavu-core), URW's base 35 (fonts-urw-base35: Nimbus Sans, URW Gothic, C059, P052,
 * URW Bookman) and Quicksand (fonts-quicksand). A font not installed is not offered. Left out: monospaced, script and
 * CJK faces, and the system's own VibeOS Roboto, which is "System". */
const char *const ns_fonts[] = { "Google Sans Flex", "Adwaita Sans", "DejaVu Sans", "Nimbus Sans", "URW Gothic",
                                 "Quicksand", "DejaVu Serif", "C059", "P052", "URW Bookman", NULL };

gboolean
ns_font_covers (const char *family, const char *lang)
{
  g_autofree char *code = g_strdup (lang);
  FcPattern *pattern;
  FcObjectSet *objects;
  FcFontSet *set;
  gboolean covers = FALSE;

  g_return_val_if_fail (family != NULL && lang != NULL, FALSE);
  if (g_strv_contains (ns_fonts_extra, family))
    return ns_font_covers_alphabet (family, lang);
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

/* vibeos-fonts-extra's (an optional package from Software that holds and downloads none of these faces, as VibeOS may
 * not pass them on: its user downloads each one's zip from its FontSpace page in the Browser, and Extra fonts installs
 * it), offered after the others where installed: The Fontry's JLS Data Gothic and JLS Space Gothic (the package's
 * fontconfig file gives their regular widths these names), Chequered Ink's Long Fox and Machine Gunk, and Darrell
 * Flood's Space Quest. Free for personal, non-commercial use only. */
const char *const ns_fonts_extra[] = { "JLS Data Gothic", "JLS Space Gothic", "Long Fox", "Machine Gunk", "Space Quest",
                                       NULL };

/* whether `chars` has some of `letters` and lacks none of them but Latin letters beyond A to Z (ä, ß, é, ł) */
static gboolean
lacks_only_latin (const FcCharSet *letters, const FcCharSet *chars)
{
  FcCharSet *missing = FcCharSetSubtract (letters, chars);
  FcChar32 map[FC_CHARSET_MAP_SIZE], next;
  gboolean ok = missing && FcCharSetIntersectCount (letters, chars) > 0;

  for (FcChar32 base = ok ? FcCharSetFirstPage (missing, map, &next) : FC_CHARSET_DONE; ok && base != FC_CHARSET_DONE;
       base = FcCharSetNextPage (missing, map, &next))
    for (int i = 0; ok && i < FC_CHARSET_MAP_SIZE; i++)
      for (int b = 0; ok && b < 32; b++)
        if (map[i] & (1U << b))
          {
            gunichar c = base + i * 32 + b;

            ok = c > 0x7f && g_unichar_get_script (c) == G_UNICODE_SCRIPT_LATIN;
          }
  if (missing)
    FcCharSetDestroy (missing);
  return ok;
}

gboolean
ns_font_covers_alphabet (const char *family, const char *lang)
{
  g_autofree char *code = g_strdup (lang);
  const FcCharSet *letters;
  FcPattern *pattern;
  FcObjectSet *objects;
  FcFontSet *set;
  gboolean covers = FALSE;

  g_return_val_if_fail (family != NULL && lang != NULL, FALSE);
  for (char *p = code; *p; p++)
    *p = *p == '_' ? '-' : g_ascii_tolower (*p);
  /* the language's letters, as fontconfig has them (its other territory's for "pt-br") */
  letters = FcLangGetCharSet ((const FcChar8 *) code);
  if (!letters)
    return FALSE;
  pattern = FcPatternBuild (NULL, FC_FAMILY, FcTypeString, (const FcChar8 *) family, (char *) NULL);
  objects = FcObjectSetBuild (FC_FAMILY, FC_CHARSET, (char *) NULL);
  set = FcFontList (NULL, pattern, objects);
  for (int i = 0; set && i < set->nfont && !covers; i++)
    {
      FcCharSet *chars = NULL;

      if (FcPatternGetCharSet (set->fonts[i], FC_CHARSET, 0, &chars) == FcResultMatch)
        covers = lacks_only_latin (letters, chars);
    }
  if (set)
    FcFontSetDestroy (set);
  FcObjectSetDestroy (objects);
  FcPatternDestroy (pattern);
  return covers;
}
