/* What App Installer never removes, and what the user may (inst_job_protected_reason, the rule in inst-job.c), against
 * a made-up dpkg database (DPKG_ADMINDIR: a status file and the packages' file lists, as dpkg keeps them) read by
 * the real dpkg-query:
 *   - the apps from Software and the apps vibeos only recommends are removable: Car, Getit, OBD2, Heart Rate,
 *     Podcasts, Navi, Racer, Camera, ...;
 *   - VibeOS itself is not: vibeos, what its Depends names (read from the database: a different Depends moves the
 *     line), VibeOS's pieces that are no app, the device and kernel packages, its libraries and fonts; nor Settings,
 *     Software, App Installer, the Phone app, Messaging, the shell and session, Essential and required packages;
 *   - an uninstall, or an install, whose plan would also remove vibeos is refused (the demo's stand-in PackageKit,
 *     each case in a process of its own), and one whose plan takes another app with it is not. */
#include "inst-dpkg.h"
#include "inst-job.h"

#include <glib/gstdio.h>
#include <locale.h>

static char *admin;

/* the Depends of vibeos 1:0.3.2, as dpkg records it once installed */
#define CORE_DEPENDS "gnome-shell-extension-vibeos (= 1:0.3.2), vibeos-launcher (>= 1:0.3.2), " \
                     "vibeos-daemons (>= 1:0.3.2), vibeos-archive-keyring, vibeos-sounds (>= 1:0.3.2), " \
                     "vibeos-gallery (>= 1:0.3.2), vibeos-documents (>= 1:0.3.2), vibeos-notes (>= 1:0.3.2), " \
                     "vibeos-info (>= 1:0.3.2), vibeos-load (>= 1:0.3.2)"

typedef struct {
  const char *name;
  const char *files;   /* its file list, or NULL: none (a metapackage) */
  const char *extra;   /* more fields: "Essential: yes\n", "Depends: ...\n" */
} Fake;

