/* dictate-npu: see dictate-npu.h. */
#include "dictate-npu.h"

#include <gio/gunixsocketaddress.h>
#include <json-glib/json-glib.h>
#include <libsoup/soup.h>
#include <string.h>

#define DESCRIPTION     "npu.json"
#define TIMEOUT         60      /* seconds: a start of the service (about 3) and the longest request, behind another */

/* where the service listens when it is the system's and not the session's: a chip that only root may open, as the
 * Galaxy S10e's neural processor (npu/exynos9820) */
#define SYSTEM_SOCKET   "/run/vibeos-npu/api"

/* the chip's models that hear and speak: the languages, and the file that is there once the service has made it */
static const struct {
  const char *id, *file;
  gboolean voice;
  const char *title, *licence;
  const char *const languages[11];
} CHIP[] = {
  { DICTATE_NPU_HEARING, "hear.bin", FALSE, "FastConformer, 10 languages", "CC BY 4.0",
    { "be", "de", "en", "es", "fr", "hr", "it", "pl", "ru", "uk", NULL } },
  { DICTATE_NPU_RUSSIAN, DICTATE_NPU_VOICE_FILE, TRUE, "tiny-voca-ru voice",
    "Apache-2.0; stress data MIT; trained on synthetic speech (Qwen3-TTS), CC BY 4.0", { "ru", NULL } },
  { DICTATE_NPU_ENGLISH, DICTATE_NPU_VOICE_FILE, TRUE, "tiny-voca voice", "Apache-2.0", { "en", NULL } },
};

GSocketConnectable *
dictate_npu_address (void)
{
  g_autofree char *path = g_build_filename (g_get_user_runtime_dir (), "vibeos-npu", "api", NULL);
  gboolean system = !g_file_test (path, G_FILE_TEST_EXISTS) && g_file_test (SYSTEM_SOCKET, G_FILE_TEST_EXISTS);

  return G_SOCKET_CONNECTABLE (g_unix_socket_address_new (system ? SYSTEM_SOCKET : path));
}

static int
chip_index (const char *language, gboolean voice)
{
  for (guint i = 0; language && i < G_N_ELEMENTS (CHIP); i++)
    if (CHIP[i].voice == voice && g_strv_contains (CHIP[i].languages, language))
      return i;
  return -1;
}

const char *
dictate_npu_chip_id (const char *language, gboolean voice)
{
  int i = chip_index (language, voice);

  return i < 0 ? NULL : CHIP[i].id;
}

char *
dictate_npu_chip (const char *language, gboolean voice)
{
  int i = chip_index (language, voice);
  g_autofree char *dir = i < 0 ? NULL : g_build_filename (g_get_user_data_dir (), "vibeos-dictate", "npu", CHIP[i].id,
                                                           NULL);
  g_autofree char *file = dir ? g_build_filename (dir, CHIP[i].file, NULL) : NULL;

  return file && g_file_test (file, G_FILE_TEST_IS_REGULAR) ? g_steal_pointer (&dir) : NULL;
}

/* `dir` is one of the chip's, ready: its place in the table, else -1 */
static int
chip_of (const char *dir)
{
  g_autofree char *id = g_path_get_basename (dir), *above = g_path_get_dirname (dir);
  g_autofree char *kind = g_path_get_basename (above);

  for (guint i = 0; g_str_equal (kind, "npu") && i < G_N_ELEMENTS (CHIP); i++)
    if (g_str_equal (CHIP[i].id, id))
      {
        g_autofree char *file = g_build_filename (dir, CHIP[i].file, NULL);
        return g_file_test (file, G_FILE_TEST_IS_REGULAR) ? (int) i : -1;
      }
  return -1;
}

gboolean
dictate_npu_in (const char *dir)
{
  g_autofree char *path = g_build_filename (dir, DESCRIPTION, NULL);

  return g_file_test (path, G_FILE_TEST_IS_REGULAR) || chip_of (dir) >= 0;
}

void
dictate_npu_free (DictateNpu *self)
{
  if (!self)
    return;
  g_free (self->url);
  g_free (self->title);
  g_free (self->licence);
  g_free (self->voice);
  g_free (self->model);
  g_strfreev (self->voices);
  g_free (self);
}

/* `url` is one on the phone itself: the chip's service, whose socket it is, or 127.0.0.1 written out, so that no name
 * can lead elsewhere */
static gboolean
on_this_phone (const char *url)
{
  g_autoptr (GUri) uri = url ? g_uri_parse (url, G_URI_FLAGS_NONE, NULL) : NULL;

  if (!g_strcmp0 (url, DICTATE_NPU_CHIP_URL))
    return TRUE;
  return uri && g_str_equal (g_uri_get_scheme (uri), "http") && !g_uri_get_userinfo (uri) &&
         !g_strcmp0 (g_uri_get_host (uri), "127.0.0.1");
}

