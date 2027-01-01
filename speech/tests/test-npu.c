/* test-npu: hearing and speaking on the neural processor (dictate-npu.h) without one: what npu.json may say, English's
 * tokens, and the requests, answered by a stand-in of the service on an address of this machine's. */
#include "dictate-en.h"
#include "dictate-npu.h"

#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <libsoup/soup.h>
#include <string.h>

static DictateNpu *
read_text (const char *text, GError **error)
{
  g_autofree char *dir = g_dir_make_tmp ("npu-XXXXXX", NULL);
  g_autofree char *path = g_build_filename (dir, "npu.json", NULL);
  DictateNpu *npu;

  g_assert_false (dictate_npu_in (dir));
  g_assert_true (g_file_set_contents (path, text, -1, NULL));
  g_assert_true (dictate_npu_in (dir));
  npu = dictate_npu_read (dir, error);
  g_unlink (path);
  g_rmdir (dir);
  return npu;
}

/* the microphone and the texts go to the phone itself, whatever the file says */
static void
test_address (void)
{
  static const char *const ELSEWHERE[] = {
    "{ \"url\": \"http://192.168.1.2:8000/v1\" }", "{ \"url\": \"https://example.org/v1\" }",
    "{ \"url\": \"http://localhost:8000/v1\" }", "{ \"url\": \"http://127.0.0.1.example.org/v1\" }",
    "{ \"url\": \"http://127.0.0.1@example.org/v1\" }", "{ \"url\": \"http://vibeos-npu.example.org/v1\" }",
    "{ \"url\": \"http://vibeos-npu/v1/elsewhere\" }", "{ \"url\": \"file:///v1\" }", "{ \"url\": 7 }",
    "{ \"title\": \"no address\" }", "[]", "",
  };
  g_autoptr (DictateNpu) npu = read_text ("{ \"url\": \"http://127.0.0.1:8000/v1/\", \"title\": \"T\","
                                          "  \"voice\": \"ru\", \"voices\": [\"F\", \"M\"] }", NULL);

  g_assert_nonnull (npu);
  g_assert_cmpstr (npu->url, ==, "http://127.0.0.1:8000/v1");
  g_assert_cmpstr (npu->title, ==, "T");
  g_assert_null (npu->licence);
  g_assert_cmpstr (npu->voice, ==, "ru");
  g_assert_cmpuint (g_strv_length (npu->voices), ==, 2);
  /* the chip's own service, by the name its socket goes by */
  {
    g_autoptr (DictateNpu) chip = read_text ("{ \"url\": \"" DICTATE_NPU_CHIP_URL "\" }", NULL);

    g_assert_nonnull (chip);
    g_assert_cmpstr (chip->url, ==, DICTATE_NPU_CHIP_URL);
  }
  for (guint i = 0; i < G_N_ELEMENTS (ELSEWHERE); i++)
    {
      g_autoptr (GError) error = NULL;

      g_assert_null (read_text (ELSEWHERE[i], &error));
      g_assert_nonnull (error);
    }
}

/* the tokens of `ipa`'s utterances, written out: 1 and 2 before a stressed one, utterances on lines */
static char *
written (const char *ipa, guint most)
{
  g_autoptr (GArray) ids = g_array_new (FALSE, FALSE, sizeof (gint64));
  g_autoptr (GArray) stress = g_array_new (FALSE, FALSE, sizeof (gint64));
  GString *out = g_string_new (NULL);
  const char *const *symbols;
  guint n;

  symbols = dictate_en_symbols (&n);
  g_assert_cmpuint (n, ==, 76);
  while (dictate_en_next (&ipa, most, ids, stress))
    {
      g_assert_cmpuint (ids->len, ==, stress->len);
      g_assert_cmpuint (ids->len, <=, most);
      for (guint i = 0; i < ids->len; i++)
        {
          gint64 how = g_array_index (stress, gint64, i);

          g_string_append_printf (out, "%s%s%s", i ? " " : "", how == 1 ? "1" : how == 2 ? "2" : "",
                                  symbols[g_array_index (ids, gint64, i)]);
        }
      g_string_append_c (out, '\n');
    }
  return g_string_free (out, FALSE);
}