static const Fake fakes[] = {
  /* the apps from Software (Navi since 0.3.0), the apps vibeos recommends, an app from elsewhere */
  { "vibeos-car", "/usr/bin/vibeos-car\n/usr/share/applications/vibeos.Car.desktop", NULL },
  { "vibeos-getit", "/usr/bin/vibeos-getit\n/usr/share/applications/vibeos.Getit.desktop", NULL },
  { "vibeos-obd2", "/usr/bin/vibeos-obd2\n/usr/share/applications/vibeos.Obd2.desktop", NULL },
  { "vibeos-heartrate", "/usr/bin/vibeos-heartrate\n/usr/share/applications/vibeos.HeartRate.desktop", NULL },
  { "vibeos-podcasts", "/usr/share/applications/vibeos.Podcasts.desktop", NULL },
  { "vibeos-navi", "/usr/share/applications/vibeos.Navi.desktop", NULL },
  { "vibeos-racer", "/usr/share/applications/vibeos.Racer.desktop", NULL },
  { "vibeos-camera", "/usr/share/applications/vibeos.Camera.desktop", NULL },
  { "vibeos-weather", "/usr/share/applications/vibeos.Weather.desktop", NULL },
  { "vibeos-browser", "/usr/share/applications/vibeos.Browser.desktop", NULL },
  { "vibeos-vibe", "/usr/share/applications/vibeos.Agent.desktop", NULL },
  { "org-example-notes", "/usr/share/applications/org.example.Notes.desktop", NULL },
  { "libvibeos-dev", "/usr/include/vibeos-1/vibeos.h", NULL },
  /* VibeOS itself and what its Depends names: the five apps every device has among them */
  { "vibeos", NULL, NULL },   /* its Depends: write_database's */
  { "gnome-shell-extension-vibeos", "/usr/share/gnome-shell/extensions/shell@vibeos/extension.js", NULL },
  { "vibeos-launcher", "/usr/bin/vibeos-launcher", NULL },
  { "vibeos-daemons", "/usr/sbin/vibeos-wakeup", NULL },
  { "vibeos-archive-keyring", "/usr/share/keyrings/vibeos-archive-keyring.gpg", NULL },
  { "vibeos-sounds", "/usr/share/sounds/vibeos", NULL },
  { "vibeos-gallery", "/usr/share/applications/vibeos.Gallery.desktop", NULL },
  { "vibeos-documents", "/usr/share/applications/vibeos.Documents.desktop", NULL },
  { "vibeos-notes", "/usr/share/applications/vibeos.Notes.desktop", NULL },
  { "vibeos-info", "/usr/share/applications/vibeos.Info.desktop", NULL },
  { "vibeos-load", "/usr/bin/vibeos-load\n/usr/share/applications/vibeos.Load.desktop", NULL },
  /* VibeOS's pieces that are no app, by what they install or by name */
  { "vibeos-session", "/usr/lib/systemd/system/vibeos.service", NULL },
  { "vibeos-sandbox", "/usr/bin/vibeos-sandbox", NULL },
  { "vibeos-iconpack-space", "/usr/share/vibeos-launcher/iconpacks/space", NULL },
  { "vibeos-device-s10e", "/usr/lib/firmware/s10e\n/usr/share/applications/vibeos.S10eTool.desktop", NULL },
  { "vibeos-kernel-s10e", NULL, "Depends: linux-image-6.12-s10e\n" },
  { "libvibeos-1-0", "/usr/lib/aarch64-linux-gnu/libvibeos-1.so.0", NULL },
  { "fonts-vibeos-sansflex", "/usr/share/fonts/truetype/vibeos/GoogleSansFlex.ttf", NULL },
  /* what puts apps back, and a phone's calls and texts */
  { "vibeos-settings", "/usr/share/applications/vibeos.Settings.desktop", NULL },
  { "vibeos-software", "/usr/share/applications/vibeos.Software.desktop", NULL },
  { "vibeos-installer", "/usr/share/applications/vibeos.Installer.desktop", NULL },
  { "vibeos-dialer", "/usr/share/applications/vibeos.Dialer.desktop", NULL },
  { "vibeos-messaging", "/usr/share/applications/vibeos.Messaging.desktop", NULL },
  /* the shell, and what the system cannot do without */
  { "gnome-shell", "/usr/bin/gnome-shell", NULL },
  { "dash", "/usr/bin/dash", "Essential: yes\n" },
  { "login", "/usr/bin/login", "Priority: required\n" },
};

/* writes dpkg's database for `fakes`, with vibeos's Depends `depends` (NULL: vibeos not installed) */
static void
write_database (const char *depends)
{
  g_autoptr (GString) status = g_string_new (NULL);
  g_autofree char *info = g_build_filename (admin, "info", NULL);
  g_autofree char *updates = g_build_filename (admin, "updates", NULL);
  g_autofree char *path = g_build_filename (admin, "status", NULL);

  g_assert_cmpint (g_mkdir_with_parents (info, 0755), ==, 0);
  g_assert_cmpint (g_mkdir_with_parents (updates, 0755), ==, 0);
  for (guint i = 0; i < G_N_ELEMENTS (fakes); i++)
    {
      const Fake *f = &fakes[i];
      gboolean vibeos = !g_strcmp0 (f->name, "vibeos");
      g_autofree char *list = g_strdup_printf ("%s/%s.list", info, f->name);
      g_autofree char *extra = vibeos && depends ? g_strdup_printf ("Depends: %s\n", depends) : g_strdup (f->extra);

      if (vibeos && !depends)
        continue;
      g_string_append_printf (status, "Package: %s\nStatus: install ok installed\n%sMaintainer: VibeOS tests\n"
                                      "Architecture: arm64\nVersion: 1:0.3.2\n%sDescription: %s\n\n",
                              f->name, extra && g_str_has_prefix (extra, "Priority:") ? "" : "Priority: optional\n",
                              extra ? extra : "", f->name);
      if (f->files)
        {
          /* (dpkg's lists end with a newline: dpkg-query gives up on one without) */
          g_autofree char *lines = g_strconcat (f->files, "\n", NULL);

          g_assert_true (g_file_set_contents (list, lines, -1, NULL));
        }
    }
  g_assert_true (g_file_set_contents (path, status->str, -1, NULL));
}

