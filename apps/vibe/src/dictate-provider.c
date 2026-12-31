#include "dictate-provider.h"

#include "dictate-npu.h"

#include <errno.h>
#include <glib/gstdio.h>
#include <string.h>

static const DictateProvider providers[] = {
  { "claude", "Claude", "Anthropic", "https://api.anthropic.com/v1", "platform.claude.com",
    "claude-opus-5-5", DICTATE_API_CLAUDE },
  { "openai", "OpenAI", "OpenAI", "https://api.openai.com/v1", "platform.openai.com", NULL, DICTATE_API_OPENAI },
  { "deepseek", "DeepSeek", "DeepSeek", "https://api.deepseek.com/v1", "platform.deepseek.com", NULL,
    DICTATE_API_OPENAI },
  { "zai", "GLM", "Z.ai", "https://api.z.ai/api/paas/v4", "z.ai", "glm-5.4", DICTATE_API_OPENAI },
  { "ds4", "DeepSeek 1214", "ds4-server", "http://127.0.0.1:8000/v1", NULL, "deepseek-v4.1-flash",
    DICTATE_API_OPENAI, TRUE },
  { "phone", "LFM3", "Liquid AI", "http://127.0.0.1:8000/v1", NULL, "lfm3-1.7b", DICTATE_API_OPENAI, TRUE, TRUE },
};

/* what the phone's own model says of itself, the user's before the system's; NULL where there is none */
static DictateNpu *
phone_model (void)
{
  g_autofree char *user = g_build_filename (g_get_user_data_dir (), "vibeos-dictate", "brain", NULL);
  DictateNpu *found = dictate_npu_in (user) ? dictate_npu_read (user, NULL) : NULL;

  for (const char *const *d = g_get_system_data_dirs (); *d && !found; d++)
    {
      g_autofree char *dir = g_build_filename (*d, "vibeos-dictate", "brain", NULL);

      if (dictate_npu_in (dir))
        found = dictate_npu_read (dir, NULL);
    }
  return found;
}

const DictateProvider *
dictate_providers (guint *n)
{
  *n = G_N_ELEMENTS (providers);
  return providers;
}

const DictateProvider *
dictate_provider_by_id (const char *id)
{
  for (guint i = 0; id && i < G_N_ELEMENTS (providers); i++)
    if (g_str_equal (providers[i].id, id))
      return &providers[i];
  return NULL;
}

gboolean
dictate_provider_offered (const DictateProvider *p)
{
  g_autoptr (DictateNpu) npu = p->phone ? phone_model () : NULL;

  return !p->phone || npu;
}

char *
dictate_provider_phone_model (void)
{
  g_autoptr (DictateNpu) npu = phone_model ();

  return npu ? g_strdup (npu->title ? npu->title : npu->model ? npu->model : "") : NULL;
}

/* one line of printable characters: it goes into an HTTP header or a JSON string */
static gboolean
value_is_clean (const char *value)
{
  if (strlen (value) > 512)
    return FALSE;
  for (const char *c = value; *c; c++)
    if ((guchar) *c <= 0x20 || (guchar) *c >= 0x7f)
      return FALSE;
  return TRUE;
}

static char *
config_path (void)
{
  return g_build_filename (g_get_user_config_dir (), "vibeos", "vibe.conf", NULL);
}

/* vibe.conf, empty when it is not there; `*broken` (or NULL): it is there and cannot be read */
static GKeyFile *
config_load (gboolean *broken)
{
  g_autofree char *path = config_path ();
  g_autoptr (GError) error = NULL;
  GKeyFile *file = g_key_file_new ();
  gboolean bad = !g_key_file_load_from_file (file, path, G_KEY_FILE_KEEP_COMMENTS, &error)
                 && !g_error_matches (error, G_FILE_ERROR, G_FILE_ERROR_NOENT);

  /* (the error's words may quote a line of the file, the key's among them: not logged) */
  if (bad)
    g_message ("provider: %s could not be read", path);
  if (broken)
    *broken = bad;
  return file;
}

/* `name` under [group], or NULL */
static char *
config_value (GKeyFile *file, const char *group, const char *name)
{
  g_autofree char *value = g_key_file_get_string (file, group, name, NULL);

  if (!value || !*g_strstrip (value) || !value_is_clean (value))
    return NULL;
  return g_steal_pointer (&value);
}

