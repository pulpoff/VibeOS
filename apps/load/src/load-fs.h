/* load-fs: the mounted file systems, as GNOME System Monitor's File Systems tab lists them: each one's device, the
 * directory it is mounted on, its type, and its size, free and available space and use. From /proc/self/mountinfo
 * under the root (load-sys.h) and statvfs(3).
 *
 * Without "show all" (GNOME's default) only file systems with a size are listed, and not the kernel's own (proc, sysfs,
 * cgroups, tmpfs and the like), as libgtop's mount list leaves them out. */
#pragma once

#include <glib.h>

G_BEGIN_DECLS

typedef enum {
  LOAD_FS_DISK,                 /* a disk of the device's own */
  LOAD_FS_REMOVABLE,            /* a memory card or a USB drive */
  LOAD_FS_NETWORK,              /* NFS, SMB, ... */
  LOAD_FS_MEMORY,               /* tmpfs, ramfs, zram: in memory */
  LOAD_FS_OTHER,
} LoadFsKind;

typedef struct {
  char      *device, *directory, *type;
  LoadFsKind kind;
  guint64    total, free, available, used;
  int        percent;           /* used of what can be used (used + available), 0 to 100, as GNOME's */
} LoadFs;

/* how the sizes are read: statvfs(3) of the directory, or the tests' own */
typedef gboolean (*LoadFsUsageFunc) (const char *directory, guint64 *total, guint64 *free, guint64 *available,
                                     gpointer data);

/* the list, in mountinfo's order (GPtrArray of LoadFs, freed with it) */
GPtrArray *load_fs_list        (gboolean show_all, LoadFsUsageFunc usage, gpointer data);
void       load_fs_free        (LoadFs *fs);

/* the parts, for the tests: an octal-escaped mountinfo field ("\040" a space) decoded */
char      *load_mount_unescape (const char *field);
/* whether a file system of `type` on `device` is the kernel's own, left out without "show all" */
gboolean   load_fs_ignored     (const char *type, const char *device);
LoadFsKind load_fs_kind        (const char *type, const char *device, const char *directory);

G_END_DECLS