static gboolean
no_dpkg (void)
{
  g_autofree char *query = g_find_program_in_path ("dpkg-query");

  if (!query)
    g_test_skip ("no dpkg-query");
  return !query;
}

static void
assert_removable (const char *package)
{
  g_autofree char *reason = inst_job_protected_reason (package);

  if (reason)
    g_error ("%s is refused: %s", package, reason);
}

static void
assert_kept (const char *package, const char *reason)
{
  g_autofree char *got = inst_job_protected_reason (package);

  if (!got)
    g_error ("%s is removable", package);
  g_assert_cmpstr (got, ==, reason);
}

static void
test_depends (void)
{
  g_auto (GStrv) names = NULL;

  if (no_dpkg ())
    return;
  write_database (CORE_DEPENDS ", foo:any | bar (>= 2)");
  names = inst_dpkg_depends ("vibeos");
  g_assert_cmpstrv (names, ((const char *const[]) { "gnome-shell-extension-vibeos", "vibeos-launcher",
                                                    "vibeos-daemons", "vibeos-archive-keyring", "vibeos-sounds",
                                                    "vibeos-gallery", "vibeos-documents", "vibeos-notes",
                                                    "vibeos-info", "vibeos-load", "foo", "bar", NULL }));
  g_clear_pointer (&names, g_strfreev);
  names = inst_dpkg_depends ("vibeos-car");
  g_assert_cmpuint (g_strv_length (names), ==, 0);
  g_clear_pointer (&names, g_strfreev);
  names = inst_dpkg_depends ("not-installed-anywhere");
  g_assert_cmpuint (g_strv_length (names), ==, 0);
}

static void
test_removable (void)
{
  const char *apps[] = { "vibeos-car", "vibeos-getit", "vibeos-obd2", "vibeos-heartrate", "vibeos-podcasts",
                         "vibeos-navi", "vibeos-racer", "vibeos-camera", "vibeos-weather", "vibeos-browser",
                         "vibeos-vibe", "org-example-notes", "libvibeos-dev", NULL };

  if (no_dpkg ())
    return;
  write_database (CORE_DEPENDS);
  for (guint i = 0; apps[i]; i++)
    assert_removable (apps[i]);
}

static void
test_kept (void)
{
  const char *core[] = { "vibeos", "gnome-shell-extension-vibeos", "vibeos-launcher", "vibeos-daemons",
                         "vibeos-archive-keyring", "vibeos-sounds", "vibeos-gallery", "vibeos-documents",
                         "vibeos-notes", "vibeos-info", "vibeos-load", "vibeos-session", "vibeos-sandbox", "vibeos-iconpack-space",
                         "vibeos-device-s10e", "vibeos-kernel-s10e", "libvibeos-1-0", "fonts-vibeos-sansflex", NULL };

  if (no_dpkg ())
    return;
  write_database (CORE_DEPENDS);
  for (guint i = 0; core[i]; i++)
    {
      g_autofree char *reason = g_strdup_printf ("%s is part of VibeOS itself, so it stays installed.", core[i]);

      assert_kept (core[i], reason);
    }
  /* a device package is one whatever it installs; one not installed is no app either */
  assert_kept ("vibeos-device-mipad", "vibeos-device-mipad is part of VibeOS itself, so it stays installed.");
  assert_kept ("vibeos-settings", "vibeos-settings is what installs and uninstalls apps, so it stays installed.");
  assert_kept ("vibeos-software", "vibeos-software is what installs and uninstalls apps, so it stays installed.");
  assert_kept ("vibeos-installer", "vibeos-installer is what installs and uninstalls apps, so it stays installed.");
  assert_kept ("vibeos-dialer",
               "vibeos-dialer makes and answers the phone's calls and texts, so it stays installed.");
  assert_kept ("vibeos-messaging",
               "vibeos-messaging makes and answers the phone's calls and texts, so it stays installed.");
  assert_kept ("gnome-shell", "gnome-shell is part of the phone's shell and session.");
  assert_kept ("dash", "dash is essential: the system cannot work without it.");
  assert_kept ("login", "login is required by the system.");
}

