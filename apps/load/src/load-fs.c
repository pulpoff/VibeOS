/* Load's list of mounted file systems (load-fs.h). The sizes as GNOME System Monitor's disks.c works them out
 * (fsusage_stats): used is total less free, the percentage is used of used + available.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "load-fs.h"
#include "load-sys.h"

#include <string.h>
#include <sys/statvfs.h>

/* the kernel's own file systems and the like, as libgtop's mount list leaves them out without "all" */
static const char *const ignored_types[] = {
  "autofs", "binfmt_misc", "bpf", "cgroup", "cgroup2", "configfs", "debugfs", "devfs", "devpts", "devtmpfs",
  "efivarfs", "fusectl", "hugetlbfs", "mqueue", "nfsd", "nsfs", "proc", "pstore", "ramfs", "rpc_pipefs",
  "securityfs", "selinuxfs", "sysfs", "tmpfs", "tracefs", "usbfs", "fuse.gvfsd-fuse", "fuse.portal",
  "fuse.xdg-document-portal", "squashfs", "functionfs", "binder", NULL
};

gboolean
load_fs_ignored (const char *type, const char *device)
{
  for (int i = 0; ignored_types[i]; i++)
    if (!g_strcmp0 (type, ignored_types[i]))
      return TRUE;
  return device && !strcmp (device, "none");
}

LoadFsKind
load_fs_kind (const char *type, const char *device, const char *directory)
{
  static const char *const network[] = { "nfs", "nfs4", "cifs", "smb3", "smbfs", "sshfs", "fuse.sshfs", "9p",
                                         "afs", "ceph", "glusterfs", "davfs", NULL };

  for (int i = 0; network[i]; i++)
    if (!g_strcmp0 (type, network[i]))
      return LOAD_FS_NETWORK;
  if (!g_strcmp0 (type, "tmpfs") || !g_strcmp0 (type, "ramfs") || (device && g_str_has_prefix (device, "/dev/zram")))
    return LOAD_FS_MEMORY;
  /* a memory card (an SD card is the second MMC, or a "mmcblk" under /media) or a USB drive under /media, /mnt */
  if (device && (g_str_has_prefix (device, "/dev/mmcblk1") || g_str_has_prefix (device, "/dev/mmcblk2")))
    return LOAD_FS_REMOVABLE;
  if (directory && (g_str_has_prefix (directory, "/media/") || g_str_has_prefix (directory, "/run/media/")))
    return LOAD_FS_REMOVABLE;
  if (device && g_str_has_prefix (device, "/dev/"))
    return LOAD_FS_DISK;
  return LOAD_FS_OTHER;
}

char *
load_mount_unescape (const char *field)
{
  GString *out = g_string_new (NULL);

  for (const char *p = field; *p; p++)
    {
      if (p[0] == '\\' && p[1] >= '0' && p[1] <= '3' && p[2] >= '0' && p[2] <= '7' && p[3] >= '0' && p[3] <= '7')
        {
          g_string_append_c (out, (char) ((p[1] - '0') * 64 + (p[2] - '0') * 8 + (p[3] - '0')));
          p += 3;
        }
      else
        g_string_append_c (out, *p);
    }
  return g_string_free (out, FALSE);
}

void
load_fs_free (LoadFs *fs)
{
  if (!fs)
    return;
  g_free (fs->device);
  g_free (fs->directory);
  g_free (fs->type);
  g_free (fs);
}

/* under a fixture's root (LOAD_ROOT), the space is the fixture's own, from its .load-usage: a line a file system,
 * "DIRECTORY TOTAL FREE AVAILABLE", the directory as mountinfo writes it and the sizes in bytes. (statvfs there would
 * give the space of the disk the fixture is on.) */
static gboolean
fixture_usage (const char *directory, guint64 *total, guint64 *free_, guint64 *available)
{
  g_autofree char *text = load_read ("/.load-usage");
  g_auto(GStrv) lines = g_strsplit (text ? text : "", "\n", -1);

  for (char **line = lines; *line; line++)
    {
      g_auto(GStrv) f = g_strsplit (*line, " ", -1);
      g_autofree char *name = NULL;

      if (g_strv_length (f) != 4)
        continue;
      name = load_mount_unescape (f[0]);
      if (strcmp (name, directory))
        continue;
      *total = g_ascii_strtoull (f[1], NULL, 10);
      *free_ = g_ascii_strtoull (f[2], NULL, 10);
      *available = g_ascii_strtoull (f[3], NULL, 10);
      return TRUE;
    }
  return FALSE;
}

static gboolean
statvfs_usage (const char *directory, guint64 *total, guint64 *free_, guint64 *available, gpointer data)
{
  g_autofree char *path = NULL;
  struct statvfs st;

  if (strcmp (load_root_get (), "/"))
    return fixture_usage (directory, total, free_, available);
  path = load_path (directory);
  if (statvfs (path, &st) != 0)
    return FALSE;
  *total = (guint64) st.f_blocks * st.f_frsize;
  *free_ = (guint64) st.f_bfree * st.f_frsize;
  *available = (guint64) st.f_bavail * st.f_frsize;
  return TRUE;
}

GPtrArray *
load_fs_list (gboolean show_all, LoadFsUsageFunc usage, gpointer data)
{
  g_autofree char *text = load_read ("/proc/self/mountinfo");
  g_auto(GStrv) lines = g_strsplit (text ? text : "", "\n", -1);
  GPtrArray *list = g_ptr_array_new_with_free_func ((GDestroyNotify) load_fs_free);

  if (!usage)
    usage = statvfs_usage;
  for (char **line = lines; *line; line++)
    {
      /* ID PARENT MAJOR:MINOR ROOT MOUNTPOINT OPTIONS [OPTIONAL...] - TYPE SOURCE SUPER_OPTIONS */
      g_auto(GStrv) f = g_strsplit (*line, " ", -1);
      g_autofree char *directory = NULL;
      const char *type = NULL, *source = NULL;
      guint n = g_strv_length (f);
      guint64 total = 0, free_ = 0, available = 0;
      LoadFs *fs;

      if (n < 7)
        continue;
      for (guint i = 6; i + 2 < n; i++)
        if (!strcmp (f[i], "-"))
          {
            type = f[i + 1];
            source = f[i + 2];
            break;
          }
      if (!type)
        continue;
      if (!show_all && load_fs_ignored (type, source))
        continue;
      directory = load_mount_unescape (f[4]);
      if (!usage (directory, &total, &free_, &available, data))
        {
          if (!show_all)
            continue;
          total = free_ = available = 0;
        }
      /* nothing to measure: not a real device */
      if (!show_all && total == 0)
        continue;
      fs = g_new0 (LoadFs, 1);
      fs->device = load_mount_unescape (source);
      fs->directory = g_steal_pointer (&directory);
      fs->type = g_strdup (type);
      fs->kind = load_fs_kind (fs->type, fs->device, fs->directory);
      fs->total = total;
      fs->free = MIN (free_, total);
      fs->available = MIN (available, fs->free);
      fs->used = total - fs->free;
      fs->percent = fs->used + fs->available ? (int) (100 * fs->used / (fs->used + fs->available)) : 0;
      fs->percent = CLAMP (fs->percent, 0, 100);
      g_ptr_array_add (list, fs);
    }
  return list;
}
