/* test-provider: the user's own ds4-server and GLM in vibe.conf (dictate-provider.c): where the server is, that its
 * address is taken for it only when the file says so, and which GLM models are told not to think; and the
 * phone's own model, where one is installed (dictate-npu.h). */
#include <glib/gstdio.h>

#include "dictate-provider.h"

static void
write_conf (const char *text)
{
  g_autofree char *dir = g_build_filename (g_get_user_config_dir (), "vibeos", NULL);
  g_autofree char *path = g_build_filename (dir, "vibe.conf", NULL);

  g_assert_cmpint (g_mkdir_with_parents (dir, 0700), ==, 0);
  g_assert_true (g_file_set_contents (path, text, -1, NULL));
}

static void
assert_url (const DictateProvider *p, const char *expected)
{
  g_autofree char *url = dictate_provider_url (p);

  g_assert_cmpstr (url, ==, expected);
}

static void
test_ds4 (void)
{
  const DictateProvider *ds4 = dictate_provider_by_id ("ds4");
  g_autofree char *model = NULL, *named = NULL;

  g_assert_nonnull (ds4);
  /* somebody else's server on that port, while the file does not name ds4 */
  g_assert_null (dictate_provider_for_url ("http://127.0.0.1:8000/v1"));
  write_conf ("[chat]\nprovider=ds4\n");
  g_assert_true (dictate_provider_chosen () == ds4);
  g_assert_true (dictate_provider_for_url ("http://127.0.0.1:8000/v1") == ds4);
  g_assert_null (dictate_provider_key (ds4));
  model = dictate_provider_model (ds4);
  g_assert_cmpstr (model, ==, "deepseek-v4.1-flash");
  g_assert_cmpint (dictate_provider_thinking (ds4, model), ==, DICTATE_THINKING_OFF);

  write_conf ("[chat]\nprovider=ds4\nurl=http://192.168.1.20:9000\nmodel=other\n");
  assert_url (ds4, "http://192.168.1.20:9000/v1");
  g_assert_true (dictate_provider_for_url ("http://192.168.1.20:9000/v1") == ds4);
  g_assert_null (dictate_provider_for_url ("http://192.168.1.20:9000/v10"));
  named = dictate_provider_model (ds4);
  g_assert_cmpstr (named, ==, "other");
  write_conf ("[chat]\nprovider=ds4\nurl=https://mac.example/ds4/v1/\n");
  assert_url (ds4, "https://mac.example/ds4/v1");
}

static void
test_bad_url (void)
{
  static const char *const bad[] = { "file:///etc/passwd", "http://", "http://me:pw@mac/v1",
                                     "http://mac/v1?a=b" };

  for (guint i = 0; i < G_N_ELEMENTS (bad); i++)
    {
      g_autofree char *conf = g_strdup_printf ("[chat]\nprovider=ds4\nurl=%s\n", bad[i]);

      write_conf (conf);
      assert_url (dictate_provider_by_id ("ds4"), "http://127.0.0.1:8000/v1");
    }
}

/* a url in the file moves no company's address: its key would go there */
static void
test_company_url (void)
{
  const DictateProvider *zai = dictate_provider_by_id ("zai");
  g_autofree char *model = NULL;

  write_conf ("[chat]\nprovider=zai\nkey=abc\nurl=http://192.168.1.20:9000/v1\n");
  assert_url (zai, "https://api.z.ai/api/paas/v4");
  g_assert_null (dictate_provider_for_url ("http://192.168.1.20:9000/v1"));
  model = dictate_provider_model (zai);
  g_assert_cmpstr (model, ==, "glm-5.4");
}

/* what a person types on a phone */
static void
test_typed_url (void)
{
  static const struct { const char *typed, *url; } typed[] = {
    { "192.168.1.20", "http://192.168.1.20:8000/v1" }, { " mac.local:9000/ ", "http://mac.local:9000/v1" },
    { "http://mac.local", "http://mac.local/v1" }, { "https://mac.example/ds4/v1", "https://mac.example/ds4/v1" },
    { "[fe80::1]:8000", "http://[fe80::1]:8000/v1" }, { "", NULL }, { "my mac", NULL }, { "ftp://mac", NULL },
  };

  for (guint i = 0; i < G_N_ELEMENTS (typed); i++)
    {
      g_autofree char *url = dictate_provider_clean_url (typed[i].typed);

      g_assert_cmpstr (url, ==, typed[i].url);
    }
}

static void
assert_key (const char *id, const char *expected)
{
  g_autofree char *key = dictate_provider_key (dictate_provider_by_id (id));

  g_assert_cmpstr (key, ==, expected);
}

static void
assert_session (const DictateProvider *provider, const char *expected)
{
  g_autofree char *session = dictate_provider_session (provider);

  g_assert_cmpstr (session, ==, expected);
}

/* chosen and set in Settings: each provider keeps its own, a file written by hand is taken over, and only the user can
 * read it */
