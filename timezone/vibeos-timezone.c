/* vibeos-timezone: the phone's time zone from the mobile network, as Android's "Use network-provided time zone".
 *
 * While Settings' Automatic time zone is on (GNOME's org.gnome.desktop.datetime automatic-timezone), the zone follows
 * the network the modem is registered on: its country from the mobile country code (Modem3gpp's OperatorCode), and
 * where the country has zones of different offsets the one whose offset the network sends (NITZ: Modem.Time's
 * NetworkTimezone, and GetNetworkTime). tz-pick.c decides; this asks ModemManager and timedated, sets the zone with
 * timedated's SetTimezone and says so in a notification ("Time zone changed to Jerusalem"), as Android does. Roaming
 * with mobile data off is the same: the registration alone gives both.
 *
 * It runs from every boot (the systemd user unit) and only acts when something says the network changed: a modem
 * appears, registers or registers elsewhere, or sends its time zone, and when the switch is turned on. A modem that
 * is gone or not registered changes nothing, so the last good zone stays through a flight, a tunnel or airplane mode.
 * Idle it costs nothing: the bus hands it only the Modem3gpp and Time properties (the signals' arg0), never the signal
 * quality, and it has no timer of its own but a few checks again after a network that left the zone open and, in a
 * country of several offsets (the United States, Russia), one an hour, as a drive over a zone's line changes the
 * network's offset with no new registration.
 *
 * Location is not used: VibeOS's GeoClue has the phone's own GNSS only, which GeoClue starts for no city-level
 * request, and the GNSS is not turned on for the clock. GNOME's location-based detector (gsd-datetime) is skipped on
 * VibeOS's images (session/systemd-user/org.gnome.SettingsDaemon.Datetime.service.d), so it neither switches the zone
 * too nor sends the position to an online geocoder; its "automatic-timezone" key is this one's switch.
 *
 * What it found is kept in vibeos.Timezone (network-zone, network-country) for Settings, which says "From the mobile
 * network" while the system's zone is network-zone. Nothing it logs identifies the phone or its SIM: the network's
 * code (MCC and MNC) and the zone only.
 *
 * Setting the zone needs no password: 50-vibeos-timezone.rules lets the active local session do it (auth/data). */
#include <locale.h>
#include <stdlib.h>
#include <string.h>

#include <gio/gio.h>
#include <glib/gi18n.h>

#include "tz-pick.h"

#define MM_NAME         "org.freedesktop.ModemManager1"
#define MM_PATH         "/org/freedesktop/ModemManager1"
#define MM_3GPP         MM_NAME ".Modem.Modem3gpp"
#define MM_TIME         MM_NAME ".Modem.Time"
#define TD_NAME         "org.freedesktop.timedate1"
#define TD_PATH         "/org/freedesktop/timedate1"
#define NOTIFY_NAME     "org.freedesktop.Notifications"
#define NOTIFY_PATH     "/org/freedesktop/Notifications"
#define SETTLE_MS       1500    /* a registration comes with its operator code and time zone a moment apart */

/* Modem3gpp's RegistrationState values that are a registration: home, roaming, SMS only, CSFB not preferred */
static const guint registered_states[] = { 1, 5, 6, 7, 9, 10 };
/* the checks again after a network that left the zone open (a country of several offsets, no NITZ yet), seconds */
static const guint retry_seconds[] = { 30, 120, 600 };
/* in a country of several offsets, the network's asked for again this often (ModemManager reads it at a registration
 * only, and a drive over a zone's line is none): one request to the modem an hour, in such a country alone */
#define RECHECK_SECONDS 3600

typedef enum {
  ASK_IF_STALE,                 /* ask the modem for the network's offset if what ModemManager has may be old */
  ASK_ALWAYS,                   /* ask it anyway: a check again */
} Ask;

