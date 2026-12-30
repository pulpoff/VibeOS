/* Display's brightness slider (ns-brightness.h) against stand-ins for mutter's DisplayConfig and the shell's
 * vibeos.Shell on a bus of the test's own.
 *
 * The Galaxy S9 (owner, 12-28): "while i set brightness to low in shade, in settings - display it was set to max and
 * did not get updated from shade setting". Mutter's Backlight property is made again only at a monitor change and at
 * its own SetBacklight: the session started at 1000 of 1000, the shade's slider went to 0.404 (187 of 1000), and the
 * property said 1000 all along. The level shown is the shell's slider's, told once both have answered (so never
 * mutter's first), followed as it is announced with its value or invalidated; mutter's changes move nothing while the
 * shell gives the level; with the shell away (its extension loaded again) its last level stays, and a new one is
 * followed; with no shell, or one without a backlight (-1), mutter's value on the curve; SetBacklight with mutter's
 * serial, the panel's connector and the value on the shell's curve, never 0. */
#include "../src/ns-brightness.h"

#include <math.h>
#include <string.h>

static const char XML[] =
  "<node>"
  " <interface name='org.gnome.Mutter.DisplayConfig'>"
  "  <method name='SetBacklight'>"
  "   <arg type='u' name='serial' direction='in'/>"
  "   <arg type='s' name='connector' direction='in'/>"
  "   <arg type='i' name='value' direction='in'/>"
  "  </method>"
  "  <property name='Backlight' type='(uaa{sv})' access='read'/>"
  " </interface>"
  " <interface name='vibeos.Shell'>"
  "  <property name='Brightness' type='d' access='readwrite'/>"
  " </interface>"
  "</node>";

static GDBusNodeInfo *node;
static const char *address;

/* a stand-in on a connection of its own: one object, one property, the calls it was sent */
typedef struct {
  GDBusConnection *connection;
  const char      *path, *iface, *property;
  GVariant        *value;
  GString         *calls;       /* "SetBacklight(2,DSI-1,187) ..." */
} Service;

static void
on_method (GDBusConnection *connection, const char *sender, const char *path, const char *iface, const char *method,
           GVariant *parameters, GDBusMethodInvocation *invocation, gpointer data)
{
  Service *s = data;
  guint serial;
  const char *connector;
  int value;

  g_assert_cmpstr (method, ==, "SetBacklight");
  g_variant_get (parameters, "(u&si)", &serial, &connector, &value);
  g_string_append_printf (s->calls, "%sSetBacklight(%u,%s,%d)", s->calls->len ? " " : "", serial, connector, value);
  g_dbus_method_invocation_return_value (invocation, NULL);
}

static GVariant *
on_get (GDBusConnection *connection, const char *sender, const char *path, const char *iface, const char *property,
        GError **error, gpointer data)
{
  Service *s = data;
  if (strcmp (property, s->property)) {
    g_set_error (error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_PROPERTY, "No property %s", property);
    return NULL;
  }
  return g_variant_ref (s->value);
}

static const GDBusInterfaceVTable vtable = { on_method, on_get, NULL };

static Service *
service_start (const char *name, const char *path, int iface, const char *property, GVariant *value)
{
  Service *s = g_new0 (Service, 1);
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) named = NULL;
  guint32 reply;

  s->path = path;
  s->iface = node->interfaces[iface]->name;
  s->property = property;
  s->value = g_variant_ref_sink (value);
  s->calls = g_string_new (NULL);
  s->connection = g_dbus_connection_new_for_address_sync (address, G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT
                                                          | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION,
                                                          NULL, NULL, &error);
  g_assert_no_error (error);
  g_dbus_connection_register_object (s->connection, path, node->interfaces[iface], &vtable, s, NULL, &error);
  g_assert_no_error (error);
  named = g_dbus_connection_call_sync (s->connection, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                                       "org.freedesktop.DBus", "RequestName",
                                       g_variant_new ("(su)", name, 4 /* DO_NOT_QUEUE */), G_VARIANT_TYPE ("(u)"),
                                       G_DBUS_CALL_FLAGS_NONE, -1, NULL, &error);
  g_assert_no_error (error);
  g_variant_get (named, "(u)", &reply);
  g_assert_cmpuint (reply, ==, 1 /* PRIMARY_OWNER */);
  return s;
}

