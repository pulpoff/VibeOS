/* The network's time zone (tz-pick.h), from Android's own tables (tz-tables.h, timezone/tools/tz-tables.py) and
 * tzdata.
 *
 * The country is the registered network's: its mobile country code (MCC), or for the few networks that operate
 * outside the country of their MCC (Guam's on the United States' 310) the MCC and MNC. Roaming with mobile data off
 * changes nothing: the registration alone gives the network's code. Then, as Android's time zone detection does:
 *
 *  1. the network gave its time zone (NITZ, ModemManager's NetworkTimezone): the zone the phone is in is kept when it
 *     is the country's and has that offset now; otherwise the country's first zone with that offset, its zones in
 *     Android's order, the most used first (the United States at -5 h: America/New_York). Where the network also
 *     said whether daylight saving time is on, a zone that agrees comes first. An offset none of the country's zones
 *     has is a network's mistake (some send UTC) and is left out: then as 2;
 *  2. the country alone: the zone the phone is in is kept when it is the country's; otherwise a country whose zones
 *     all have one offset now gets its default zone (Israel's Asia/Jerusalem, Germany's Europe/Berlin), and so does
 *     one whose default Android counts as strong (Argentina's, New Zealand's). For any other (the United States,
 *     Russia, Brazil) the zone stays until the network says its offset (TZ_PICK_AMBIGUOUS);
 *  3. no country but the network's offset: the zone is kept when it has that offset; otherwise the zone of that
 *     offset in the country of the zone the phone is in, or else in the country of the last network. Never a zone
 *     of a country nothing points to: an offset alone says nothing of where the phone is. */
#include <string.h>

#include "tz-pick.h"
#include "tz-tables.h"

struct _TzDb {
  GHashTable *zone_country;     /* zone id -> country */
  GHashTable *country_zones;    /* country -> GPtrArray of zone ids, zone.tab's order */
};

TzDb *
tz_db_new (const char *zoneinfo, GError **error)
{
  if (!zoneinfo)
    zoneinfo = g_getenv ("TZDIR");
  if (!zoneinfo || !*zoneinfo)
    zoneinfo = "/usr/share/zoneinfo";
  g_autofree char *path = g_build_filename (zoneinfo, "zone.tab", NULL);
  g_autofree char *text = NULL;
  if (!g_file_get_contents (path, &text, NULL, error))
    return NULL;
  TzDb *db = g_new0 (TzDb, 1);
  db->zone_country = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, g_free);
  db->country_zones = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, (GDestroyNotify) g_ptr_array_unref);
  g_auto (GStrv) lines = g_strsplit (text, "\n", -1);
  for (guint i = 0; lines[i]; i++) {
    if (lines[i][0] == '#' || !lines[i][0])
      continue;
    g_auto (GStrv) f = g_strsplit (lines[i], "\t", 4);
    if (g_strv_length (f) < 3 || strlen (f[0]) != 2)
      continue;
    char *cc = g_ascii_strdown (f[0], -1);
    g_hash_table_replace (db->zone_country, g_strdup (f[2]), g_strdup (cc));
    GPtrArray *zones = g_hash_table_lookup (db->country_zones, cc);
    if (!zones) {
      zones = g_ptr_array_new_with_free_func (g_free);
      g_hash_table_insert (db->country_zones, g_strdup (cc), zones);
    }
    g_ptr_array_add (zones, g_strdup (f[2]));
    g_free (cc);
  }
  if (!g_hash_table_size (db->zone_country)) {
    g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "%s: no zones", path);
    tz_db_free (db);
    return NULL;
  }
  return db;
}

void
tz_db_free (TzDb *db)
{
  if (!db)
    return;
  g_hash_table_unref (db->zone_country);
  g_hash_table_unref (db->country_zones);
  g_free (db);
}

const char *
tz_db_zone_country (TzDb *db, const char *zone)
{
  return zone ? g_hash_table_lookup (db->zone_country, zone) : NULL;
}