typedef struct {
  gboolean has_3gpp, has_time;
  guint registration;
  char *operator_code;
  gboolean has_offset, has_dst;
  int offset, dst_offset;
  /* the offset is the network's it is on: ModemManager keeps the NetworkTimezone of the network before until it has
   * read the new one's, so a network of another country makes it doubtful until the modem says it again */
  gboolean offset_current;
  char mcc[4];                  /* the country code of the last network it had a code for, through unregistered ones */
} Modem;

typedef struct {
  GMainLoop *loop;
  TzDb *db;
  GSettings *datetime;          /* org.gnome.desktop.datetime: automatic-timezone */
  GSettings *state;             /* vibeos.Timezone, or NULL without its schema */
  GDBusConnection *system, *session;
  GHashTable *modems;           /* object path -> Modem */
  guint settle_id, retry_id, retries, recheck_id;
  guint notification;           /* the last one sent, replaced by the next */
  char *mcc;                    /* the country code of the network last decided for */
} Daemon;

static guint settle_ms = SETTLE_MS;
static guint recheck_ms;        /* the tests' own, else RECHECK_SECONDS */

static void
modem_free (Modem *m)
{
  g_free (m->operator_code);
  g_free (m);
}

static Modem *
modem_get (Daemon *d, const char *path)
{
  Modem *m = g_hash_table_lookup (d->modems, path);
  if (!m) {
    m = g_new0 (Modem, 1);
    g_hash_table_insert (d->modems, g_strdup (path), m);
  }
  return m;
}

static void evaluate (Daemon *d, Ask ask);

static gboolean
settled (gpointer data)
{
  Daemon *d = data;
  d->settle_id = 0;
  evaluate (d, ASK_IF_STALE);
  return G_SOURCE_REMOVE;
}

/* something changed: decide once things have settled */
static void
schedule (Daemon *d)
{
  if (d->settle_id)
    g_source_remove (d->settle_id);
  d->settle_id = g_timeout_add (settle_ms, settled, d);
}

static gboolean
retry (gpointer data)
{
  Daemon *d = data;
  d->retry_id = 0;
  evaluate (d, ASK_ALWAYS);
  return G_SOURCE_REMOVE;
}

static gboolean
recheck (gpointer data)
{
  Daemon *d = data;
  d->recheck_id = 0;
  evaluate (d, ASK_ALWAYS);
  return G_SOURCE_REMOVE;
}

/* @on: the country has several offsets: the network's again in an hour; else no check again */
static void
recheck_set (Daemon *d, gboolean on)
{
  g_clear_handle_id (&d->recheck_id, g_source_remove);
  if (on)
    d->recheck_id = recheck_ms ? g_timeout_add (recheck_ms, recheck, d)
                               : g_timeout_add_seconds (RECHECK_SECONDS, recheck, d);
}

static void
retry_cancel (Daemon *d)
{
  g_clear_handle_id (&d->retry_id, g_source_remove);
  d->retries = 0;
}

/* --- ModemManager's modems */

/* @props: an a{sv} of @iface's properties, all or the ones that changed. TRUE if one that matters changed */
static gboolean
modem_update (Daemon *d, const char *path, const char *iface, GVariant *props)
{
  gboolean changed = FALSE;
  Modem *m = modem_get (d, path);
  if (!g_strcmp0 (iface, MM_3GPP)) {
    changed = !m->has_3gpp;
    m->has_3gpp = TRUE;
    guint reg;
    const char *code;
    if (g_variant_lookup (props, "RegistrationState", "u", &reg)) {
      changed = changed || reg != m->registration;
      m->registration = reg;
    }
    if (g_variant_lookup (props, "OperatorCode", "&s", &code)) {
      changed = changed || g_strcmp0 (code, m->operator_code);
      if (strlen (code) >= 3) {
        if (m->mcc[0] && strncmp (code, m->mcc, 3))
          m->offset_current = FALSE;
        memcpy (m->mcc, code, 3);
      }
      g_free (m->operator_code);
      m->operator_code = g_strdup (code);
    }
  } else if (!g_strcmp0 (iface, MM_TIME)) {
    changed = !m->has_time;
    m->has_time = TRUE;
    g_autoptr (GVariant) tz = g_variant_lookup_value (props, "NetworkTimezone", G_VARIANT_TYPE_VARDICT);
    if (tz) {
      int offset, dst;
      gboolean has_offset = g_variant_lookup (tz, "offset", "i", &offset);
      gboolean has_dst = g_variant_lookup (tz, "dst-offset", "i", &dst);
      m->has_offset = has_offset;
      m->offset = has_offset ? offset : 0;
      m->has_dst = has_dst;
      m->dst_offset = has_dst ? dst : 0;
      /* the modem read the network's time zone: the one of the network it is on (and at this service's start, or
       * a modem's coming, the one it has) */
      m->offset_current = has_offset;
      changed = TRUE;
    }
  }
  return changed;
}