/* the property changed: announced with its value, or as invalidated (its value to be asked for) */
static void
service_set (Service *s, GVariant *value, gboolean invalidated)
{
  g_autoptr (GError) error = NULL;
  GVariantBuilder changed;
  const char *gone[] = { s->property, NULL };

  g_variant_unref (s->value);
  s->value = g_variant_ref_sink (value);
  g_variant_builder_init (&changed, G_VARIANT_TYPE_VARDICT);
  if (!invalidated)
    g_variant_builder_add (&changed, "{sv}", s->property, s->value);
  g_dbus_connection_emit_signal (s->connection, NULL, s->path, "org.freedesktop.DBus.Properties", "PropertiesChanged",
                                 g_variant_new ("(sa{sv}^as)", s->iface, &changed, invalidated ? gone : gone + 1),
                                 &error);
  g_assert_no_error (error);
}

/* it leaves the bus (a shell's extension loaded again, or a crash): its connection goes, and its name with it */
static void
service_free (Service *s)
{
  g_dbus_connection_close_sync (s->connection, NULL, NULL);
  g_object_unref (s->connection);
  g_variant_unref (s->value);
  g_string_free (s->calls, TRUE);
  g_free (s);
}

static Service *
mutter_start (GVariant *backlight)
{
  return service_start ("org.gnome.Mutter.DisplayConfig", "/org/gnome/Mutter/DisplayConfig", 0, "Backlight",
                        backlight);
}

static Service *
shell_start (double level)
{
  return service_start ("vibeos.Shell", "/vibeos/Shell", 1, "Brightness", g_variant_new_double (level));
}

/* mutter's Backlight: SERIAL, then one panel */
static GVariant *
backlight (guint serial, const char *connector, gboolean active, int min, int max, int value)
{
  GVariantBuilder b;
  g_variant_builder_init (&b, G_VARIANT_TYPE ("(uaa{sv})"));
  g_variant_builder_add (&b, "u", serial);
  g_variant_builder_open (&b, G_VARIANT_TYPE ("aa{sv}"));
  g_variant_builder_open (&b, G_VARIANT_TYPE_VARDICT);
  g_variant_builder_add (&b, "{sv}", "connector", g_variant_new_string (connector));
  g_variant_builder_add (&b, "{sv}", "active", g_variant_new_boolean (active));
  g_variant_builder_add (&b, "{sv}", "min", g_variant_new_int32 (min));
  g_variant_builder_add (&b, "{sv}", "max", g_variant_new_int32 (max));
  g_variant_builder_add (&b, "{sv}", "value", g_variant_new_int32 (value));
  g_variant_builder_close (&b);
  g_variant_builder_close (&b);
  return g_variant_builder_end (&b);
}

/* what the slider was told, as Display's page takes it */
typedef struct {
  int      told;
  gboolean found;
  double   level;
} Told;

static void
on_changed (NsBrightness *brightness, gpointer data)
{
  Told *t = data;
  t->told++;
  t->found = ns_brightness_found (brightness);
  t->level = ns_brightness_level (brightness);
}

static gboolean
tick (gpointer data)
{
  return G_SOURCE_CONTINUE;
}

/* the main context run until `cond` holds or `ms` pass */
#define UNTIL(cond, ms)                                                                 \
  G_STMT_START {                                                                        \
    gint64 end_ = g_get_monotonic_time () + (gint64) (ms) * 1000;                       \
    guint tick_ = g_timeout_add (10, tick, NULL);                                       \
    while (!(cond) && g_get_monotonic_time () < end_)                                   \
      g_main_context_iteration (NULL, TRUE);                                            \
    g_source_remove (tick_);                                                            \
  } G_STMT_END
#define SPIN(ms) UNTIL (FALSE, ms)

#define assert_level(t, want) g_assert_cmpfloat_with_epsilon ((t)->level, (want), 1e-9)

/* the curve, as brightness.js has it: the S10e's 14 of 255 at a fifth (the owner's night level, 11-09), the S9's
 * 187 of 1000 at 0.404 and 0.418 at 199 (its journal, 12-28), the ends, never 0 */
static void
test_curve (void)
{
  g_assert_cmpint (ns_brightness_value_for (0.2, 2, 255), ==, 14);
  g_assert_cmpint (ns_brightness_value_for (0.404, 10, 1000), ==, 187);
  g_assert_cmpfloat_with_epsilon (ns_brightness_level_for (199, 10, 1000), 0.418, 5e-4);
  g_assert_cmpint (ns_brightness_value_for (1, 10, 1000), ==, 1000);
  g_assert_cmpint (ns_brightness_value_for (0, 10, 1000), ==, 10);
  g_assert_cmpint (ns_brightness_value_for (0, 0, 15), ==, 1);
  g_assert_cmpint (ns_brightness_value_for (-1, 0, 15), ==, 1);
  g_assert_cmpint (ns_brightness_value_for (2, 10, 1000), ==, 1000);
  g_assert_cmpfloat (ns_brightness_level_for (1000, 10, 1000), ==, 1);
  g_assert_cmpfloat (ns_brightness_level_for (5, 10, 1000), ==, 0);
  for (int v = 10; v <= 1000; v++)
    g_assert_cmpint (ns_brightness_value_for (ns_brightness_level_for (v, 10, 1000), 10, 1000), ==, v);
}