/* the Depends is read from dpkg each time: no list in the code to go stale */
static void
test_depends_followed (void)
{
  if (no_dpkg ())
    return;
  /* a vibeos that depends on Car keeps it */
  write_database (CORE_DEPENDS ", vibeos-car (>= 1:0.3.2)");
  assert_kept ("vibeos-car", "vibeos-car is part of VibeOS itself, so it stays installed.");
  /* without vibeos installed, nothing needs the Gallery: it is an app like the others */
  write_database (NULL);
  assert_removable ("vibeos-gallery");
  assert_removable ("vibeos-car");
  assert_kept ("vibeos-launcher", "vibeos-launcher is part of VibeOS itself, so it stays installed.");
}

/* ---- the plan: what PackageKit's dry run would remove along (the demo's removes=) -------------------------------- */

typedef struct {
  GMainLoop *loop;
  gboolean   ready;
} Run;

static void
on_changed (InstJob *job, Run *run)
{
  if (inst_job_get_phase (job) == INST_PHASE_READY && !run->ready)
    {
      run->ready = TRUE;
      g_main_loop_quit (run->loop);
    }
}

static void
on_finished (InstJob *job, Run *run)
{
  g_main_loop_quit (run->loop);
}

/* the job until it waits for the user's yes (READY) or ends */
static InstJob *
run_job (InstJob *job, Run *run)
{
  run->loop = g_main_loop_new (NULL, FALSE);
  g_signal_connect (job, "changed", G_CALLBACK (on_changed), run);
  g_signal_connect (job, "finished", G_CALLBACK (on_finished), run);
  inst_job_prepare (job);
  /* (a refusal of the package itself comes at once, before the loop runs) */
  if (!inst_job_is_finished (job) && !run->ready)
    g_main_loop_run (run->loop);
  g_main_loop_unref (run->loop);
  return job;
}

static gboolean
in_subprocess (const char *path, const char *demo)
{
  g_auto (GStrv) envp = NULL;

  if (g_test_subprocess ())
    return FALSE;
  if (!no_dpkg ())
    {
      envp = g_environ_setenv (g_get_environ (), "VIBEOS_INSTALLER_DEMO", demo, TRUE);
      g_test_trap_subprocess_with_envp (path, (const char *const *) envp, 60 * G_USEC_PER_SEC,
                                        G_TEST_SUBPROCESS_INHERIT_STDERR);
      g_test_trap_assert_passed ();
    }
  return TRUE;
}

static void
test_plan_takes_vibeos (void)
{
  g_autoptr (InstJob) job = NULL;
  Run run = { 0 };

  if (in_subprocess ("/protect/plan-takes-vibeos", "package=vibeos-car,installed=1:0.3.2,removes=vibeos,delay=1"))
    return;
  write_database (CORE_DEPENDS);
  job = run_job (inst_job_new_remove ("vibeos-car"), &run);
  g_assert_false (run.ready);
  g_assert_cmpstr (inst_job_get_result (job), ==, "refused");
  g_assert_cmpstr (inst_job_get_text (job), ==,
                   "Uninstalling it would also remove vibeos. vibeos is part of VibeOS itself, so it stays installed.");
}