static void
modem_add (Daemon *d, const char *path, GVariant *ifaces)
{
  GVariantIter it;
  const char *iface;
  GVariant *props;
  g_variant_iter_init (&it, ifaces);
  while (g_variant_iter_next (&it, "{&s@a{sv}}", &iface, &props)) {
    modem_update (d, path, iface, props);
    g_variant_unref (props);
  }
}

static void
interfaces_added (GDBusConnection *c, const char *sender, const char *path, const char *iface, const char *signal,
                  GVariant *params, gpointer data)
{
  Daemon *d = data;
  const char *object;
  g_autoptr (GVariant) ifaces = NULL;
  g_variant_get (params, "(&o@a{sa{sv}})", &object, &ifaces);
  if (g_str_has_prefix (object, MM_PATH "/Modem/")) {
    modem_add (d, object, ifaces);
    schedule (d);
  }
}

static void
interfaces_removed (GDBusConnection *c, const char *sender, const char *path, const char *iface, const char *signal,
                    GVariant *params, gpointer data)
{
  Daemon *d = data;
  const char *object;
  g_autofree const char **gone = NULL;
  g_variant_get (params, "(&o^a&s)", &object, &gone);
  Modem *m = g_hash_table_lookup (d->modems, object);
  if (!m)
    return;
  if (g_strv_contains (gone, MM_3GPP))
    m->has_3gpp = FALSE;
  if (g_strv_contains (gone, MM_TIME))
    m->has_time = m->has_offset = FALSE;
  if (g_strv_contains (gone, MM_NAME ".Modem") || (!m->has_3gpp && !m->has_time))
    g_hash_table_remove (d->modems, object);
}

static void
properties_changed (GDBusConnection *c, const char *sender, const char *path, const char *iface, const char *signal,
                    GVariant *params, gpointer data)
{
  Daemon *d = data;
  const char *which;
  g_autoptr (GVariant) props = NULL;
  g_variant_get (params, "(&s@a{sv}@as)", &which, &props, NULL);
  if (g_str_has_prefix (path, MM_PATH "/Modem/") && modem_update (d, path, which, props))
    schedule (d);
}

static void
objects_got (GObject *src, GAsyncResult *res, gpointer data)
{
  Daemon *d = data;
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) v = g_dbus_connection_call_finish (G_DBUS_CONNECTION (src), res, &error);
  if (!v) {
    g_message ("ModemManager's modems: %s", error->message);
    return;
  }
  g_autoptr (GVariant) objects = g_variant_get_child_value (v, 0);
  GVariantIter it;
  const char *path;
  GVariant *ifaces;
  g_variant_iter_init (&it, objects);
  while (g_variant_iter_next (&it, "{&o@a{sa{sv}}}", &path, &ifaces)) {
    if (g_str_has_prefix (path, MM_PATH "/Modem/"))
      modem_add (d, path, ifaces);
    g_variant_unref (ifaces);
  }
  schedule (d);
}

