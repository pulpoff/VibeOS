/* Which fonts Settings offers in a language (ns-fonts.c), on a fontconfig of the test's own with the repository's
 * ten fonts: VibeOS Roboto (Latin, Cyrillic, Vietnamese), Droid Sans Mono (Latin, Cyrillic), Google Sans Flex as
 * fonts-vibeos-sansflex ships it (Latin, Vietnamese), Roboto Flex as fonts-vibeos-robotoflex does (Latin, Greek,
 * Cyrillic, Vietnamese), Selawik as fonts-vibeos-selawik does (Latin), Exo 2 (Latin,
 * Cyrillic, Vietnamese), Orbitron (Latin but Polish) and Audiowide (Latin) as fonts-vibeos-display does, none with
 * Hebrew, and Noto Sans Hebrew and Heebo (Hebrew, Latin) as fonts-vibeos-noto-hebrew and fonts-vibeos-heebo do; and
 * Debian's Inter and Pretendard where the
 * build machine has them (TEST_INTER, TEST_PRETENDARD). Run by meson with FONTCONFIG_FILE naming the configuration it
 * writes. */
#include "../src/ns-fonts.h"

#include <fontconfig/fontconfig.h>

static void
test_covers (void)
{
  g_assert_true (ns_font_covers ("VibeOS Roboto", "en"));
  g_assert_true (ns_font_covers ("VibeOS Roboto", "ru"));
  g_assert_true (ns_font_covers ("VibeOS Roboto", "uk"));
  g_assert_true (ns_font_covers ("VibeOS Roboto", "pl"));
  g_assert_false (ns_font_covers ("VibeOS Roboto", "he"));
  /* a language with its territory, as gettext names it */
  g_assert_true (ns_font_covers ("VibeOS Roboto", "pt_BR"));
  g_assert_true (ns_font_covers ("Droid Sans Mono", "de"));
  g_assert_false (ns_font_covers ("Droid Sans Mono", "vi"));
  /* Google Sans Flex: every language Settings is in with a Latin alphabet, none of the others */
  static const char *const latin[] = { "en", "de", "es", "fr", "it", "nl", "pl", NULL };
  for (const char *const *l = latin; *l; l++)
    g_assert_true (ns_font_covers ("Google Sans Flex", *l));
  g_assert_false (ns_font_covers ("Google Sans Flex", "ru"));
  g_assert_false (ns_font_covers ("Google Sans Flex", "uk"));
  g_assert_false (ns_font_covers ("Google Sans Flex", "he"));
  /* Roboto Flex: the Latin languages, Greek, Cyrillic and Vietnamese, no Hebrew */
  static const char *const flex[] = { "ru", "uk", "el", "vi", "pt_BR", NULL };
  for (const char *const *l = latin; *l; l++)
    g_assert_true (ns_font_covers ("Roboto Flex", *l));
  for (const char *const *l = flex; *l; l++)
    g_assert_true (ns_font_covers ("Roboto Flex", *l));
  g_assert_false (ns_font_covers ("Roboto Flex", "he"));
  /* Selawik: the Latin languages, nothing else */
  for (const char *const *l = latin; *l; l++)
    g_assert_true (ns_font_covers ("Selawik", *l));
  g_assert_false (ns_font_covers ("Selawik", "ru"));
  g_assert_false (ns_font_covers ("Selawik", "uk"));
  g_assert_false (ns_font_covers ("Selawik", "el"));
  g_assert_false (ns_font_covers ("Selawik", "vi"));
  g_assert_false (ns_font_covers ("Selawik", "he"));
  /* the display faces: Exo 2 with Cyrillic and Vietnamese, Orbitron without Polish's letters, Audiowide with them */
  for (const char *const *l = latin; *l; l++)
    {
      g_assert_true (ns_font_covers ("Exo 2", *l));
      g_assert_true (ns_font_covers ("Audiowide", *l));
      g_assert_true (ns_font_covers ("Orbitron", *l) == !g_str_equal (*l, "pl"));
    }
  g_assert_true (ns_font_covers ("Exo 2", "ru"));
  g_assert_true (ns_font_covers ("Exo 2", "uk"));
  g_assert_true (ns_font_covers ("Exo 2", "vi"));
  g_assert_false (ns_font_covers ("Exo 2", "el"));
  g_assert_false (ns_font_covers ("Exo 2", "he"));
  g_assert_false (ns_font_covers ("Orbitron", "ru"));
  g_assert_false (ns_font_covers ("Audiowide", "ru"));
  g_assert_false (ns_font_covers ("Audiowide", "he"));
  /* Noto Sans Hebrew: Hebrew, and the Latin languages beside it, no Cyrillic, Greek or Vietnamese */
  g_assert_true (ns_font_covers ("Noto Sans Hebrew", "he"));
  for (const char *const *l = latin; *l; l++)
    g_assert_true (ns_font_covers ("Noto Sans Hebrew", *l));
  g_assert_false (ns_font_covers ("Noto Sans Hebrew", "ru"));
  g_assert_false (ns_font_covers ("Noto Sans Hebrew", "el"));
  g_assert_false (ns_font_covers ("Noto Sans Hebrew", "vi"));
  /* Heebo: the same */
  g_assert_true (ns_font_covers ("Heebo", "he"));
  for (const char *const *l = latin; *l; l++)
    g_assert_true (ns_font_covers ("Heebo", *l));
  g_assert_false (ns_font_covers ("Heebo", "ru"));
  g_assert_false (ns_font_covers ("Heebo", "el"));
  g_assert_false (ns_font_covers ("Heebo", "vi"));
  /* a family that is not installed has no letters; nor does fontconfig's substitute for it count */
  g_assert_false (ns_font_covers ("No Such Font", "en"));
  g_assert_false (ns_font_covers ("sans-serif", "en"));
}

