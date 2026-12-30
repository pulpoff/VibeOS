/* vibeos-fonts-extra's decorative faces in Settings (ns-fonts.c: ns_fonts_extra, ns_font_covers_alphabet), on a
 * fontconfig of the test's own: VibeOS Roboto, and a stand-in for the decorative faces, VibeOS Test Latin
 * (tests/fonts-extra: Droid Sans Mono's basic Latin and capital Cyrillic, as the Fontry's JLS faces have them, with
 * no accented letter). The package's own faces cannot be in the repository (their designers do not allow it), so
 * none of them is installed here. Run by meson with FONTCONFIG_FILE naming the configuration it writes. */
#include "../src/ns-fonts.h"

#include <fontconfig/fontconfig.h>

/* a face with A to Z and no accents: offered in every language Settings is in with a Latin alphabet (its accented
 * letters drawn by the system's font), in none with another; and the strict rule does not take it at all */
static void
test_alphabet (void)
{
  static const char *const latin[] = { "en", "de", "es", "fr", "it", "nl", "pl", "pt_BR", "en_US", NULL };

  for (const char *const *l = latin; *l; l++)
    g_assert_true (ns_font_covers_alphabet ("VibeOS Test Latin", *l));
  /* capital Cyrillic letters only: not Russian's or Ukrainian's alphabet */
  g_assert_false (ns_font_covers_alphabet ("VibeOS Test Latin", "ru"));
  g_assert_false (ns_font_covers_alphabet ("VibeOS Test Latin", "uk"));
  g_assert_false (ns_font_covers_alphabet ("VibeOS Test Latin", "he"));
  /* a language fontconfig has no letters for ("qaa", for local use) */
  g_assert_false (ns_font_covers_alphabet ("VibeOS Test Latin", "qaa"));
  g_assert_false (ns_font_covers ("VibeOS Test Latin", "en"));
  g_assert_false (ns_font_covers ("VibeOS Test Latin", "de"));
  /* a face with every letter passes both rules */
  g_assert_true (ns_font_covers_alphabet ("VibeOS Roboto", "ru"));
  g_assert_true (ns_font_covers_alphabet ("VibeOS Roboto", "de"));
  g_assert_false (ns_font_covers_alphabet ("VibeOS Roboto", "he"));
  /* nor does a family that is not installed, or fontconfig's substitute for one */
  g_assert_false (ns_font_covers_alphabet ("No Such Font", "en"));
  g_assert_false (ns_font_covers_alphabet ("sans-serif", "en"));
}

/* the package's families, none of which is in the ordinary list; not installed here, so none is offered */
static void
test_extra (void)
{
  g_autoptr (GPtrArray) en = ns_font_choices (ns_fonts_extra, "en");
  guint n = g_strv_length ((char **) ns_fonts_extra);

  g_assert_cmpuint (n, ==, 5);
  for (guint i = 0; i < n; i++)
    {
      g_assert_false (g_strv_contains (ns_fonts, ns_fonts_extra[i]));
      g_assert_false (ns_font_covers (ns_fonts_extra[i], "en"));
    }
  g_assert_cmpuint (en->len, ==, 0);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_assert_nonnull (g_getenv ("FONTCONFIG_FILE"));
  g_assert_true (FcInit ());
  g_test_add_func ("/fonts-extra/alphabet", test_alphabet);
  g_test_add_func ("/fonts-extra/extra", test_extra);
  return g_test_run ();
}