static void
mm_appeared (GDBusConnection *c, const char *name, const char *owner, gpointer data)
{
  g_dbus_connection_call (c, MM_NAME, MM_PATH, "org.freedesktop.DBus.ObjectManager", "GetManagedObjects", NULL,
                          G_VARIANT_TYPE ("(a{oa{sa{sv}}})"), G_DBUS_CALL_FLAGS_NO_AUTO_START, 10000, NULL,
                          objects_got, data);
}

static void
mm_vanished (GDBusConnection *c, const char *name, gpointer data)
{
  Daemon *d = data;
  /* the zone stays as it is: ModemManager restarting is no new network */
  g_hash_table_remove_all (d->modems);
}

/* the first registered modem with a network code, else the first registered one with the network's time zone */
static const char *
registered_modem (Daemon *d, Modem **out)
{
  g_autoptr (GList) paths = g_list_sort (g_hash_table_get_keys (d->modems), (GCompareFunc) g_strcmp0);
  const char *fallback = NULL;
  for (GList *l = paths; l; l = l->next) {
    Modem *m = g_hash_table_lookup (d->modems, l->data);
    gboolean reg = FALSE;
    for (guint i = 0; i < G_N_ELEMENTS (registered_states); i++)
      reg = reg || m->registration == registered_states[i];
    if (!m->has_3gpp || !reg)
      continue;
    if (m->operator_code && strlen (m->operator_code) >= 5) {
      *out = m;
      return l->data;
    }
    if (!fallback && m->has_offset) {
      fallback = l->data;
      *out = m;
    }
  }
  return fallback;
}

/* the network's offset from GetNetworkTime ("2026-12-30T14:00:00+02:00"), which asks the modem now: for a network
 * that came while ModemManager still had the one before's, and while a network left the zone open */
static gboolean
network_time_offset (Daemon *d, const char *path, Modem *m)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) v = g_dbus_connection_call_sync (d->system, MM_NAME, path, MM_TIME, "GetNetworkTime", NULL,
                                                        G_VARIANT_TYPE ("(s)"), G_DBUS_CALL_FLAGS_NO_AUTO_START, 10000,
                                                        NULL, &error);
  if (!v) {
    g_debug ("GetNetworkTime: %s", error->message);
    return FALSE;
  }
  const char *iso;
  g_variant_get (v, "(&s)", &iso);
  g_autoptr (GDateTime) t = g_date_time_new_from_iso8601 (iso, NULL);   /* NULL without an offset in it */
  if (!t)
    return FALSE;
  m->has_offset = m->offset_current = TRUE;
  m->offset = (int) (g_date_time_get_utc_offset (t) / G_TIME_SPAN_MINUTE);
  m->has_dst = FALSE;
  return TRUE;
}

/* --- timedated */

static char *
current_zone (Daemon *d)
{
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) v = g_dbus_connection_call_sync (d->system, TD_NAME, TD_PATH, "org.freedesktop.DBus.Properties",
                                                        "Get", g_variant_new ("(ss)", TD_NAME, "Timezone"),
                                                        G_VARIANT_TYPE ("(v)"), G_DBUS_CALL_FLAGS_NONE, 10000, NULL,
                                                        &error);
  if (!v) {
    g_message ("timedated's zone: %s", error->message);
    return NULL;
  }
  g_autoptr (GVariant) zone = NULL;
  g_variant_get (v, "(v)", &zone);
  return g_variant_is_of_type (zone, G_VARIANT_TYPE_STRING) ? g_variant_dup_string (zone, NULL) : NULL;
}

static gboolean
set_zone (Daemon *d, const char *zone)
{
  g_autoptr (GError) error = NULL;
  /* not interactive: no password dialog from a background service (the polkit rule lets the session do it) */
  g_autoptr (GVariant) v = g_dbus_connection_call_sync (d->system, TD_NAME, TD_PATH, TD_NAME, "SetTimezone",
                                                        g_variant_new ("(sb)", zone, FALSE), NULL,
                                                        G_DBUS_CALL_FLAGS_NONE, 30000, NULL, &error);
  if (!v)
    g_warning ("could not set the time zone %s: %s", zone, error->message);
  return v != NULL;
}