static void
test_plan_takes_app (void)
{
  g_autoptr (InstJob) job = NULL;
  Run run = { 0 };

  /* Car with Navi along: both the user's; the sheet names Navi and asks */
  if (in_subprocess ("/protect/plan-takes-app", "package=vibeos-car,installed=1:0.3.2,removes=vibeos-navi,delay=1"))
    return;
  write_database (CORE_DEPENDS);
  job = run_job (inst_job_new_remove ("vibeos-car"), &run);
  g_assert_true (run.ready);
  g_assert_null (inst_job_get_result (job));
  g_assert_cmpuint (inst_job_get_plan (job)->also_remove->len, ==, 1);
  g_assert_cmpstr (g_ptr_array_index (inst_job_get_plan (job)->also_remove, 0), ==, "vibeos-navi");
}

static void
test_getit_alone (void)
{
  g_autoptr (InstJob) job = NULL;
  Run run = { 0 };

  if (in_subprocess ("/protect/getit-alone", "package=vibeos-getit,installed=1:0.3.2,delay=1"))
    return;
  write_database (CORE_DEPENDS);
  job = run_job (inst_job_new_remove ("vibeos-getit"), &run);
  g_assert_true (run.ready);
  g_assert_null (inst_job_get_result (job));
}

static void
test_launcher_refused (void)
{
  g_autoptr (InstJob) job = NULL;
  Run run = { 0 };

  if (in_subprocess ("/protect/launcher-refused", "package=vibeos-launcher,installed=1:0.3.2,delay=1"))
    return;
  write_database (CORE_DEPENDS);
  job = run_job (inst_job_new_remove ("vibeos-launcher"), &run);
  g_assert_false (run.ready);
  g_assert_cmpstr (inst_job_get_result (job), ==, "refused");
  g_assert_cmpstr (inst_job_get_text (job), ==, "vibeos-launcher is part of VibeOS itself, so it stays installed.");
}

static void
test_install_takes_vibeos (void)
{
  g_autoptr (InstJob) job = NULL;
  Run run = { 0 };

  if (in_subprocess ("/protect/install-takes-vibeos", "package=meinblox,installed=no,removes=vibeos,delay=1"))
    return;
  write_database (CORE_DEPENDS);
  job = run_job (inst_job_new_package ("meinblox"), &run);
  g_assert_false (run.ready);
  g_assert_cmpstr (inst_job_get_result (job), ==, "refused");
  g_assert_cmpstr (inst_job_get_text (job), ==,
                   "Installing it would remove vibeos. vibeos is part of VibeOS itself, so it stays installed.");
}

static void
remove_tree (const char *path)
{
  g_autoptr (GDir) dir = g_dir_open (path, 0, NULL);
  const char *name;

  while (dir && (name = g_dir_read_name (dir)))
    {
      g_autofree char *child = g_build_filename (path, name, NULL);

      if (g_file_test (child, G_FILE_TEST_IS_DIR) && !g_file_test (child, G_FILE_TEST_IS_SYMLINK))
        remove_tree (child);
      else
        g_unlink (child);
    }
  g_rmdir (path);
}

int
main (int argc, char **argv)
{
  int status;

  setlocale (LC_ALL, "C");
  g_setenv ("LANGUAGE", "C", TRUE);
  g_test_init (&argc, &argv, NULL);
  admin = g_dir_make_tmp ("inst-protect-XXXXXX", NULL);
  g_assert_nonnull (admin);
  /* dpkg-query reads this database instead of the system's (dpkg's own variable) */
  g_setenv ("DPKG_ADMINDIR", admin, TRUE);
  g_test_add_func ("/protect/depends", test_depends);
  g_test_add_func ("/protect/removable", test_removable);
  g_test_add_func ("/protect/kept", test_kept);
  g_test_add_func ("/protect/depends-followed", test_depends_followed);
  g_test_add_func ("/protect/plan-takes-vibeos", test_plan_takes_vibeos);
  g_test_add_func ("/protect/plan-takes-app", test_plan_takes_app);
  g_test_add_func ("/protect/getit-alone", test_getit_alone);
  g_test_add_func ("/protect/launcher-refused", test_launcher_refused);
  g_test_add_func ("/protect/install-takes-vibeos", test_install_takes_vibeos);
  status = g_test_run ();
  remove_tree (admin);
  return status;
}