static void
assert_choices (const char *lang, const char *expected)
{
  static const char *const families[] = { "Droid Sans Mono", "No Such Font", "Google Sans Flex", "VibeOS Roboto",
                                           NULL };
  g_autoptr (GPtrArray) choices = ns_font_choices (families, lang);
  g_autoptr (GString) got = g_string_new (NULL);

  for (guint i = 0; i < choices->len; i++)
    g_string_append_printf (got, "%s%s", i ? ", " : "", (const char *) choices->pdata[i]);
  g_assert_cmpstr (got->str, ==, expected);
}

/* in order, and only the ones with the language's letters: none of these in Hebrew */
static void
test_choices (void)
{
  assert_choices ("en", "Droid Sans Mono, Google Sans Flex, VibeOS Roboto");
  assert_choices ("ru", "Droid Sans Mono, VibeOS Roboto");
  assert_choices ("vi", "Google Sans Flex, VibeOS Roboto");
  assert_choices ("he", "");
}

/* Debian's Inter, its variable face (fonts-inter-variable): "Inter Variable" to fontconfig, with Latin, Greek,
 * Cyrillic and Vietnamese and no Hebrew; a static "Inter" is another family, and is not here */
static void
test_inter (void)
{
  static const char *const langs[] = { "en", "de", "es", "fr", "it", "nl", "pl", "ru", "uk", "el", "vi", NULL };

  if (!TEST_INTER)
    {
      g_test_skip ("no fonts-inter-variable on this machine");
      return;
    }
  for (const char *const *l = langs; *l; l++)
    g_assert_true (ns_font_covers ("Inter Variable", *l));
  g_assert_false (ns_font_covers ("Inter Variable", "he"));
  g_assert_false (ns_font_covers ("Inter", "en"));
}

/* Debian's Pretendard: Latin, Greek, Cyrillic and Vietnamese to fontconfig (its Hangul is not all of fontconfig's
 * Korean), with a Latin drawn from Inter's, and a family of its own: neither is the other to fontconfig */
static void
test_pretendard (void)
{
  static const char *const langs[] = { "en", "de", "pl", "ru", "uk", "el", "vi", NULL };

  if (!TEST_PRETENDARD)
    {
      g_test_skip ("no fonts-pretendard on this machine");
      return;
    }
  for (const char *const *l = langs; *l; l++)
    g_assert_true (ns_font_covers ("Pretendard", *l));
  g_assert_false (ns_font_covers ("Pretendard", "he"));
  g_assert_false (ns_font_covers ("Pretendard Variable", "en"));
  if (!TEST_INTER)
    g_assert_false (ns_font_covers ("Inter Variable", "en"));
}

