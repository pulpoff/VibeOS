/* The File Systems tab's list (load-fs.h), on the fixture tree's mountinfo with sizes of the test's own */
#include "load-fs.h"
#include "load-sys.h"

#include <glib/gstdio.h>
#include <string.h>

#define GB (1000ull * 1000 * 1000)

/* the sizes: / 64 GB with 16 free and 12 available, /boot 0.5 GB, the card 128 GB, the NAS's unreachable, /tmp and the
 * rest 1 GB */
static gboolean
usage (const char *directory, guint64 *total, guint64 *free_, guint64 *available, gpointer data)
{
  (*(int *) data)++;
  if (!strcmp (directory, "/"))
    *total = 64 * GB, *free_ = 16 * GB, *available = 12 * GB;
  else if (!strcmp (directory, "/boot"))
    *total = GB / 2, *free_ = GB / 4, *available = GB / 4;
  else if (!strcmp (directory, "/media/user/My Card"))
    *total = 128 * GB, *free_ = 128 * GB, *available = 128 * GB;
  else if (!strcmp (directory, "/mnt/nas"))
    return FALSE;
  else if (!strcmp (directory, "/proc") || !strcmp (directory, "/sys") || !strcmp (directory, "/sys/fs/cgroup"))
    *total = *free_ = *available = 0;
  else
    *total = GB, *free_ = GB, *available = GB;
  return TRUE;
}

static void
use_fixture (void)
{
  g_autofree char *root = g_build_filename (g_getenv ("LOAD_FIXTURES"), "phone", NULL);

  load_root_set (root);
}

static void
test_list (void)
{
  int calls = 0;
  g_autoptr(GPtrArray) list = NULL;
  LoadFs *fs;

  use_fixture ();
  list = load_fs_list (FALSE, usage, &calls);
  /* /, /boot and the card: not the kernel's own (proc, sysfs, devtmpfs, tmpfs, cgroup2), nor the NAS it cannot
   * measure */
  g_assert_cmpuint (list->len, ==, 3);
  fs = list->pdata[0];
  g_assert_cmpstr (fs->directory, ==, "/");
  g_assert_cmpstr (fs->device, ==, "/dev/sda2");
  g_assert_cmpstr (fs->type, ==, "ext4");
  g_assert_cmpint (fs->kind, ==, LOAD_FS_DISK);
  g_assert_cmpuint (fs->total, ==, 64 * GB);
  g_assert_cmpuint (fs->used, ==, 48 * GB);
  g_assert_cmpuint (fs->free, ==, 16 * GB);
  g_assert_cmpuint (fs->available, ==, 12 * GB);
  /* used of used + available, as GNOME's: 48 / 60 */
  g_assert_cmpint (fs->percent, ==, 80);
  fs = list->pdata[1];
  g_assert_cmpstr (fs->directory, ==, "/boot");
  g_assert_cmpint (fs->percent, ==, 50);
  fs = list->pdata[2];
  /* the mount point's space (\040) */
  g_assert_cmpstr (fs->directory, ==, "/media/user/My Card");
  g_assert_cmpstr (fs->type, ==, "exfat");
  g_assert_cmpint (fs->kind, ==, LOAD_FS_REMOVABLE);
  g_assert_cmpint (fs->percent, ==, 0);
  /* only the ones not ignored were measured: /, /boot, the card, the NAS */
  g_assert_cmpint (calls, ==, 4);
}

static void
test_all (void)
{
  int calls = 0;
  g_autoptr(GPtrArray) list = NULL;

  use_fixture ();
  list = load_fs_list (TRUE, usage, &calls);
  /* every line of mountinfo, the NAS too (with no sizes) */
  g_assert_cmpuint (list->len, ==, 10);
  g_assert_cmpstr (((LoadFs *) list->pdata[1])->type, ==, "proc");
  g_assert_cmpstr (((LoadFs *) list->pdata[7])->directory, ==, "/mnt/nas");
  g_assert_cmpint (((LoadFs *) list->pdata[7])->kind, ==, LOAD_FS_NETWORK);
  g_assert_cmpuint (((LoadFs *) list->pdata[7])->total, ==, 0);
  g_assert_cmpint (((LoadFs *) list->pdata[9])->kind, ==, LOAD_FS_MEMORY);
}

