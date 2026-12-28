/* The GPU, as the kernel shows it: which driver renders (its DRM card with a render node), its maker by that driver,
 * its clock and load where the driver says them (devfreq on phones, i915's, xe's and amdgpu's own files on
 * computers, kgsl's and Mali kbase's on Android kernels). Its name comes from the SoC table, or for a GPU on PCI (a
 * computer's) from pci.ids by the device's PCI ids.
 *
 * Nothing here opens the GPU: no GL or Vulkan context, no device, no submission. A context made only to ask the
 * driver for its name is a GPU job of its own, and on a driver still being brought up (the Galaxy S22's Xclipse 920,
 * 12-28) that alone can hang the GPU. */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

typedef struct {
  char  *driver;      /* "panfrost", "i915"; NULL: no GPU found */
  char  *device;      /* the device's sysfs path ("/sys/devices/platform/soc@0/18500000.gpu") */
  char  *card;        /* its DRM card ("/sys/class/drm/card2") */
  char  *devfreq;     /* its devfreq directory, or NULL */
  char  *governor;    /* devfreq's governor */
  char  *maker, *name;   /* pci.ids's names for a GPU on PCI ("Intel Corporation", "UHD Graphics 630"), or NULL */
  gint64 cur_hz, min_hz, max_hz;   /* -1: not known */
  int    load;        /* percent, -1: not known */
} InfoGpu;

InfoGpu *info_gpu_read    (void);
void     info_gpu_refresh (InfoGpu *gpu);
void     info_gpu_free    (InfoGpu *gpu);
G_DEFINE_AUTOPTR_CLEANUP_FUNC (InfoGpu, info_gpu_free)

G_END_DECLS