/* the owner's case: mutter still says 1000 of 1000 from the start, the shade's slider is at 0.404; the shade moves on,
 * the slider follows; a SetBacklight of mutter's (Settings' own slider) moves nothing before the shell says so */
static void
test_shade (void)
{
  Service *mutter = mutter_start (backlight (2, "DSI-1", TRUE, 10, 1000, 1000));
  Service *shell = shell_start (0.404);
  Told t = { 0 };
  NsBrightness *b = ns_brightness_new (on_changed, &t);

  UNTIL (t.told, 2000);
  SPIN (100);
  g_assert_cmpint (t.told, ==, 1);
  g_assert_true (t.found);
  assert_level (&t, 0.404);

  service_set (shell, g_variant_new_double (0.2), FALSE);
  UNTIL (t.told == 2, 2000);
  assert_level (&t, 0.2);

  /* mutter's property made again (by a SetBacklight): the level is still the shell's, nothing told */
  service_set (mutter, backlight (2, "DSI-1", TRUE, 10, 1000, 600), FALSE);
  SPIN (200);
  g_assert_cmpint (t.told, ==, 2);
  assert_level (&t, 0.2);
  /* the same level again: nothing told */
  service_set (shell, g_variant_new_double (0.2), FALSE);
  SPIN (200);
  g_assert_cmpint (t.told, ==, 2);

  ns_brightness_free (b);
  /* nothing told after the free */
  service_set (shell, g_variant_new_double (0.9), FALSE);
  SPIN (200);
  g_assert_cmpint (t.told, ==, 2);
  service_free (shell);
  service_free (mutter);
}

/* a property invalidated, not sent with its value: asked for, and followed all the same; mutter's serial too */
static void
test_invalidated (void)
{
  Service *mutter = mutter_start (backlight (2, "DSI-1", TRUE, 10, 1000, 1000));
  Service *shell = shell_start (0.404);
  Told t = { 0 };
  NsBrightness *b = ns_brightness_new (on_changed, &t);

  UNTIL (t.told, 2000);
  service_set (shell, g_variant_new_double (0.55), TRUE);
  UNTIL (t.told == 2, 2000);
  g_assert_cmpint (t.told, ==, 2);
  assert_level (&t, 0.55);

  /* a monitor change: a new serial, invalidated; the next SetBacklight names it */
  service_set (mutter, backlight (3, "DSI-1", TRUE, 10, 1000, 1000), TRUE);
  SPIN (300);
  ns_brightness_set_level (b, 0.404);
  UNTIL (mutter->calls->len, 2000);
  g_assert_cmpstr (mutter->calls->str, ==, "SetBacklight(3,DSI-1,187)");

  ns_brightness_free (b);
  service_free (shell);
  service_free (mutter);
}

/* the shell's extension loaded again: vibeos.Shell leaves the bus and comes back. Meanwhile the level stays the
 * shell's last (mutter's 1000 is long gone); the new one's is followed */
static void
test_shell_again (void)
{
  Service *mutter = mutter_start (backlight (2, "DSI-1", TRUE, 10, 1000, 1000));
  Service *shell = shell_start (0.404);
  Told t = { 0 };
  NsBrightness *b = ns_brightness_new (on_changed, &t);

  UNTIL (t.told, 2000);
  service_free (shell);
  SPIN (300);
  g_assert_cmpint (t.told, ==, 1);
  assert_level (&t, 0.404);
  shell = shell_start (0.3);
  UNTIL (t.told == 2, 2000);
  assert_level (&t, 0.3);
  service_set (shell, g_variant_new_double (0.35), FALSE);
  UNTIL (t.told == 3, 2000);
  assert_level (&t, 0.35);

  ns_brightness_free (b);
  service_free (shell);
  service_free (mutter);
}

/* no vibeos.Shell (a session without VibeOS's shell), or one that drives no backlight (-1): mutter's value on the
 * curve, and its changes followed */