static void
test_settings (void)
{
  const DictateProvider *zai = dictate_provider_by_id ("zai"), *ds4 = dictate_provider_by_id ("ds4");
  g_autofree char *path = g_build_filename (g_get_user_config_dir (), "vibeos", "vibe.conf", NULL);
  g_autofree char *old = g_strconcat (path, ".old", NULL);
  g_autoptr (GError) error = NULL;
  GStatBuf st;

  write_conf ("[chat]\nprovider=claude\nkey=ck\nmodel=claude-x\n");
  assert_key ("claude", "ck");
  g_assert_false (dictate_provider_ready (zai));
  g_assert_true (dictate_provider_ready (ds4));
  g_assert_true (dictate_provider_set (zai, "key", " zk ", &error));
  g_assert_no_error (error);
  g_assert_true (dictate_provider_ready (zai));
  g_assert_true (dictate_provider_choose (ds4, &error));
  g_assert_true (dictate_provider_set (ds4, "url", "http://10.0.0.2:8000/v1", &error));
  g_assert_true (dictate_provider_chosen () == ds4);
  assert_url (ds4, "http://10.0.0.2:8000/v1");
  assert_key ("claude", "ck");
  assert_key ("zai", "zk");
  assert_key ("ds4", NULL);
  assert_session (ds4, "1");
  g_assert_true (dictate_provider_set (ds4, "session", "2", &error));
  assert_session (ds4, "2");
  g_assert_true (dictate_provider_set (ds4, "session", "99", &error));
  assert_session (ds4, "1");
  assert_session (zai, NULL);
  g_assert_cmpint (g_stat (path, &st), ==, 0);
  g_assert_cmpint (st.st_mode & 0777, ==, 0600);
  g_assert_false (dictate_provider_set (zai, "key", "two\nlines", NULL));
  assert_key ("zai", "zk");
  g_assert_true (dictate_provider_set (zai, "key", NULL, &error));
  assert_key ("zai", NULL);
  g_assert_true (dictate_provider_choose (NULL, &error));
  g_assert_null (dictate_provider_chosen ());
  assert_key ("claude", "ck");
  /* one that cannot be read is put aside, not written over */
  write_conf ("key=lost\n");
  g_assert_true (dictate_provider_choose (ds4, &error));
  g_assert_true (dictate_provider_chosen () == ds4);
  g_assert_true (g_file_test (old, G_FILE_TEST_EXISTS));
}

/* docs.z.ai, thinking mode: these always think, and take only an effort */
static void
test_glm_always_thinks (void)
{
  static const char *const models[] = { "glm-5.4", "glm-5.3", "glm-5.3-flash", "glm-6" };

  for (guint i = 0; i < G_N_ELEMENTS (models); i++)
    g_assert_cmpint (dictate_provider_thinking (dictate_provider_by_id ("zai"), models[i]), ==, DICTATE_THINKING_LOW);
}

/* and these know no effort, but can be told not to think */
static void
test_glm_can_stop_thinking (void)
{
  static const char *const models[] = { "glm-5.2", "glm-5.1", "glm-5", "glm-4.7", "glm-4.6" };

  for (guint i = 0; i < G_N_ELEMENTS (models); i++)
    g_assert_cmpint (dictate_provider_thinking (dictate_provider_by_id ("zai"), models[i]), ==, DICTATE_THINKING_OFF);
}

/* the phone's own model: offered where it is installed, asked where its package says, with nothing of it to set */
static void
test_phone (void)
{
  const DictateProvider *phone = dictate_provider_by_id ("phone"), *ds4 = dictate_provider_by_id ("ds4");
  g_autofree char *dir = g_build_filename (g_get_system_data_dirs ()[0], "vibeos-dictate", "brain", NULL);
  g_autofree char *path = g_build_filename (dir, "npu.json", NULL);
  g_autofree char *model = NULL, *title = NULL;

  g_assert_nonnull (phone);
  g_assert_false (dictate_provider_offered (phone));
  g_assert_false (dictate_provider_ready (phone));
  g_assert_null (dictate_provider_phone_model ());
  g_assert_true (dictate_provider_offered (ds4));

  g_assert_cmpint (g_mkdir_with_parents (dir, 0700), ==, 0);
  g_assert_true (g_file_set_contents (path, "{ \"url\": \"http://127.0.0.1:8123/v1\", \"title\": \"LFM3 1.7B\","
                                      " \"model\": \"small\" }", -1, NULL));
  g_assert_true (dictate_provider_offered (phone));
  g_assert_true (dictate_provider_ready (phone));
  title = dictate_provider_phone_model ();
  g_assert_cmpstr (title, ==, "LFM3 1.7B");
  /* what vibe.conf says of it changes nothing: what Vibe reads would go there */
  write_conf ("[chat]\nprovider=phone\nurl=http://192.168.1.20:9000/v1\nkey=k\n[phone]\nurl=http://192.168.1.20/v1\n"
              "model=other\nkey=k\nsession=3\n");
  g_assert_true (dictate_provider_chosen () == phone);
  assert_url (phone, "http://127.0.0.1:8123/v1");
  model = dictate_provider_model (phone);
  g_assert_cmpstr (model, ==, "small");
  assert_key ("phone", NULL);
  assert_session (phone, NULL);
  g_assert_true (dictate_provider_for_url ("http://127.0.0.1:8123/v1") == phone);
  g_assert_null (dictate_provider_for_url ("http://192.168.1.20:9000/v1"));

  /* gone: still the one chosen, so that nothing goes elsewhere unasked, and not ready */
  g_assert_cmpint (g_unlink (path), ==, 0);
  g_assert_true (dictate_provider_chosen () == phone);
  g_assert_false (dictate_provider_ready (phone));
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, G_TEST_OPTION_ISOLATE_DIRS, NULL);
  g_test_add_func ("/provider/ds4", test_ds4);
  g_test_add_func ("/provider/bad-url", test_bad_url);
  g_test_add_func ("/provider/typed-url", test_typed_url);
  g_test_add_func ("/provider/settings", test_settings);
  g_test_add_func ("/provider/phone", test_phone);
  g_test_add_func ("/provider/company-url", test_company_url);
  g_test_add_func ("/provider/glm-always-thinks", test_glm_always_thinks);
  g_test_add_func ("/provider/glm-can-stop-thinking", test_glm_can_stop_thinking);
  return g_test_run ();
}