/* the name Settings shows: Inter without fontconfig's " Variable", the others as they are */
static void
test_label (void)
{
  g_autofree char *inter = ns_font_label ("Inter Variable");
  g_autofree char *sansflex = ns_font_label ("Google Sans Flex");
  g_autofree char *bare = ns_font_label (" Variable");

  g_assert_cmpstr (inter, ==, "Inter");
  g_assert_cmpstr (sansflex, ==, "Google Sans Flex");
  g_assert_cmpstr (bare, ==, " Variable");
}

static char *
joined (GPtrArray *choices)
{
  GString *s = g_string_new (NULL);

  for (guint i = 0; i < choices->len; i++)
    g_string_append_printf (s, "%s%s", i ? ", " : "", (const char *) choices->pdata[i]);
  return g_string_free (s, FALSE);
}

/* Settings' own list: Google Sans Flex first, offered in a Latin language and not in Russian or Hebrew, Roboto Flex
 * in both but Hebrew, then Inter and Pretendard where they are here, in Russian too, Selawik, Noto Sans Hebrew and Heebo in a Latin language, the Hebrew
 * two alone in Hebrew, and the display faces, Exo 2 in Russian too; of the image's other fonts, none is in this
 * fontconfig, so none is offered */
static void
test_offered (void)
{
  g_autoptr (GPtrArray) en = ns_font_choices (ns_fonts, "en");
  g_autoptr (GPtrArray) ru = ns_font_choices (ns_fonts, "ru");
  g_autoptr (GPtrArray) he = ns_font_choices (ns_fonts, "he");
  g_autofree char *en_s = joined (en), *ru_s = joined (ru), *he_s = joined (he);
  g_autoptr (GString) en_want = g_string_new ("Google Sans Flex, Roboto Flex");
  g_autoptr (GString) ru_want = g_string_new ("Roboto Flex");

  if (TEST_INTER)
    {
      g_string_append (en_want, ", Inter Variable");
      g_string_append (ru_want, ", Inter Variable");
    }
  if (TEST_PRETENDARD)
    {
      g_string_append (en_want, ", Pretendard");
      g_string_append (ru_want, ", Pretendard");
    }
  g_string_append (en_want, ", Selawik, Noto Sans Hebrew, Heebo, Exo 2, Orbitron, Audiowide");
  g_string_append (ru_want, ", Exo 2");
  g_assert_cmpstr (ns_fonts[0], ==, "Google Sans Flex");
  /* URW Bookman is not offered (owner, 2026-12-30), though fonts-urw-base35 installs it */
  g_assert_false (g_strv_contains ((const char *const *) ns_fonts, "URW Bookman"));
  g_assert_cmpstr (en_s, ==, en_want->str);
  g_assert_cmpstr (ru_s, ==, ru_want->str);
  g_assert_cmpstr (he_s, ==, "Noto Sans Hebrew, Heebo");
}

/* the session's first language, without its encoding; C is English */
static void
test_language (void)
{
  g_autofree char *uk = NULL, *c = NULL;

  g_setenv ("LANGUAGE", "uk_UA.UTF-8:en", TRUE);
  uk = ns_font_language ();
  g_assert_cmpstr (uk, ==, "uk_UA");
  g_setenv ("LANGUAGE", "C", TRUE);
  c = ns_font_language ();
  g_assert_cmpstr (c, ==, "en");
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_assert_nonnull (g_getenv ("FONTCONFIG_FILE"));
  g_assert_true (FcInit ());
  g_test_add_func ("/fonts/covers", test_covers);
  g_test_add_func ("/fonts/choices", test_choices);
  g_test_add_func ("/fonts/inter", test_inter);
  g_test_add_func ("/fonts/pretendard", test_pretendard);
  g_test_add_func ("/fonts/label", test_label);
  g_test_add_func ("/fonts/offered", test_offered);
  g_test_add_func ("/fonts/language", test_language);
  return g_test_run ();
}
