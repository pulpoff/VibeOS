/* tz_pick (tz-pick.c): the zone for a network's code and offset, at fixed times, with this machine's tzdata */
#include <string.h>

#include "tz-pick.h"

static TzDb *db;

/* 2026-01-15 12:00 UTC: winter in the north; 2026-07-15 12:00 UTC: summer */
#define JANUARY 1768478400
#define JULY    1784116800

typedef struct {
  const char *code;
  gboolean has_offset;
  int offset;
  int dst;                      /* -1: the network did not say */
  const char *current, *last_country;
  gint64 now;
  TzPick pick;
  const char *zone;             /* for KEEP and SET */
} Case;

static gboolean several;        /* the last check's several_offsets */

static void
check (const Case *c)
{
  TzInput in = {
    .operator_code = c->code, .has_offset = c->has_offset, .offset = c->offset, .has_dst = c->dst >= 0,
    .dst = c->dst > 0, .current = c->current, .last_country = c->last_country, .now = c->now,
  };
  TzResult r;
  tz_pick (db, &in, &r);
  if (r.pick != c->pick || g_strcmp0 (r.zone, c->zone))
    g_error ("%s offset %s%d current %s: got %d %s (%s), not %d %s", c->code ? c->code : "(none)",
             c->has_offset ? "" : "none ", c->offset, c->current ? c->current : "(none)", r.pick,
             r.zone ? r.zone : "(none)", r.why, c->pick, c->zone ? c->zone : "(none)");
  several = r.several_offsets;
  tz_result_clear (&r);
}

static void
test_single_zone (void)
{
  /* Israel's 425: one zone, with or without the network's offset */
  check (&(Case) { "42501", FALSE, 0, -1, "Europe/Berlin", NULL, JANUARY, TZ_PICK_SET, "Asia/Jerusalem" });
  check (&(Case) { "42503", TRUE, 120, 0, "Europe/Berlin", NULL, JANUARY, TZ_PICK_SET, "Asia/Jerusalem" });
  check (&(Case) { "42502", TRUE, 180, 1, "Europe/Berlin", NULL, JULY, TZ_PICK_SET, "Asia/Jerusalem" });
  check (&(Case) { "42501", FALSE, 0, -1, "Asia/Jerusalem", NULL, JANUARY, TZ_PICK_KEEP, "Asia/Jerusalem" });
  /* Germany's 262: Europe/Busingen too, which has Berlin's offset */
  check (&(Case) { "26202", FALSE, 0, -1, "Asia/Jerusalem", NULL, JANUARY, TZ_PICK_SET, "Europe/Berlin" });
  check (&(Case) { "26201", TRUE, 60, 0, "America/New_York", NULL, JANUARY, TZ_PICK_SET, "Europe/Berlin" });
  check (&(Case) { "26203", FALSE, 0, -1, "Europe/Busingen", NULL, JULY, TZ_PICK_KEEP, "Europe/Busingen" });
  /* with no zone known yet */
  check (&(Case) { "42501", FALSE, 0, -1, NULL, NULL, JANUARY, TZ_PICK_SET, "Asia/Jerusalem" });
  g_assert_false (several);
}

static void
test_offsets (void)
{
  /* the United States' 310 at -5 h in winter: America/New_York, the most used */
  check (&(Case) { "310260", TRUE, -300, -1, "Asia/Jerusalem", NULL, JANUARY, TZ_PICK_SET, "America/New_York" });
  check (&(Case) { "310260", TRUE, -300, 0, "Europe/Berlin", NULL, JANUARY, TZ_PICK_SET, "America/New_York" });
  /* a zone of the country with that offset stays */
  check (&(Case) { "310260", TRUE, -300, -1, "America/Detroit", NULL, JANUARY, TZ_PICK_KEEP, "America/Detroit" });
  g_assert_true (several);      /* checked again now and then: a drive to Chicago changes the network's offset */
  /* -8 h: Los Angeles; -7 h in summer: Los Angeles in daylight saving time, Phoenix without */
  check (&(Case) { "311480", TRUE, -480, -1, "America/New_York", NULL, JANUARY, TZ_PICK_SET, "America/Los_Angeles" });
  check (&(Case) { "310410", TRUE, -420, 1, "America/New_York", NULL, JULY, TZ_PICK_SET, "America/Los_Angeles" });
  check (&(Case) { "310410", TRUE, -420, 0, "America/New_York", NULL, JULY, TZ_PICK_SET, "America/Phoenix" });
  /* -6 h in summer: Denver (Chicago is at -5 h) */
  check (&(Case) { "310410", TRUE, -360, 1, "America/New_York", NULL, JULY, TZ_PICK_SET, "America/Denver" });
  /* Russia's 250 at +7 h: Krasnoyarsk, the most used of its +7 h zones */
  check (&(Case) { "25001", TRUE, 420, -1, "Europe/Moscow", NULL, JANUARY, TZ_PICK_SET, "Asia/Krasnoyarsk" });
  /* France's 340 is Guadeloupe and French Guiana: the offset tells them apart */
  check (&(Case) { "34001", TRUE, -180, -1, "Europe/Paris", NULL, JANUARY, TZ_PICK_SET, "America/Cayenne" });
  check (&(Case) { "34001", TRUE, -240, -1, "Europe/Paris", NULL, JANUARY, TZ_PICK_SET, "America/Guadeloupe" });
  g_assert_true (several);      /* Guadeloupe's and French Guiana's offsets differ */
  check (&(Case) { "26201", TRUE, 60, 0, "America/New_York", NULL, JANUARY, TZ_PICK_SET, "Europe/Berlin" });
  g_assert_false (several);
}