char **
tz_mcc_countries (const char *mcc, const char *mnc)
{
  if (!mcc || strlen (mcc) != 3)
    return NULL;
  if (mnc && *mnc) {
    g_autofree char *code = g_strconcat (mcc, mnc, NULL);
    for (guint i = 0; i < G_N_ELEMENTS (tz_network_table); i++)
      if (!strcmp (tz_network_table[i].mccmnc, code)) {
        char **one = g_new0 (char *, 2);
        one[0] = g_strdup (tz_network_table[i].country);
        return one;
      }
  }
  for (guint i = 0; i < G_N_ELEMENTS (tz_mcc_table); i++)
    if (!strcmp (tz_mcc_table[i].mcc, mcc))
      return g_strsplit (tz_mcc_table[i].countries, " ", -1);
  return NULL;
}

gboolean
tz_zone_offset (const char *zone, gint64 when, int *minutes, gboolean *dst)
{
  if (!zone || !*zone)
    return FALSE;
  GTimeZone *tz = g_time_zone_new_identifier (zone);
  if (!tz)
    return FALSE;
  int i = g_time_zone_find_interval (tz, G_TIME_TYPE_UNIVERSAL, when);
  if (i >= 0) {
    if (minutes)
      *minutes = g_time_zone_get_offset (tz, i) / 60;
    if (dst)
      *dst = g_time_zone_is_dst (tz, i);
  }
  g_time_zone_unref (tz);
  return i >= 0;
}

/* the index of Android's entry for @cc in tz_country_table, or -1 */
static int
country_entry (const char *cc)
{
  for (guint i = 0; i < G_N_ELEMENTS (tz_country_table); i++)
    if (!strcmp (tz_country_table[i].country, cc))
      return i;
  return -1;
}

/* @cc's zones that tzdata has, the most used first: Android's, or for a country Android has none for (none today, a
 * newer tzdata's maybe) zone.tab's */
static GPtrArray *
country_zones (TzDb *db, const char *cc)
{
  GPtrArray *out = g_ptr_array_new_with_free_func (g_free);
  int e = country_entry (cc);
  if (e >= 0) {
    g_auto (GStrv) z = g_strsplit (tz_country_table[e].zones, " ", -1);
    for (guint i = 0; z[i]; i++)
      g_ptr_array_add (out, g_strdup (z[i]));
  } else {
    GPtrArray *tab = g_hash_table_lookup (db->country_zones, cc);
    for (guint i = 0; tab && i < tab->len; i++)
      g_ptr_array_add (out, g_strdup (tab->pdata[i]));
  }
  for (guint i = out->len; i-- > 0;)
    if (!tz_zone_offset (out->pdata[i], 0, NULL, NULL))
      g_ptr_array_remove_index (out, i);
  return out;
}

static gboolean
in_country (TzDb *db, const char *zone, const char *cc)
{
  if (!zone)
    return FALSE;
  if (!g_strcmp0 (tz_db_zone_country (db, zone), cc))
    return TRUE;
  int e = country_entry (cc);
  if (e < 0)
    return FALSE;
  g_auto (GStrv) z = g_strsplit (tz_country_table[e].zones, " ", -1);
  return g_strv_contains ((const char *const *) z, zone);
}

/* the zone the network's offset (and daylight saving time, where it said) points to among @zones, or NULL */
static const char *
by_offset (GPtrArray *zones, const TzInput *in)
{
  const char *first = NULL;
  for (guint i = 0; i < zones->len; i++) {
    int off;
    gboolean dst;
    if (!tz_zone_offset (zones->pdata[i], in->now, &off, &dst) || off != in->offset)
      continue;
    if (!in->has_dst || dst == in->dst)
      return zones->pdata[i];
    if (!first)
      first = zones->pdata[i];
  }
  return first;
}

/* whether @zones have more than one offset at @now */
static gboolean
offsets_differ (GPtrArray *zones, gint64 now)
{
  int first = 0;
  gboolean seen = FALSE;
  for (guint i = 0; i < zones->len; i++) {
    int off;
    if (!tz_zone_offset (zones->pdata[i], now, &off, NULL))
      continue;
    if (seen && off != first)
      return TRUE;
    first = off;
    seen = TRUE;
  }
  return FALSE;
}

