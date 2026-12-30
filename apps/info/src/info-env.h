/* What Info's window knows that the kernel's files do not say (InfoEnv, info-tabs.h): the monitor the window is on,
 * GTK's and libvibeos's versions, and on the system bus UPower's battery and iio-sensor-proxy's sensors (info-bus.h).
 * Without a system bus (a sandbox, a test) every answer is "not there", and the tabs read the kernel's files alone.
 *
 * Not OpenGL's or Vulkan's names for the GPU: a context made only to ask them is GPU work of its own, and on a GPU
 * whose driver is still being brought up it can hang the GPU before the window shows (the Galaxy S22, 12-28). The
 * GPU's name comes from the SoC table or pci.ids (info-gpu.h); the test-info-no-gpu test keeps it so. */
#pragma once

#include "info-bus.h"
#include "info-tabs.h"

#include <gtk/gtk.h>
#include <vibeos.h>

G_BEGIN_DECLS

/* the monitor `window` is on (or the first): its mode in pixels, its size, its scale, its refresh rate */
void     info_env_read_monitor (InfoEnv *env, GtkWidget *window);
void     info_env_read_versions (InfoEnv *env);
/* the battery's time left on how the phone is used (vibeos-battery.h): `estimate`'s, or none for NULL */
void     info_env_set_battery  (InfoEnv *env, const VibeosBatteryEstimate *estimate);

G_END_DECLS
