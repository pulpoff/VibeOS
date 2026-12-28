#include "ns-brightness.h"

#include <math.h>

#define MUTTER_NAME "org.gnome.Mutter.DisplayConfig"
#define MUTTER_PATH "/org/gnome/Mutter/DisplayConfig"
#define SHELL_NAME  "vibeos.Shell"
#define SHELL_PATH  "/vibeos/Shell"

struct _NsBrightness {
  GCancellable        *cancel;
  GDBusProxy          *mutter, *shell;
  int                  pending;       /* proxies not made yet: nothing is told before both are */
  NsBrightnessChanged  changed;
  gpointer             data;
  /* the first panel mutter lists that is on */
  gboolean             found;
  guint                serial;        /* the Backlight property's, which SetBacklight must name */
  char                *connector;
  int                  min, max, value;
  /* the shell's slider as it last said, -1 if it never said or has no backlight */
  double               shell_level;
  /* as last told */
  gboolean             told;
  gboolean             told_found;
  double               told_level;
};

int
ns_brightness_value_for (double level, int min, int max)
{
  int value = (int) lround (min + (max - min) * pow (CLAMP (level, 0, 1), NS_BRIGHTNESS_GAMMA));
  return MAX (value, MAX (min, 1));
}

double
ns_brightness_level_for (int value, int min, int max)
{
  if (max <= min)
    return 0;
  return pow (CLAMP ((double) (value - min) / (max - min), 0, 1), 1 / NS_BRIGHTNESS_GAMMA);
}

static void
read_mutter (NsBrightness *b)
{
  g_autoptr (GVariant) v = b->mutter ? g_dbus_proxy_get_cached_property (b->mutter, "Backlight") : NULL;
  g_autoptr (GVariant) monitors = NULL;

  /* none cached (mutter not there, or the property invalidated and being asked for): as it was */
  if (!v || !g_variant_is_of_type (v, G_VARIANT_TYPE ("(uaa{sv})")))
    return;
  b->found = FALSE;
  g_variant_get (v, "(u@aa{sv})", &b->serial, &monitors);
  for (gsize i = 0; i < g_variant_n_children (monitors) && !b->found; i++) {
    g_autoptr (GVariant) m = g_variant_get_child_value (monitors, i);
    const char *connector;
    gboolean active = TRUE;
    int min, max, value;
    g_variant_lookup (m, "active", "b", &active);
    if (!active || !g_variant_lookup (m, "connector", "&s", &connector) || !g_variant_lookup (m, "min", "i", &min)
        || !g_variant_lookup (m, "max", "i", &max) || !g_variant_lookup (m, "value", "i", &value) || max <= min)
      continue;
    g_free (b->connector);
    b->connector = g_strdup (connector);
    b->min = min;
    b->max = max;
    b->value = value;
    b->found = TRUE;
  }
}

/* vibeos.Shell gone (its extension loaded again) or its property being asked for: the level it last said stays */
static void
read_shell (NsBrightness *b)
{
  g_autoptr (GVariant) v = b->shell ? g_dbus_proxy_get_cached_property (b->shell, "Brightness") : NULL;
  if (v && g_variant_is_of_type (v, G_VARIANT_TYPE_DOUBLE))
    b->shell_level = g_variant_get_double (v);
}

static void
follow (NsBrightness *b)
{
  read_mutter (b);
  read_shell (b);
  if (b->pending)
    return;
  gboolean found = ns_brightness_found (b);
  double level = ns_brightness_level (b);
  if (b->told && found == b->told_found && level == b->told_level)
    return;
  b->told = TRUE;
  b->told_found = found;
  b->told_level = level;
  if (b->changed)
    b->changed (b, b->data);
}

/* --- a property invalidated: asked for, then taken as if it had come with its value */

typedef struct {
  NsBrightness *b;
  GDBusProxy   *proxy;
  char         *name, *owner;
} Ask;

static void
ask_free (Ask *a)
{
  g_object_unref (a->proxy);
  g_free (a->name);
  g_free (a->owner);
  g_free (a);
}