DictateNpu *
dictate_npu_read (const char *dir, GError **error)
{
  g_autofree char *path = g_build_filename (dir, DESCRIPTION, NULL);
  g_autoptr (JsonParser) parser = json_parser_new ();
  g_autoptr (DictateNpu) self = g_new0 (DictateNpu, 1);
  g_autofree char *url = NULL;
  JsonObject *o;
  int chip = chip_of (dir);

  if (chip >= 0)
    {
      static const char *const WHO[] = { "F", "M", NULL };

      self->url = g_strdup (DICTATE_NPU_CHIP_URL);
      self->title = g_strdup (CHIP[chip].title);
      self->licence = g_strdup (CHIP[chip].licence);
      self->voice = CHIP[chip].voice ? g_strdup (CHIP[chip].languages[0]) : NULL;
      self->voices = CHIP[chip].voice ? g_strdupv ((char **) WHO) : NULL;
      return g_steal_pointer (&self);
    }
  if (!json_parser_load_from_file (parser, path, error))
    return NULL;
  if (!json_parser_get_root (parser) || !JSON_NODE_HOLDS_OBJECT (json_parser_get_root (parser)))
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "%s: not an object", path);
      return NULL;
    }
  o = json_node_get_object (json_parser_get_root (parser));
  url = g_strdup (json_object_get_string_member_with_default (o, "url", NULL));
  if (!on_this_phone (url))
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED, "%s: the address is not this phone's own", path);
      return NULL;
    }
  while (g_str_has_suffix (url, "/"))
    url[strlen (url) - 1] = '\0';
  self->url = g_steal_pointer (&url);
  self->title = g_strdup (json_object_get_string_member_with_default (o, "title", NULL));
  self->licence = g_strdup (json_object_get_string_member_with_default (o, "licence", NULL));
  self->voice = g_strdup (json_object_get_string_member_with_default (o, "voice", NULL));
  self->model = g_strdup (json_object_get_string_member_with_default (o, "model", NULL));
  if (json_object_has_member (o, "voices") && JSON_NODE_HOLDS_ARRAY (json_object_get_member (o, "voices")))
    {
      JsonArray *names = json_object_get_array_member (o, "voices");
      guint n = json_array_get_length (names);

      self->voices = g_new0 (char *, n + 1);
      for (guint i = 0; i < n; i++)
        {
          JsonNode *name = json_array_get_element (names, i);
          gboolean text = JSON_NODE_HOLDS_VALUE (name) && json_node_get_value_type (name) == G_TYPE_STRING;

          self->voices[i] = g_strdup (text ? json_node_get_string (name) : "");
        }
    }
  return g_steal_pointer (&self);
}

GIOStream *
dictate_npu_wake (const DictateNpu *self)
{
  g_autoptr (GSocketClient) client = g_socket_client_new ();
  g_autoptr (GUri) uri = g_uri_parse (self->url, G_URI_FLAGS_NONE, NULL);
  g_autoptr (GSocketConnection) connection = NULL;
  g_autoptr (GSocketConnectable) chip = g_str_equal (self->url, DICTATE_NPU_CHIP_URL) ? dictate_npu_address () : NULL;
  static const char ASK[] = "GET /v1/models HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";

  /* systemd holds the socket and takes the connection at once; the service answers when it is there */
  g_socket_client_set_enable_proxy (client, FALSE);
  g_socket_client_set_timeout (client, 2);
  if (chip)
    connection = g_socket_client_connect (client, chip, NULL, NULL);
  else
    connection = uri ? g_socket_client_connect_to_host (client, "127.0.0.1", g_uri_get_port (uri), NULL, NULL) : NULL;
  if (connection)
    g_output_stream_write_all (g_io_stream_get_output_stream (G_IO_STREAM (connection)), ASK, strlen (ASK), NULL, NULL,
                               NULL);
  return (GIOStream *) g_steal_pointer (&connection);
}