static void
test_country_only (void)
{
  /* the United States with no offset: its zones differ, so the zone stays */
  check (&(Case) { "310260", FALSE, 0, -1, "Europe/Berlin", NULL, JANUARY, TZ_PICK_AMBIGUOUS, NULL });
  /* but a zone of the country stays as it is */
  check (&(Case) { "310260", FALSE, 0, -1, "America/Chicago", NULL, JANUARY, TZ_PICK_KEEP, "America/Chicago" });
  /* a network's wrong offset (UTC from a misconfigured cell) is left out */
  check (&(Case) { "310260", TRUE, 0, -1, "Europe/Berlin", NULL, JANUARY, TZ_PICK_AMBIGUOUS, NULL });
  check (&(Case) { "42501", TRUE, 0, -1, "Europe/Berlin", NULL, JANUARY, TZ_PICK_SET, "Asia/Jerusalem" });
  /* Argentina's default is a strong one: Buenos Aires without an offset */
  check (&(Case) { "722310", FALSE, 0, -1, "Europe/Madrid", NULL, JANUARY, TZ_PICK_SET,
                   "America/Argentina/Buenos_Aires" });
  /* Guam's network on the United States' 310 */
  check (&(Case) { "310370", FALSE, 0, -1, "America/Los_Angeles", NULL, JANUARY, TZ_PICK_SET, "Pacific/Guam" });
  /* Ukraine: Kyiv and Simferopol differ in offset; with Kyiv's offset, Kyiv */
  check (&(Case) { "25501", FALSE, 0, -1, "Asia/Jerusalem", NULL, JANUARY, TZ_PICK_AMBIGUOUS, NULL });
  check (&(Case) { "25501", TRUE, 120, -1, "Asia/Jerusalem", NULL, JANUARY, TZ_PICK_SET, "Europe/Kyiv" });
}

static void
test_no_country (void)
{
  /* nothing: no change */
  check (&(Case) { NULL, FALSE, 0, -1, "Europe/Berlin", NULL, JANUARY, TZ_PICK_NONE, NULL });
  check (&(Case) { "", FALSE, 0, -1, "Europe/Berlin", NULL, JANUARY, TZ_PICK_NONE, NULL });
  check (&(Case) { "00101", FALSE, 0, -1, "Europe/Berlin", NULL, JANUARY, TZ_PICK_NONE, NULL });
  /* an offset alone: the zone stays if it has it */
  check (&(Case) { NULL, TRUE, 60, -1, "Europe/Berlin", NULL, JANUARY, TZ_PICK_KEEP, "Europe/Berlin" });
  /* otherwise a zone of its country with it: Spain at +0 h, the Canaries */
  check (&(Case) { NULL, TRUE, 0, -1, "Europe/Madrid", NULL, JANUARY, TZ_PICK_SET, "Atlantic/Canary" });
  /* or of the last network's country */
  check (&(Case) { NULL, TRUE, 120, -1, "Europe/Berlin", "il", JANUARY, TZ_PICK_SET, "Asia/Jerusalem" });
  /* never a zone of a country nothing points to */
  check (&(Case) { NULL, TRUE, 330, -1, "Europe/Berlin", NULL, JANUARY, TZ_PICK_NONE, NULL });
}

static void
test_tables (void)
{
  g_auto (GStrv) il = tz_mcc_countries ("425", "01");
  g_assert_cmpstrv (il, ((const char *[]) { "il", NULL }));
  g_auto (GStrv) gp = tz_mcc_countries ("340", NULL);
  g_assert_cmpstrv (gp, ((const char *[]) { "gp", "gf", NULL }));
  g_auto (GStrv) gu = tz_mcc_countries ("311", "780");
  g_assert_cmpstrv (gu, ((const char *[]) { "as", NULL }));
  g_assert_null (tz_mcc_countries ("999", "99"));
  g_assert_null (tz_mcc_countries ("42", NULL));
  g_assert_cmpstr (tz_db_zone_country (db, "Asia/Jerusalem"), ==, "il");
  int off;
  gboolean dst;
  g_assert_true (tz_zone_offset ("America/New_York", JANUARY, &off, &dst));
  g_assert_cmpint (off, ==, -300);
  g_assert_false (dst);
  g_assert_true (tz_zone_offset ("America/New_York", JULY, &off, &dst));
  g_assert_cmpint (off, ==, -240);
  g_assert_true (dst);
  g_assert_false (tz_zone_offset ("Nowhere/Atlantis", JANUARY, &off, NULL));
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_autoptr (GError) error = NULL;
  db = tz_db_new (NULL, &error);
  g_assert_no_error (error);
  g_test_add_func ("/timezone/tables", test_tables);
  g_test_add_func ("/timezone/single-zone", test_single_zone);
  g_test_add_func ("/timezone/offsets", test_offsets);
  g_test_add_func ("/timezone/country-only", test_country_only);
  g_test_add_func ("/timezone/no-country", test_no_country);
  int ret = g_test_run ();
  tz_db_free (db);
  return ret;
}