static void
test_english (void)
{
  struct { const char *ipa, *tokens; guint most; } const TEXTS[] = {
    /* a phoneme of several letters is one token, a word's t and ʃ that only stand together are two */
    { "nˈa^ɪtʃɜːt, d^ʒˈʌd^ʒ.", "<bos> n 1aɪ t ʃ ɜː t , dʒ 1ʌ dʒ . <eos>\n", 500 },
    { "fˈa^ɪ^ɚ fˈɔː^ɹs bˈʌʔn̩ lˈɪɾə^l mˌiː", "<bos> f 1aɪɚ <sp> f 1ɔːɹ s <sp> b 1ʌ ʔ n̩ <sp> l 1ɪ ɾ əl <sp> m 2iː . <eos>\n",
      500 },
    /* sentences are utterances; marks without words, and after others, say nothing */
    { ". ˈa^ɪ? !, nˈo^ʊ:", "<bos> 1aɪ ? <eos>\n<bos> n 1oʊ : <eos>\n", 500 },
    /* a word of another language, whose name is not said, by the nearest sounds */
    { "(ru)lˈox(en-us)", "<bos> l 1ɔ k . <eos>\n", 500 },
    /* a long sentence is cut after a clause, else after a word */
    { "ɪt, ɪt ɪt", "<bos> ɪ t , <eos>\n<bos> ɪ t , <eos>\n<bos> ɪ t . <eos>\n", 8 },
    { "", "", 500 }, { " .,", "", 500 },
  };

  for (guint i = 0; i < G_N_ELEMENTS (TEXTS); i++)
    {
      g_autofree char *tokens = written (TEXTS[i].ipa, TEXTS[i].most);
      g_assert_cmpstr (tokens, ==, TEXTS[i].tokens);
    }
}

/* the service, and what it was asked */
typedef struct {
  DictateNpu npu;
  GMainLoop *loop;
  GString *asked;
} Service;

static void
answer (SoupServer *server, SoupServerMessage *message, const char *path, GHashTable *query, gpointer data)
{
  Service *service = data;
  SoupMessageBody *body = soup_server_message_get_request_body (message);
  g_autoptr (GBytes) bytes = soup_message_body_flatten (body);
  static const gint16 SOUND[] = { 0, 16384, -32768 };

  if (g_str_equal (path, "/v1/audio/transcriptions"))
    {
      const gint16 *pcm = g_bytes_get_data (bytes, NULL);

      g_string_append_printf (service->asked, "%zu samples, %d %d %d\n", g_bytes_get_size (bytes) / 2,
                              GINT16_FROM_LE (pcm[0]), GINT16_FROM_LE (pcm[1]), GINT16_FROM_LE (pcm[2]));
      soup_server_message_set_response (message, "application/json", SOUP_MEMORY_STATIC, "{\"text\": \" Привет. \"}",
                                        strlen ("{\"text\": \" Привет. \"}"));
      soup_server_message_set_status (message, SOUP_STATUS_OK, NULL);
      return;
    }
  g_string_append_len (service->asked, g_bytes_get_data (bytes, NULL), g_bytes_get_size (bytes));
  g_string_append_c (service->asked, '\n');
  if (strstr (service->asked->str, "\"tokens\":[1,99,2]"))
    {
      soup_server_message_set_status (message, SOUP_STATUS_REQUEST_ENTITY_TOO_LARGE, NULL);
      return;
    }
  soup_server_message_set_response (message, "audio/L16;rate=24000", SOUP_MEMORY_STATIC, (const char *) SOUND,
                                    sizeof SOUND);
  soup_server_message_set_status (message, SOUP_STATUS_OK, NULL);
}

/* what an engine's thread asks, which waits for the answers (g_assert does not work off the main thread in itself: the
 * results are looked at there) */
typedef struct {
  Service *service;
  char *text;
  GArray *sound;
  gboolean spoke, spoke_long, woken;
  GError *error;
} Asked;

static gboolean
finished (gpointer loop)
{
  g_main_loop_quit (loop);
  return G_SOURCE_REMOVE;
}