/* `body` sent to `url`/`path`: the answer, or NULL with `error` */
static GBytes *
post (const DictateNpu *self, const char *path, const char *type, GBytes *body, GError **error)
{
  g_autofree char *url = g_strdup_printf ("%s/%s", self->url, path);
  g_autoptr (GMainContext) context = g_main_context_new ();
  g_autoptr (GSocketConnectable) chip = NULL;
  g_autoptr (SoupSession) session = NULL;
  g_autoptr (SoupMessage) message = soup_message_new (SOUP_METHOD_POST, url);
  g_autoptr (GBytes) answer = NULL;

  if (!message)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "%s is no address", url);
      return NULL;
    }
  /* a session of this thread's: the engine's and the voice's are not the main one. No proxy: it is the phone itself */
  g_main_context_push_thread_default (context);
  chip = g_str_equal (self->url, DICTATE_NPU_CHIP_URL) ? dictate_npu_address () : NULL;
  session = soup_session_new_with_options ("timeout", TIMEOUT, "proxy-resolver", NULL, "remote-connectable", chip,
                                           NULL);
  soup_message_set_request_body_from_bytes (message, type, body);
  soup_message_add_flags (message, SOUP_MESSAGE_NO_REDIRECT);
  answer = soup_session_send_and_read (session, message, NULL, error);
  if (answer && soup_message_get_status (message) != SOUP_STATUS_OK)
    {
      gboolean too_large = soup_message_get_status (message) == SOUP_STATUS_REQUEST_ENTITY_TOO_LARGE;

      g_set_error (error, G_IO_ERROR, too_large ? G_IO_ERROR_MESSAGE_TOO_LARGE : G_IO_ERROR_FAILED, "%s: %u %s",
                   url, soup_message_get_status (message), soup_message_get_reason_phrase (message));
      g_clear_pointer (&answer, g_bytes_unref);
    }
  g_clear_object (&session);
  g_main_context_pop_thread_default (context);
  return g_steal_pointer (&answer);
}

char *
dictate_npu_hear (const DictateNpu *self, const char *language, gboolean quick, const float *samples, guint n,
                  GError **error)
{
  /* (another service is not asked for what it may not know) */
  g_autofree char *path = language && g_str_equal (self->url, DICTATE_NPU_CHIP_URL)
                          ? g_strconcat ("audio/transcriptions?language=", language, quick ? "&quick=1" : NULL, NULL)
                          : g_strdup ("audio/transcriptions");
  gint16 *pcm = g_new (gint16, MAX (n, 1));
  g_autoptr (GBytes) body = NULL;
  g_autoptr (GBytes) answer = NULL;
  g_autoptr (JsonParser) parser = json_parser_new ();
  JsonNode *root;
  const char *text;

  for (guint i = 0; i < n; i++)
    pcm[i] = GINT16_TO_LE ((gint16) CLAMP (samples[i] * 32768.0f, -32768.0f, 32767.0f));
  body = g_bytes_new_take (pcm, n * sizeof *pcm);
  answer = post (self, path, "audio/L16;rate=16000;channels=1", body, error);
  if (!answer ||
      !json_parser_load_from_data (parser, g_bytes_get_data (answer, NULL), g_bytes_get_size (answer), error))
    return NULL;
  root = json_parser_get_root (parser);
  text = root && JSON_NODE_HOLDS_OBJECT (root)
         ? json_object_get_string_member_with_default (json_node_get_object (root), "text", NULL) : NULL;
  if (!text)
    {
      g_set_error (error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "%s: no text in the answer", self->url);
      return NULL;
    }
  return g_strstrip (g_strdup (text));
}

static void
add_numbers (JsonBuilder *b, const char *name, GArray *numbers)
{
  json_builder_set_member_name (b, name);
  json_builder_begin_array (b);
  for (guint i = 0; i < numbers->len; i++)
    json_builder_add_int_value (b, g_array_index (numbers, gint64, i));
  json_builder_end_array (b);
}

gboolean
dictate_npu_speak (const DictateNpu *self, gint64 speaker, GArray *ids, GArray *stress, double speed, GArray *out,
                   GError **error)
{
  g_autoptr (JsonBuilder) b = json_builder_new ();
  g_autoptr (JsonGenerator) generator = json_generator_new ();
  g_autoptr (JsonNode) root = NULL;
  g_autoptr (GBytes) body = NULL;
  g_autoptr (GBytes) answer = NULL;
  const guint8 *pcm;
  char *json;
  gsize length, had = out->len;

  json_builder_begin_object (b);
  json_builder_set_member_name (b, "voice");
  json_builder_add_string_value (b, self->voice ? self->voice : "");
  json_builder_set_member_name (b, "speaker");
  json_builder_add_int_value (b, speaker);
  json_builder_set_member_name (b, "speed");
  json_builder_add_double_value (b, CLAMP (speed, 0.25, 4.0));
  add_numbers (b, "tokens", ids);
  add_numbers (b, "stress", stress);
  json_builder_end_object (b);
  root = json_builder_get_root (b);
  json_generator_set_root (generator, root);
  json = json_generator_to_data (generator, &length);
  body = g_bytes_new_take (json, length);
  answer = post (self, "audio/speech", "application/json", body, error);
  if (!answer)
    return FALSE;
  pcm = g_bytes_get_data (answer, &length);
  g_array_set_size (out, had + length / 2);
  for (gsize i = 0; i < length / 2; i++)
    g_array_index (out, float, had + i) = (gint16) (pcm[2 * i] | pcm[2 * i + 1] << 8) / 32768.0f;
  return TRUE;
}
