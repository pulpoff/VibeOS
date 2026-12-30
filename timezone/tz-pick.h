/* Which time zone the mobile network says the phone is in (tz-pick.c), as Android's "Use network-provided time zone"
 * decides it: the country from the registered network's mobile country code (MCC), and, where the country has zones
 * of different offsets, the one whose offset the network gives (NITZ). No D-Bus here: vibeos-timezone.c asks the
 * services and hands what they said to tz_pick(), which the tests call the same way. */
#pragma once

#include <glib.h>

/* tzdata's zone.tab: which country each zone is in, and each country's zones */
typedef struct _TzDb TzDb;

/* @zoneinfo: tzdata's directory, NULL for $TZDIR or /usr/share/zoneinfo */
TzDb *tz_db_new (const char *zoneinfo, GError **error);
void tz_db_free (TzDb *db);
G_DEFINE_AUTOPTR_CLEANUP_FUNC (TzDb, tz_db_free)

/* the country (ISO 3166, lower case) zone.tab puts @zone in, or NULL */
const char *tz_db_zone_country (TzDb *db, const char *zone);

/* the countries a network's MCC and MNC stand for, the default first (NULL-terminated, newly allocated), or NULL for
 * a code no country has (a test network's 001, 999) */
char **tz_mcc_countries (const char *mcc, const char *mnc);

/* @zone's offset from UTC at @when (Unix seconds), in minutes; FALSE for a zone tzdata does not have */
gboolean tz_zone_offset (const char *zone, gint64 when, int *minutes, gboolean *dst);

typedef struct {
  const char *operator_code;    /* the registered network's MCC and MNC ("42501"), or NULL */
  gboolean has_offset;          /* the network gave its time zone (NITZ): */
  int offset;                   /*   its offset from UTC in minutes, daylight saving time included */
  gboolean has_dst;             /*   and whether it said if daylight saving time is on */
  gboolean dst;
  const char *current;          /* the system's zone now, or NULL */
  const char *last_country;     /* the country of the last network that gave one, or NULL */
  gint64 now;                   /* Unix seconds */
} TzInput;

typedef enum {
  TZ_PICK_NONE,                 /* nothing to go by: keep the zone */
  TZ_PICK_KEEP,                 /* the zone the phone is in fits what the network says: keep it */
  TZ_PICK_SET,                  /* .zone is the network's */
  TZ_PICK_AMBIGUOUS,            /* the country has zones of different offsets and the network gave none that tells
                                 * them apart: keep the zone and ask again later */
} TzPick;

typedef struct {
  TzPick pick;
  char *zone;                   /* KEEP: the current zone; SET: the new one */
  char *country;                /* the network's country, when known */
  gboolean several_offsets;     /* its zones have different offsets now (the United States, Russia): the network's
                                 * offset may change with no other network, on a zone's line */
  const char *why;              /* a few words for the log */
} TzResult;

void tz_result_clear (TzResult *r);

TzPick tz_pick (TzDb *db, const TzInput *in, TzResult *out);