static gpointer
ask (gpointer data)
{
  Asked *asked = data;
  static const float HEARD[] = { 0.0f, 0.5f, -2.0f };
  gint64 numbers[] = { 1, 17, 2, 0, 1, 0, 1, 99, 2 };
  g_autoptr (GArray) ids = g_array_new (FALSE, FALSE, sizeof (gint64));
  g_autoptr (GArray) stress = g_array_new (FALSE, FALSE, sizeof (gint64));
  g_autoptr (GIOStream) awake = dictate_npu_wake (&asked->service->npu);

  asked->woken = awake != NULL;
  asked->text = dictate_npu_hear (&asked->service->npu, "ru", FALSE, HEARD, 3, NULL);
  g_array_append_vals (ids, numbers, 3);
  g_array_append_vals (stress, numbers + 3, 3);
  asked->spoke = dictate_npu_speak (&asked->service->npu, 1, ids, stress, 1.5, asked->sound, NULL);
  g_array_set_size (ids, 0);
  g_array_append_vals (ids, numbers + 6, 3);
  asked->spoke_long = dictate_npu_speak (&asked->service->npu, 1, ids, stress, 1, asked->sound, &asked->error);
  g_main_context_invoke (NULL, finished, asked->service->loop);
  return NULL;
}

static void
test_requests (void)
{
  g_autoptr (SoupServer) server = soup_server_new (NULL, NULL);
  g_autoptr (GError) error = NULL;
  g_autoptr (JsonParser) parser = json_parser_new ();
  Service service = { .npu = { .voice = (char *) "ru" }, .loop = g_main_loop_new (NULL, FALSE),
                      .asked = g_string_new (NULL) };
  Asked asked = { .service = &service, .sound = g_array_new (FALSE, FALSE, sizeof (float)) };
  g_auto (GStrv) lines = NULL;
  GSList *uris;
  JsonObject *o;

  soup_server_add_handler (server, "/v1/audio", answer, &service, NULL);
  g_assert_true (soup_server_listen_local (server, 0, SOUP_SERVER_LISTEN_IPV4_ONLY, &error));
  uris = soup_server_get_uris (server);
  service.npu.url = g_strdup_printf ("http://127.0.0.1:%d/v1", g_uri_get_port (uris->data));
  g_slist_free_full (uris, (GDestroyNotify) g_uri_unref);
  {
    GThread *thread = g_thread_new ("ask", ask, &asked);
    g_main_loop_run (service.loop);
    g_thread_join (thread);
  }
  g_assert_true (asked.woken);
  g_assert_cmpstr (asked.text, ==, "Привет.");
  g_assert_true (asked.spoke);
  g_assert_cmpuint (asked.sound->len, ==, 3);
  g_assert_cmpfloat (g_array_index (asked.sound, float, 1), ==, 0.5f);
  g_assert_cmpfloat (g_array_index (asked.sound, float, 2), ==, -1.0f);
  /* too long for one utterance: said as such, for the voice to read it in parts */
  g_assert_false (asked.spoke_long);
  g_assert_error (asked.error, G_IO_ERROR, G_IO_ERROR_MESSAGE_TOO_LARGE);

  lines = g_strsplit (service.asked->str, "\n", -1);
  g_assert_cmpstr (lines[0], ==, "3 samples, 0 16384 -32768");
  g_assert_true (json_parser_load_from_data (parser, lines[1], -1, NULL));
  o = json_node_get_object (json_parser_get_root (parser));
  g_assert_cmpstr (json_object_get_string_member (o, "voice"), ==, "ru");
  g_assert_cmpint (json_object_get_int_member (o, "speaker"), ==, 1);
  g_assert_cmpfloat (json_object_get_double_member (o, "speed"), ==, 1.5);
  g_assert_cmpint (json_array_get_int_element (json_object_get_array_member (o, "tokens"), 1), ==, 17);
  g_assert_cmpint (json_array_get_int_element (json_object_get_array_member (o, "stress"), 1), ==, 1);

  g_clear_error (&asked.error);
  g_free (asked.text);
  g_array_unref (asked.sound);
  g_string_free (service.asked, TRUE);
  g_free (service.npu.url);
  g_main_loop_unref (service.loop);
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/npu/address", test_address);
  g_test_add_func ("/npu/english", test_english);
  g_test_add_func ("/npu/requests", test_requests);
  return g_test_run ();
}
