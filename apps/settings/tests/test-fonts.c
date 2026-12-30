/* Which fonts Settings offers in a language (ns-fonts.c), on a fontconfig of the test's own with the repository's
 * three fonts: VibeOS Roboto (Latin, Cyrillic, Vietnamese), Droid Sans Mono (Latin, Cyrillic) and Google Sans Flex as
 * fonts-vibeos-sansflex ships it (Latin, Vietnamese), none with Hebrew; and Debian's Inter where the build machine has
 * it (TEST_INTER). Run by meson with FONTCONFIG_FILE naming the configuration it writes. */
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

/* in order, and only the ones with the language's letters: none in Hebrew */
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

/* Settings' own list: Google Sans Flex first, offered in a Latin language and not in Russian or Hebrew, then Inter
 * where it is here, in Russian too; of the image's other fonts, none is in this fontconfig, so none is offered */
static void
test_offered (void)
{
  g_autoptr (GPtrArray) en = ns_font_choices (ns_fonts, "en");
  g_autoptr (GPtrArray) ru = ns_font_choices (ns_fonts, "ru");
  g_autoptr (GPtrArray) he = ns_font_choices (ns_fonts, "he");
  g_autofree char *en_s = joined (en), *ru_s = joined (ru), *he_s = joined (he);

  g_assert_cmpstr (ns_fonts[0], ==, "Google Sans Flex");
  g_assert_cmpstr (en_s, ==, TEST_INTER ? "Google Sans Flex, Inter Variable" : "Google Sans Flex");
  g_assert_cmpstr (ru_s, ==, TEST_INTER ? "Inter Variable" : "");
  g_assert_cmpstr (he_s, ==, "");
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
  g_test_add_func ("/fonts/label", test_label);
  g_test_add_func ("/fonts/offered", test_offered);
  g_test_add_func ("/fonts/language", test_language);
  return g_test_run ();
}