static const DictateProvider *
chosen_in (GKeyFile *file)
{
  g_autofree char *id = config_value (file, "chat", "provider");
  const DictateProvider *p = dictate_provider_by_id (id);

  if (id && !p && !g_str_equal (id, "vibeos"))
    g_message ("provider: vibe.conf names no provider Vibe knows, so VibeOS's server is used");
  return p;
}

/* the provider's own: its group's, or [chat]'s when it is the one chosen there */
static char *
own_value (const DictateProvider *p, const char *name)
{
  g_autoptr (GKeyFile) file = config_load (NULL);
  char *value = config_value (file, p->id, name);

  return !value && chosen_in (file) == p ? config_value (file, "chat", name) : value;
}

static gboolean
config_save (GKeyFile *file, gboolean broken, GError **error)
{
  g_autofree char *path = config_path ();
  g_autofree char *dir = g_path_get_dirname (path);
  g_autofree char *text = NULL;
  gsize length;

  if (g_mkdir_with_parents (dir, 0700) != 0)
    {
      g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (errno), "%s", g_strerror (errno));
      return FALSE;
    }
  /* what could not be read is kept beside it: there may be a key in it */
  if (broken)
    {
      g_autofree char *old = g_strconcat (path, ".old", NULL);

      if (g_rename (path, old) != 0)
        {
          g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (errno), "%s", g_strerror (errno));
          return FALSE;
        }
    }
  /* (one written by hand keeps the mode it has, which others may read) */
  else if (g_chmod (path, 0600) != 0 && errno != ENOENT)
    {
      g_set_error (error, G_FILE_ERROR, g_file_error_from_errno (errno), "%s", g_strerror (errno));
      return FALSE;
    }
  text = g_key_file_to_data (file, &length, NULL);
  /* made 0600 from the start, and moved into place whole */
  return g_file_set_contents_full (path, text, length, G_FILE_SET_CONTENTS_CONSISTENT, 0600, error);
}

/* [chat]'s own key, model and url to the group of the provider they are for, before another is chosen or they change */
static void
move_old_values (GKeyFile *file)
{
  static const char *const names[] = { "key", "model", "url" };
  const DictateProvider *p = chosen_in (file);

  for (guint i = 0; p && i < G_N_ELEMENTS (names); i++)
    {
      g_autofree char *old = config_value (file, "chat", names[i]);
      g_autofree char *new = config_value (file, p->id, names[i]);

      if (old && !new)
        g_key_file_set_string (file, p->id, names[i], old);
      g_key_file_remove_key (file, "chat", names[i], NULL);
    }
}

gboolean
dictate_provider_choose (const DictateProvider *p, GError **error)
{
  gboolean broken;
  g_autoptr (GKeyFile) file = config_load (&broken);

  move_old_values (file);
  g_key_file_set_string (file, "chat", "provider", p ? p->id : "vibeos");
  return config_save (file, broken, error);
}

gboolean
dictate_provider_set (const DictateProvider *p, const char *name, const char *value, GError **error)
{
  gboolean broken;
  g_autoptr (GKeyFile) file = config_load (&broken);
  g_autofree char *clean = g_strstrip (g_strdup (value ? value : ""));

  if (!value_is_clean (clean))
    {
      g_set_error_literal (error, G_FILE_ERROR, G_FILE_ERROR_INVAL, "not one line of letters, digits and signs");
      return FALSE;
    }
  move_old_values (file);
  if (*clean)
    g_key_file_set_string (file, p->id, name, clean);
  else
    g_key_file_remove_key (file, p->id, name, NULL);
  return config_save (file, broken, error);
}

char *
dictate_provider_clean_url (const char *typed)
{
  g_autofree char *value = g_strstrip (g_strdup (typed ? typed : ""));
  gboolean bare = !strstr (value, "://");
  g_autofree char *url = NULL;
  g_autoptr (GUri) uri = NULL;

  while (g_str_has_suffix (value, "/"))
    value[strlen (value) - 1] = '\0';
  if (!*value || !value_is_clean (value))
    return NULL;
  url = bare ? g_strconcat ("http://", value, NULL) : g_steal_pointer (&value);
  uri = g_uri_parse (url, G_URI_FLAGS_NONE, NULL);
  /* http or https, a host, and nothing that has no place in an API's base */
  if (!uri || (!g_str_equal (g_uri_get_scheme (uri), "http") && !g_str_equal (g_uri_get_scheme (uri), "https"))
      || !g_uri_get_host (uri) || !*g_uri_get_host (uri) || g_uri_get_userinfo (uri) || g_uri_get_query (uri)
      || g_uri_get_fragment (uri))
    return NULL;
  return g_uri_join (G_URI_FLAGS_NONE, g_uri_get_scheme (uri), NULL, g_uri_get_host (uri),
                     bare && g_uri_get_port (uri) < 0 ? 8000 : g_uri_get_port (uri),
                     *g_uri_get_path (uri) ? g_uri_get_path (uri) : "/v1", NULL, NULL);
}