static gboolean
fits_offset (const char *zone, const TzInput *in)
{
  int off;
  gboolean dst;
  return tz_zone_offset (zone, in->now, &off, &dst) && off == in->offset && (!in->has_dst || dst == in->dst);
}

static TzPick
result (TzResult *out, TzPick pick, const char *zone, const char *why)
{
  out->pick = pick;
  out->zone = g_strdup (zone);
  out->why = why;
  return pick;
}

void
tz_result_clear (TzResult *r)
{
  g_clear_pointer (&r->zone, g_free);
  g_clear_pointer (&r->country, g_free);
  r->pick = TZ_PICK_NONE;
  r->why = NULL;
}

TzPick
tz_pick (TzDb *db, const TzInput *in, TzResult *out)
{
  memset (out, 0, sizeof *out);
  const char *code = in->operator_code;
  g_auto (GStrv) countries = NULL;
  if (code && strlen (code) >= 5 && strspn (code, "0123456789") == strlen (code)) {
    char mcc[4] = { code[0], code[1], code[2], 0 };
    countries = tz_mcc_countries (mcc, code + 3);
  }
  const char *here = tz_db_zone_country (db, in->current);

  if (countries && countries[0]) {
    out->country = g_strdup (countries[0]);
    gboolean current_in = FALSE;
    g_autoptr (GPtrArray) all = g_ptr_array_new_with_free_func (g_free);
    for (guint c = 0; countries[c]; c++) {
      current_in = current_in || in_country (db, in->current, countries[c]);
      g_autoptr (GPtrArray) zones = country_zones (db, countries[c]);
      for (guint i = 0; i < zones->len; i++)
        g_ptr_array_add (all, g_strdup (zones->pdata[i]));
    }
    out->several_offsets = offsets_differ (all, in->now);

    /* 1. the network's offset */
    if (in->has_offset) {
      if (current_in && fits_offset (in->current, in))
        return result (out, TZ_PICK_KEEP, in->current, "the zone fits the network's country and offset");
      for (guint c = 0; countries[c]; c++) {
        g_autoptr (GPtrArray) zones = country_zones (db, countries[c]);
        const char *z = by_offset (zones, in);
        if (z) {
          g_free (out->country);
          out->country = g_strdup (countries[c]);
          return result (out, g_strcmp0 (z, in->current) ? TZ_PICK_SET : TZ_PICK_KEEP, z,
                         zones->len == 1 ? "the country's one zone" : "the network's country and offset");
        }
      }
    }

    /* 2. the country alone */
    if (current_in)
      return result (out, TZ_PICK_KEEP, in->current, "the zone is the network's country's");
    g_autoptr (GPtrArray) zones = country_zones (db, countries[0]);
    if (!zones->len)
      return result (out, TZ_PICK_NONE, NULL, "the network's country has no zone in tzdata");
    int e = country_entry (countries[0]);
    const char *def = e >= 0 ? tz_country_table[e].default_zone : zones->pdata[0];
    if (!tz_zone_offset (def, in->now, NULL, NULL))
      def = zones->pdata[0];
    if (!offsets_differ (zones, in->now))
      return result (out, TZ_PICK_SET, def, zones->len == 1 ? "the country's one zone" : "the country's one offset");
    if (e >= 0 && tz_country_table[e].boost)
      return result (out, TZ_PICK_SET, def, "the country's default zone");
    return result (out, TZ_PICK_AMBIGUOUS, NULL, "the country has zones of different offsets");
  }

  /* 3. the network's offset alone */
  if (in->has_offset) {
    if (fits_offset (in->current, in))
      return result (out, TZ_PICK_KEEP, in->current, "the zone fits the network's offset");
    const char *where[] = { here, in->last_country };
    for (guint w = 0; w < G_N_ELEMENTS (where); w++) {
      if (!where[w])
        continue;
      g_autoptr (GPtrArray) zones = country_zones (db, where[w]);
      const char *z = by_offset (zones, in);
      if (z) {
        out->country = g_strdup (where[w]);
        return result (out, TZ_PICK_SET, z, w == 0 ? "the network's offset in the zone's country"
                                                   : "the network's offset in the last network's country");
      }
    }
  }
  return result (out, TZ_PICK_NONE, NULL, "nothing from the network");
}