/* --- the notification */

/* "Jerusalem" for Asia/Jerusalem, "Buenos Aires" for America/Argentina/Buenos_Aires */
static char *
city_name (const char *zone)
{
  const char *slash = strrchr (zone, '/');
  return g_strdelimit (g_strdup (slash ? slash + 1 : zone), "_", ' ');
}

static void
notify (Daemon *d, const char *zone)
{
  if (!d->session)
    return;
  g_autofree char *city = city_name (zone);
  int off = 0;
  tz_zone_offset (zone, g_get_real_time () / G_USEC_PER_SEC, &off, NULL);
  /* Translators: %s is the city the time zone is named after, in English (Jerusalem, New York) */
  g_autofree char *summary = g_strdup_printf (_("Time zone changed to %s"), city);
  g_autofree char *body = g_strdup_printf ("GMT%c%02d:%02d · %s", off < 0 ? '-' : '+', ABS (off) / 60, ABS (off) % 60,
                                           _("From the mobile network"));
  const char *actions[] = { "default", "", NULL };
  GVariantBuilder hints;
  g_variant_builder_init (&hints, G_VARIANT_TYPE_VARDICT);
  g_variant_builder_add (&hints, "{sv}", "desktop-entry", g_variant_new_string ("vibeos.Settings"));
  g_variant_builder_add (&hints, "{sv}", "category", g_variant_new_string ("device"));
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) v = g_dbus_connection_call_sync (
    d->session, NOTIFY_NAME, NOTIFY_PATH, NOTIFY_NAME, "Notify",
    /* Translators: the notification's app, Settings' page */
    g_variant_new ("(susss^as@a{sv}i)", _("Date and time"), d->notification, "preferences-system-time-symbolic",
                   summary, body, actions, g_variant_builder_end (&hints), -1),
    G_VARIANT_TYPE ("(u)"), G_DBUS_CALL_FLAGS_NONE, 10000, NULL, &error);
  if (v)
    g_variant_get (v, "(u)", &d->notification);
  else
    g_message ("notification: %s", error->message);
}

/* a tap on it: Settings' Date and time, which D-Bus starts (in a unit of its own, not this service's) */
static void
action_invoked (GDBusConnection *c, const char *sender, const char *path, const char *iface, const char *signal,
                GVariant *params, gpointer data)
{
  Daemon *d = data;
  guint id;
  const char *action;
  g_variant_get (params, "(u&s)", &id, &action);
  if (!id || id != d->notification || g_strcmp0 (action, "default"))
    return;
  GVariantBuilder args;
  g_variant_builder_init (&args, G_VARIANT_TYPE ("av"));
  g_variant_builder_add (&args, "v", g_variant_new ("(s@av)", "datetime", g_variant_new_array (G_VARIANT_TYPE_VARIANT,
                                                                                             NULL, 0)));
  g_dbus_connection_call (c, "vibeos.Settings", "/vibeos/Settings", "org.freedesktop.Application", "ActivateAction",
                          g_variant_new ("(sav@a{sv})", "launch-panel", &args, g_variant_new_array (
                                           G_VARIANT_TYPE ("{sv}"), NULL, 0)),
                          NULL, G_DBUS_CALL_FLAGS_NONE, 30000, NULL, NULL, NULL);
}

/* --- the decision */

static void
remember (Daemon *d, const char *zone, const char *country)
{
  if (!d->state)
    return;
  if (zone) {
    g_autofree char *was = g_settings_get_string (d->state, "network-zone");
    if (g_strcmp0 (was, zone))
      g_settings_set_string (d->state, "network-zone", zone);
  }
  if (country) {
    g_autofree char *was = g_settings_get_string (d->state, "network-country");
    if (g_strcmp0 (was, country))
      g_settings_set_string (d->state, "network-country", country);
  }
}