char *
dictate_provider_url (const DictateProvider *p)
{
  g_autofree char *upper = g_ascii_strup (p->id, -1);
  g_autofree char *name = g_strdup_printf ("VIBE_%s_URL", upper);
  const char *env = g_getenv (name);

  if (env && *env)
    return g_strdup (env);
  /* (where the phone's own model is, only its package says, and only an address on the phone) */
  if (p->phone)
    {
      g_autoptr (DictateNpu) npu = phone_model ();

      return g_strdup (npu ? npu->url : p->url);
    }
  /* (a company's address is never the file's: its key would go wherever that points) */
  if (p->own)
    {
      g_autofree char *set = own_value (p, "url");
      char *url = set ? dictate_provider_clean_url (set) : NULL;

      if (url)
        return url;
      if (set)
        g_message ("provider: the url in vibe.conf is no server's address, so the usual one is used");
    }
  return g_strdup (p->url);
}

const DictateProvider *
dictate_provider_for_url (const char *url)
{
  for (guint i = 0; url && i < G_N_ELEMENTS (providers); i++)
    {
      g_autofree char *base = NULL;
      gsize n;

      /* another server may be at the usual address of one's own: it is that only when vibe.conf says so */
      if (providers[i].own && dictate_provider_chosen () != &providers[i])
        continue;
      base = dictate_provider_url (&providers[i]);
      n = strlen (base);
      /* the base itself, or something under it: never another host that merely starts the same way */
      if (!strncmp (url, base, n) && (url[n] == '\0' || url[n] == '/'))
        return &providers[i];
    }
  return NULL;
}

const DictateProvider *
dictate_provider_chosen (void)
{
  g_autoptr (GKeyFile) file = config_load (NULL);

  return chosen_in (file);
}

char *
dictate_provider_key (const DictateProvider *p)
{
  return p->phone ? NULL : own_value (p, "key");
}

char *
dictate_provider_model (const DictateProvider *p)
{
  g_autoptr (DictateNpu) npu = p->phone ? phone_model () : NULL;
  char *model = p->phone ? g_strdup (npu ? npu->model : NULL) : own_value (p, "model");

  return model ? model : g_strdup (p->model);
}

char *
dictate_provider_session (const DictateProvider *p)
{
  g_autofree char *set = p->own && !p->phone ? own_value (p, "session") : NULL;

  if (!p->own || p->phone)
    return NULL;
  return set && *set >= '1' && *set < '1' + DICTATE_PROVIDER_SESSIONS && !set[1] ? g_steal_pointer (&set)
                                                                                 : g_strdup ("1");
}

gboolean
dictate_provider_ready (const DictateProvider *p)
{
  g_autofree char *key = dictate_provider_key (p);
  g_autofree char *model = dictate_provider_model (p);

  return (key || p->own) && model && dictate_provider_offered (p);
}

DictateThinking
dictate_provider_thinking (const DictateProvider *p, const char *model)
{
  if (p->own)
    return DICTATE_THINKING_OFF;
  if (g_str_equal (p->id, "zai"))
    {
      /* (docs.z.ai, thinking mode.) These can be told not to think; the newer ones always do, and one not known yet
       * is taken to: told not to, it would think all the same, and out of tokens say nothing */
      static const char *const can_stop[] = { "glm-5.2", "glm-5.1", "glm-5", "glm-4.7", "glm-4.6" };

      for (guint i = 0; model && i < G_N_ELEMENTS (can_stop); i++)
        if (g_str_equal (model, can_stop[i]))
          return DICTATE_THINKING_OFF;
      return DICTATE_THINKING_LOW;
    }
  return DICTATE_THINKING_DEFAULT;
}