static void
asked (GObject *src, GAsyncResult *res, gpointer data)
{
  Ask *a = data;
  g_autoptr (GError) error = NULL;
  g_autoptr (GVariant) reply = g_dbus_connection_call_finish (G_DBUS_CONNECTION (src), res, &error);

  if (!g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
    g_autofree char *owner = g_dbus_proxy_get_name_owner (a->proxy);
    /* the answer of the one the proxy still follows (a new one gives GDBusProxy everything as it comes) */
    if (reply && !g_strcmp0 (owner, a->owner)) {
      g_autoptr (GVariant) value = NULL;
      g_variant_get (reply, "(v)", &value);
      g_dbus_proxy_set_cached_property (a->proxy, a->name, value);
      follow (a->b);
    }
  }
  ask_free (a);
}

static void
ask (NsBrightness *b, GDBusProxy *proxy, const char *name)
{
  g_autofree char *owner = g_dbus_proxy_get_name_owner (proxy);
  if (!owner)
    return;
  Ask *a = g_new0 (Ask, 1);
  a->b = b;
  a->proxy = g_object_ref (proxy);
  a->name = g_strdup (name);
  a->owner = g_strdup (owner);
  g_dbus_connection_call (g_dbus_proxy_get_connection (proxy), owner, g_dbus_proxy_get_object_path (proxy),
                          "org.freedesktop.DBus.Properties", "Get",
                          g_variant_new ("(ss)", g_dbus_proxy_get_interface_name (proxy), name),
                          G_VARIANT_TYPE ("(v)"), G_DBUS_CALL_FLAGS_NO_AUTO_START, -1, b->cancel, asked, a);
}

static void
properties_changed (GDBusProxy *proxy, GVariant *changed, GStrv invalidated, NsBrightness *b)
{
  const char *name = proxy == b->mutter ? "Backlight" : "Brightness";
  if (invalidated && g_strv_contains ((const char *const *) invalidated, name))
    ask (b, proxy, name);
  follow (b);
}

/* --- the two proxies */

/* (their properties are followed all the same: DO_NOT_CONNECT_SIGNALS leaves out only the interfaces' own signals) */
static void
made (GObject *src, GAsyncResult *res, gpointer data)
{
  g_autoptr (GError) error = NULL;
  GDBusProxy *proxy = g_dbus_proxy_new_for_bus_finish (res, &error);
  NsBrightness *b = data;

  /* (freed meanwhile) */
  if (g_error_matches (error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    return;
  if (proxy) {
    if (!g_strcmp0 (g_dbus_proxy_get_interface_name (proxy), MUTTER_NAME))
      b->mutter = proxy;
    else
      b->shell = proxy;
    g_signal_connect (proxy, "g-properties-changed", G_CALLBACK (properties_changed), b);
  }
  b->pending--;
  follow (b);
}

static void
make (NsBrightness *b, const char *name, const char *path)
{
  g_dbus_proxy_new_for_bus (G_BUS_TYPE_SESSION,
                            G_DBUS_PROXY_FLAGS_DO_NOT_CONNECT_SIGNALS | G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START, NULL,
                            name, path, name, b->cancel, made, b);
}

NsBrightness *
ns_brightness_new (NsBrightnessChanged changed, gpointer data)
{
  NsBrightness *b = g_new0 (NsBrightness, 1);
  b->cancel = g_cancellable_new ();
  b->changed = changed;
  b->data = data;
  b->shell_level = -1;
  b->pending = 2;
  make (b, MUTTER_NAME, MUTTER_PATH);
  make (b, SHELL_NAME, SHELL_PATH);
  return b;
}

void
ns_brightness_free (NsBrightness *b)
{
  g_cancellable_cancel (b->cancel);
  g_clear_object (&b->cancel);
  if (b->mutter)
    g_signal_handlers_disconnect_by_data (b->mutter, b);
  if (b->shell)
    g_signal_handlers_disconnect_by_data (b->shell, b);
  g_clear_object (&b->mutter);
  g_clear_object (&b->shell);
  g_free (b->connector);
  g_free (b);
}

gboolean
ns_brightness_found (NsBrightness *b)
{
  return b->found;
}

double
ns_brightness_level (NsBrightness *b)
{
  if (b->shell_level >= 0)
    return CLAMP (b->shell_level, 0, 1);
  if (b->found)
    return ns_brightness_level_for (b->value, b->min, b->max);
  return -1;
}

void
ns_brightness_set_level (NsBrightness *b, double level)
{
  if (!b->found || !b->mutter)
    return;
  g_dbus_proxy_call (b->mutter, "SetBacklight",
                     g_variant_new ("(usi)", b->serial, b->connector, ns_brightness_value_for (level, b->min, b->max)),
                     G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
}