/* the zone for the network the modem is on; @ask: whether to ask the modem for the network's offset as well */
static void
evaluate (Daemon *d, Ask ask)
{
  if (!g_settings_get_boolean (d->datetime, "automatic-timezone"))
    return;
  Modem *m = NULL;
  const char *path = registered_modem (d, &m);
  if (!path) {
    g_debug ("no modem registered on a network: the zone stays");
    return;
  }
  g_autofree char *mcc = m->operator_code ? g_strndup (m->operator_code, 3) : NULL;
  if (g_strcmp0 (mcc, d->mcc)) {
    g_free (d->mcc);
    d->mcc = g_strdup (mcc);
    retry_cancel (d);
  }
  if (m->has_time && (ask == ASK_ALWAYS || !(m->has_offset && m->offset_current)))
    network_time_offset (d, path, m);
  TzInput in = { .operator_code = m->operator_code, .now = g_get_real_time () / G_USEC_PER_SEC };
  if (m->has_offset && m->offset_current) {
    in.has_offset = TRUE;
    in.offset = m->offset;
    in.has_dst = m->has_dst;
    in.dst = m->dst_offset != 0;
  }
  g_autofree char *current = current_zone (d);
  g_autofree char *last_country = d->state ? g_settings_get_string (d->state, "network-country") : NULL;
  in.current = current;
  in.last_country = last_country && *last_country ? last_country : NULL;

  TzResult r;
  tz_pick (d->db, &in, &r);
  g_autofree char *offset = in.has_offset ? g_strdup_printf (", offset %+d min", in.offset) : g_strdup ("");
  const char *network = m->operator_code && *m->operator_code ? m->operator_code : "with no code";
  switch (r.pick) {
  case TZ_PICK_SET:
    g_message ("network %s (%s%s): %s, %s (was %s)", network, r.country ? r.country : "?", offset, r.zone, r.why,
               current ? current : "unknown");
    if (set_zone (d, r.zone)) {
      remember (d, r.zone, r.country);
      notify (d, r.zone);
    }
    retry_cancel (d);
    recheck_set (d, r.several_offsets);
    break;
  case TZ_PICK_KEEP:
    g_debug ("network %s (%s%s): %s stays, %s", network, r.country ? r.country : "?", offset, r.zone, r.why);
    remember (d, r.zone, r.country);
    retry_cancel (d);
    recheck_set (d, r.several_offsets);
    break;
  case TZ_PICK_AMBIGUOUS:
    recheck_set (d, FALSE);
    g_message ("network %s (%s%s): %s; %s stays for now", network, r.country, offset, r.why,
               current ? current : "the zone");
    remember (d, NULL, r.country);
    if (!d->retry_id && d->retries < G_N_ELEMENTS (retry_seconds))
      d->retry_id = g_timeout_add_seconds (retry_seconds[d->retries++], retry, d);
    break;
  case TZ_PICK_NONE:
    g_debug ("network %s%s: %s", network, offset, r.why);
    break;
  }
  tz_result_clear (&r);
}

static void
switch_changed (GSettings *s, const char *key, gpointer data)
{
  Daemon *d = data;
  if (g_settings_get_boolean (s, key)) {
    /* on again: decide anew, as if the network had just come */
    g_clear_pointer (&d->mcc, g_free);
    retry_cancel (d);
    schedule (d);
  } else {
    retry_cancel (d);
    recheck_set (d, FALSE);
  }
}

static GSettings *
settings_or_null (const char *schema, const char *key)
{
  GSettingsSchemaSource *src = g_settings_schema_source_get_default ();
  g_autoptr (GSettingsSchema) s = src ? g_settings_schema_source_lookup (src, schema, TRUE) : NULL;
  return s && g_settings_schema_has_key (s, key) ? g_settings_new (schema) : NULL;
}