static void
test_no_shell (void)
{
  Service *mutter = mutter_start (backlight (2, "DSI-1", TRUE, 10, 1000, 199));
  Told t = { 0 };
  NsBrightness *b = ns_brightness_new (on_changed, &t);

  UNTIL (t.told, 2000);
  g_assert_true (t.found);
  assert_level (&t, ns_brightness_level_for (199, 10, 1000));
  service_set (mutter, backlight (2, "DSI-1", TRUE, 10, 1000, 187), FALSE);
  UNTIL (t.told == 2, 2000);
  assert_level (&t, ns_brightness_level_for (187, 10, 1000));
  g_assert_cmpint (ns_brightness_value_for (t.level, 10, 1000), ==, 187);
  ns_brightness_free (b);

  Service *shell = shell_start (-1);
  t = (Told) { 0 };
  b = ns_brightness_new (on_changed, &t);
  UNTIL (t.told, 2000);
  g_assert_cmpint (ns_brightness_value_for (t.level, 10, 1000), ==, 187);
  ns_brightness_free (b);
  service_free (shell);
  service_free (mutter);
}

/* SetBacklight: the serial, the panel that is on, the value on the curve; never 0 on a range from 0; nothing without
 * a panel (none on, or none listed) */
static void
test_set (void)
{
  GVariantBuilder two;
  g_variant_builder_init (&two, G_VARIANT_TYPE ("(uaa{sv})"));
  g_variant_builder_add (&two, "u", 7);
  g_variant_builder_open (&two, G_VARIANT_TYPE ("aa{sv}"));
  for (int i = 0; i < 2; i++) {
    g_variant_builder_open (&two, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add (&two, "{sv}", "connector", g_variant_new_string (i ? "DSI-1" : "HDMI-1"));
    g_variant_builder_add (&two, "{sv}", "active", g_variant_new_boolean (i == 1));
    g_variant_builder_add (&two, "{sv}", "min", g_variant_new_int32 (0));
    g_variant_builder_add (&two, "{sv}", "max", g_variant_new_int32 (15));
    g_variant_builder_add (&two, "{sv}", "value", g_variant_new_int32 (8));
    g_variant_builder_close (&two);
  }
  g_variant_builder_close (&two);
  Service *mutter = mutter_start (g_variant_builder_end (&two));
  Service *shell = shell_start (0.5);
  Told t = { 0 };
  NsBrightness *b = ns_brightness_new (on_changed, &t);

  UNTIL (t.told, 2000);
  g_assert_true (t.found);
  ns_brightness_set_level (b, 0);
  ns_brightness_set_level (b, 1);
  UNTIL (strstr (mutter->calls->str, " "), 2000);
  g_assert_cmpstr (mutter->calls->str, ==, "SetBacklight(7,DSI-1,1) SetBacklight(7,DSI-1,15)");

  /* the panel off: no row, nothing set */
  service_set (mutter, backlight (8, "DSI-1", FALSE, 0, 15, 8), FALSE);
  UNTIL (t.told == 2, 2000);
  g_assert_false (t.found);
  g_string_truncate (mutter->calls, 0);
  ns_brightness_set_level (b, 0.5);
  SPIN (200);
  g_assert_cmpstr (mutter->calls->str, ==, "");

  ns_brightness_free (b);
  service_free (shell);
  service_free (mutter);
}

/* no mutter on the bus: nothing found, told so once both have answered */
static void
test_nothing (void)
{
  Told t = { 0 };
  NsBrightness *b = ns_brightness_new (on_changed, &t);
  UNTIL (t.told, 2000);
  g_assert_cmpint (t.told, ==, 1);
  g_assert_false (t.found);
  g_assert_cmpfloat (t.level, ==, -1);
  ns_brightness_set_level (b, 0.5);
  ns_brightness_free (b);
  /* freed before either answered: nothing told */
  t = (Told) { 0 };
  ns_brightness_free (ns_brightness_new (on_changed, &t));
  SPIN (200);
  g_assert_cmpint (t.told, ==, 0);
}

int
main (int argc, char **argv)
{
  g_autofree char *daemon = g_find_program_in_path ("dbus-daemon");
  g_autoptr (GTestDBus) dbus = NULL;
  int status;

  g_test_init (&argc, &argv, NULL);
  if (!daemon) {
    g_test_skip ("no dbus-daemon");
    return 77;
  }
  dbus = g_test_dbus_new (G_TEST_DBUS_NONE);
  g_test_dbus_up (dbus);
  address = g_test_dbus_get_bus_address (dbus);
  node = g_dbus_node_info_new_for_xml (XML, NULL);
  g_test_add_func ("/brightness/curve", test_curve);
  g_test_add_func ("/brightness/shade", test_shade);
  g_test_add_func ("/brightness/invalidated", test_invalidated);
  g_test_add_func ("/brightness/shell-again", test_shell_again);
  g_test_add_func ("/brightness/no-shell", test_no_shell);
  g_test_add_func ("/brightness/set", test_set);
  g_test_add_func ("/brightness/nothing", test_nothing);
  status = g_test_run ();
  g_dbus_node_info_unref (node);
  g_test_dbus_down (dbus);
  return status;
}