static void
test_parts (void)
{
  g_autofree char *a = load_mount_unescape ("/media/user/My\\040Card\\011x");
  g_autofree char *b = load_mount_unescape ("/back\\\\slash\\9");

  g_assert_cmpstr (a, ==, "/media/user/My Card\tx");
  g_assert_cmpstr (b, ==, "/back\\\\slash\\9");
  g_assert_true (load_fs_ignored ("proc", "proc"));
  g_assert_true (load_fs_ignored ("tmpfs", "tmpfs"));
  g_assert_true (load_fs_ignored ("ext4", "none"));
  g_assert_false (load_fs_ignored ("ext4", "/dev/sda2"));
  g_assert_false (load_fs_ignored ("overlay", "overlay"));
  g_assert_cmpint (load_fs_kind ("ext4", "/dev/mmcblk0p30", "/"), ==, LOAD_FS_DISK);
  g_assert_cmpint (load_fs_kind ("vfat", "/dev/mmcblk1p1", "/srv/card"), ==, LOAD_FS_REMOVABLE);
  g_assert_cmpint (load_fs_kind ("vfat", "/dev/sdb1", "/media/user/STICK"), ==, LOAD_FS_REMOVABLE);
  g_assert_cmpint (load_fs_kind ("cifs", "//nas/share", "/mnt/x"), ==, LOAD_FS_NETWORK);
  g_assert_cmpint (load_fs_kind ("ext4", "/dev/zram1", "/var/tmp"), ==, LOAD_FS_MEMORY);
  g_assert_cmpint (load_fs_kind ("overlay", "overlay", "/"), ==, LOAD_FS_OTHER);
}

/* under a fixture's root, no usage function: the space from the fixture's .load-usage (statvfs would measure the disk
 * the fixture is on), a directory with mountinfo's escapes; one it does not list is left out */
static void
test_fixture_usage (void)
{
  g_autofree char *tmp = g_dir_make_tmp ("load-fs-XXXXXX", NULL);
  g_autofree char *proc = g_build_filename (tmp, "proc", NULL);
  g_autofree char *self = g_build_filename (proc, "self", NULL);
  g_autofree char *mountinfo = g_build_filename (self, "mountinfo", NULL);
  g_autofree char *usage_file = g_build_filename (tmp, ".load-usage", NULL);
  g_autoptr(GPtrArray) list = NULL;
  LoadFs *fs;

  g_assert_cmpint (g_mkdir_with_parents (self, 0700), ==, 0);
  g_assert_true (g_file_set_contents (mountinfo,
                                      "29 1 179:30 / / rw,relatime shared:1 - ext4 /dev/mmcblk0p30 rw\n"
                                      "40 29 179:97 / /media/user/My\\040Card rw shared:20 - exfat /dev/mmcblk1p1 rw\n"
                                      "41 29 179:31 / /cache rw shared:21 - ext4 /dev/mmcblk0p31 rw\n", -1, NULL));
  g_assert_true (g_file_set_contents (usage_file,
                                      "/ 64000000000 16000000000 12000000000\n"
                                      "/media/user/My\\040Card 128000000000 96000000000 96000000000\n", -1, NULL));
  load_root_set (tmp);
  list = load_fs_list (FALSE, NULL, NULL);
  g_assert_cmpuint (list->len, ==, 2);
  fs = list->pdata[0];
  g_assert_cmpstr (fs->directory, ==, "/");
  g_assert_cmpuint (fs->total, ==, 64 * GB);
  g_assert_cmpuint (fs->used, ==, 48 * GB);
  g_assert_cmpint (fs->percent, ==, 80);
  fs = list->pdata[1];
  g_assert_cmpstr (fs->directory, ==, "/media/user/My Card");
  g_assert_cmpuint (fs->available, ==, 96 * GB);
  g_assert_cmpint (fs->percent, ==, 25);
  load_root_set (NULL);
  g_remove (usage_file);
  g_remove (mountinfo);
  g_rmdir (self);
  g_rmdir (proc);
  g_rmdir (tmp);
}

/* this system's own, through statvfs: the root has a size */
static void
test_live (void)
{
  g_autoptr(GPtrArray) list = NULL;
  gboolean root = FALSE;

  load_root_set (NULL);
  list = load_fs_list (FALSE, NULL, NULL);
  for (guint i = 0; i < list->len; i++)
    {
      LoadFs *fs = list->pdata[i];

      g_assert_cmpuint (fs->used + fs->free, ==, fs->total);
      g_assert_cmpuint (fs->available, <=, fs->free);
      g_assert_cmpint (fs->percent, >=, 0);
      g_assert_cmpint (fs->percent, <=, 100);
      root |= !strcmp (fs->directory, "/");
    }
  /* (a build in a chroot may have no "/" of its own in mountinfo) */
  if (!root)
    g_test_message ("no / in this system's mountinfo");
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/load-fs/list", test_list);
  g_test_add_func ("/load-fs/all", test_all);
  g_test_add_func ("/load-fs/parts", test_parts);
  g_test_add_func ("/load-fs/fixture-usage", test_fixture_usage);
  g_test_add_func ("/load-fs/live", test_live);
  return g_test_run ();
}