int
main (int argc, char **argv)
{
  setlocale (LC_ALL, "");
  bindtextdomain (GETTEXT_PACKAGE, LOCALEDIR);
  bind_textdomain_codeset (GETTEXT_PACKAGE, "UTF-8");
  textdomain (GETTEXT_PACKAGE);

  /* the tests' own pace (timezone/tests/service.sh) */
  const char *ms = g_getenv ("VIBEOS_TIMEZONE_SETTLE_MS");
  if (ms && *ms)
    settle_ms = (guint) g_ascii_strtoull (ms, NULL, 10);
  ms = g_getenv ("VIBEOS_TIMEZONE_RECHECK_MS");
  if (ms && *ms)
    recheck_ms = (guint) g_ascii_strtoull (ms, NULL, 10);

  Daemon d = { 0 };
  g_autoptr (GError) error = NULL;
  /* without these there is nothing to do on this system: no failure for systemd to restart it for */
  d.db = tz_db_new (NULL, &error);
  if (!d.db) {
    g_printerr ("vibeos-timezone: tzdata: %s\n", error->message);
    return 0;
  }
  d.datetime = settings_or_null ("org.gnome.desktop.datetime", "automatic-timezone");
  if (!d.datetime) {
    g_printerr ("vibeos-timezone: no org.gnome.desktop.datetime automatic-timezone (gsettings-desktop-schemas)\n");
    return 0;
  }
  d.state = settings_or_null ("vibeos.Timezone", "network-zone");
  d.system = g_bus_get_sync (G_BUS_TYPE_SYSTEM, NULL, &error);
  if (!d.system) {
    g_printerr ("vibeos-timezone: system bus: %s\n", error->message);
    return 1;
  }
  d.session = g_bus_get_sync (G_BUS_TYPE_SESSION, NULL, NULL);
  d.modems = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, (GDestroyNotify) modem_free);

  g_signal_connect (d.datetime, "changed::automatic-timezone", G_CALLBACK (switch_changed), &d);
  g_dbus_connection_signal_subscribe (d.system, MM_NAME, "org.freedesktop.DBus.ObjectManager", "InterfacesAdded",
                                      MM_PATH, NULL, G_DBUS_SIGNAL_FLAGS_NONE, interfaces_added, &d, NULL);
  g_dbus_connection_signal_subscribe (d.system, MM_NAME, "org.freedesktop.DBus.ObjectManager", "InterfacesRemoved",
                                      MM_PATH, NULL, G_DBUS_SIGNAL_FLAGS_NONE, interfaces_removed, &d, NULL);
  /* only these two interfaces' changes (arg0): the bus keeps the rest of ModemManager's, the signal quality's every
   * few seconds among them, from waking this */
  const char *ifaces[] = { MM_3GPP, MM_TIME };
  for (guint i = 0; i < G_N_ELEMENTS (ifaces); i++)
    g_dbus_connection_signal_subscribe (d.system, MM_NAME, "org.freedesktop.DBus.Properties", "PropertiesChanged",
                                        NULL, ifaces[i], G_DBUS_SIGNAL_FLAGS_NONE, properties_changed, &d, NULL);
  if (d.session)
    g_dbus_connection_signal_subscribe (d.session, NOTIFY_NAME, NOTIFY_NAME, "ActionInvoked", NOTIFY_PATH, NULL,
                                        G_DBUS_SIGNAL_FLAGS_NONE, action_invoked, &d, NULL);
  /* never starts ModemManager: a device without a modem has none running */
  g_bus_watch_name_on_connection (d.system, MM_NAME, G_BUS_NAME_WATCHER_FLAGS_NONE, mm_appeared, mm_vanished, &d,
                                  NULL);

  d.loop = g_main_loop_new (NULL, FALSE);
  g_main_loop_run (d.loop);
  return 0;
}
