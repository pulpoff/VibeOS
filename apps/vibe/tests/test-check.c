/* test-check: the connection's test (dictate-check.c), against a stand-in for each kind of server a wrong address, a
 * wrong key or another program can turn out to be. The first part of the path says which. */
#include <glib/gstdio.h>
#include <libsoup/soup.h>
#include <string.h>

#include "dictate-check.h"
#include "dictate-device.h"
#include "dictate-remote.h"

/* dictate-brain.c's, which needs llama.cpp */
G_DEFINE_QUARK (dictate-brain-error-quark, dictate_brain_error)

#define EV(json) "data: " json "\n\n"
#define DONE     "data: [DONE]\n\n"
/* ds4-server's stream: comments while it reads, the role first, the count of tokens last with no choices */
static const char WORDS[] =
  ": prefill\n\n"
  EV ("{\"id\":\"c1\",\"object\":\"chat.completion.chunk\",\"choices\":[{\"index\":0,\"delta\":{\"role\":\"assistant\"},\"finish_reason\":null}]}")
  EV ("{\"choices\":[{\"index\":0,\"delta\":{\"content\":\"rea\"},\"finish_reason\":null}]}")
  EV ("{\"choices\":[{\"index\":0,\"delta\":{\"content\":\"dy\"},\"finish_reason\":null}]}")
  EV ("{\"choices\":[{\"index\":0,\"delta\":{},\"finish_reason\":\"stop\"}]}")
  EV ("{\"choices\":[],\"usage\":{\"prompt_tokens\":9,\"completion_tokens\":2}}") DONE;
static const char CALLS[] =
  EV ("{\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"a\",\"type\":\"function\",\"function\":{\"name\":\"connection_test\",\"arguments\":\"\"}}]}}]}")
  EV ("{\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{\"arguments\":\"{\\\"word\\\":\"}}]}}]}")
  EV ("{\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{\"arguments\":\"\\\"ready\\\"}\"}}]}}]}") DONE;
static const char THINKS[] = EV ("{\"choices\":[{\"delta\":{\"reasoning_content\":\"Hm\"}}]}") DONE;
static const char CUT[] = EV ("{\"choices\":[{\"delta\":{\"content\":\"rea\"}}]}");
static const char ODD[] = EV ("{\"type\":\"response.output_text.delta\",\"delta\":\"ready\"}") DONE;
static const char CLAUDE_WORDS[] =
  EV ("{\"type\":\"message_start\",\"message\":{\"usage\":{\"input_tokens\":12}}}")
  EV ("{\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}")
  EV ("{\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"text_delta\",\"text\":\"ready\"}}")
  EV ("{\"type\":\"content_block_stop\",\"index\":0}")
  EV ("{\"type\":\"message_delta\",\"delta\":{\"stop_reason\":\"end_turn\"},\"usage\":{\"output_tokens\":1}}")
  EV ("{\"type\":\"message_stop\"}");

typedef struct {
  GMutex lock;
  GCond ready;
  GMainLoop *loop;
  guint port;
  char *headers, *bodies;       /* all of them, of the last test */
} Server;

static Server server;

static void
on_request (SoupServer *soup, SoupServerMessage *msg, const char *path, GHashTable *query, gpointer data)
{
  const char *type = "text/event-stream", *answer = WORDS;
  gboolean models = g_str_has_suffix (path, "/models");
  SoupMessageHeaders *h = soup_server_message_get_request_headers (msg);
  SoupMessageBody *body = soup_server_message_get_request_body (msg);
  const char *key = soup_message_headers_get_one (h, "Authorization");
  g_autofree char *asked = g_strndup (body->data ? body->data : "", body->length);
  gboolean tools = strstr (asked, "\"tools\"") != NULL;
  guint status = 200;
  char *was;

  g_mutex_lock (&server.lock);
  was = server.headers;
  server.headers = g_strdup_printf ("%s%s;%s;", was, key ? key : "-",
                                    soup_message_headers_get_one (h, "X-Vibeos-Device") ? "DEVICE" : "");
  g_free (was);
  was = server.bodies;
  server.bodies = g_strconcat (was, asked, "\n", NULL);
  g_free (was);
  g_mutex_unlock (&server.lock);

  if (models)
    type = "application/json", answer = "{\"object\":\"list\",\"data\":[{\"id\":\"deepseek-v4.1-flash\"},"
                                        "{\"id\":\"text-embedding-1\"},{\"id\":7},3]}";
  else if (tools)
    answer = CALLS;
  if (g_str_has_prefix (path, "/page/"))
    type = "text/html", answer = "<html>A router</html>";
  else if (g_str_has_prefix (path, "/none/"))
    status = 404, type = "text/plain", answer = "no";
  else if (g_str_has_prefix (path, "/key/") && g_strcmp0 (key, "Bearer right"))
    status = 401, type = "application/json", answer = "{}";
  else if (g_str_has_prefix (path, "/away/"))
    {
      soup_server_message_set_redirect (msg, 302, "/good/v1/models");
      return;
    }
  else if (g_str_has_prefix (path, "/claude/"))
    answer = models ? "{\"data\":[{\"id\":\"claude-opus-5-5\"}]}" : CLAUDE_WORDS;
  else if (!models && g_str_has_prefix (path, "/whole/"))
    type = "application/json", answer = "{\"choices\":[{\"message\":{\"content\":\"ready\"}}]}";
  else if (!models && g_str_has_prefix (path, "/thinks/"))
    answer = THINKS;
  else if (!models && g_str_has_prefix (path, "/cut/"))
    answer = CUT;
  else if (!models && g_str_has_prefix (path, "/odd/"))
    answer = ODD;
  else if (!models && g_str_has_prefix (path, "/toolless/"))
    answer = WORDS;
  soup_server_message_set_status (msg, status, NULL);
  soup_server_message_set_response (msg, type, SOUP_MEMORY_STATIC, answer, strlen (answer));
}

static gpointer
server_thread (gpointer data)
{
  g_autoptr (GMainContext) context = g_main_context_new ();
  g_autoptr (SoupServer) soup = NULL;
  g_autoptr (GError) error = NULL;
  GSList *uris;

  g_main_context_push_thread_default (context);
  soup = soup_server_new (NULL, NULL);
  soup_server_add_handler (soup, NULL, on_request, NULL, NULL);
  soup_server_listen_local (soup, 0, SOUP_SERVER_LISTEN_IPV4_ONLY, &error);
  g_assert_no_error (error);
  uris = soup_server_get_uris (soup);
  g_mutex_lock (&server.lock);
  server.port = g_uri_get_port (uris->data);
  server.loop = g_main_loop_new (context, FALSE);
  g_cond_signal (&server.ready);
  g_mutex_unlock (&server.lock);
  g_slist_free_full (uris, (GDestroyNotify) g_uri_unref);
  g_main_loop_run (server.loop);
  soup_server_disconnect (soup);
  g_main_context_pop_thread_default (context);
  return NULL;
}

/* how the steps ended: g good, w works in part, b bad, - not come to */
typedef struct {
  char states[DICTATE_CHECK_N_STEPS + 1];
  char *last;
} Result;

static void
on_news (DictateCheckStep step, DictateCheckState state, const char *detail, gpointer data)
{
  Result *r = data;

  r->states[step] = "-.gwb"[state];
  if (detail)
    {
      g_free (r->last);
      r->last = g_strdup (detail);
    }
}

static void
write_conf (const char *text)
{
  g_autofree char *dir = g_build_filename (g_get_user_config_dir (), "vibeos", NULL);
  g_autofree char *path = g_build_filename (dir, "vibe.conf", NULL);

  g_assert_cmpint (g_mkdir_with_parents (dir, 0700), ==, 0);
  g_assert_true (g_file_set_contents (path, text, -1, NULL));
}

static void
expect_url (const char *url, const char *extra, const char *states, gboolean good, const char *says)
{
  g_autofree char *conf = g_strdup_printf ("[chat]\nprovider=ds4\n[ds4]\nurl=%s\n%s", url, extra);
  Result r = { "----", NULL };

  write_conf (conf);
  g_mutex_lock (&server.lock);
  g_free (server.headers), server.headers = g_strdup ("");
  g_free (server.bodies), server.bodies = g_strdup ("");
  g_mutex_unlock (&server.lock);
  g_assert_cmpint (dictate_check_run (dictate_provider_by_id ("ds4"), on_news, &r, NULL), ==, good);
  g_assert_cmpstr (r.states, ==, states);
  if (says && !strstr (r.last, says))
    g_error ("%s: \"%s\", not \"%s\"", url, r.last, says);
  /* never the phone's */
  g_assert_null (strstr (server.headers, "DEVICE"));
  g_assert_null (strstr (server.bodies, dictate_device_id ()));
  g_free (r.last);
}

static void
expect (const char *kind, const char *extra, const char *states, gboolean good, const char *says)
{
  g_autofree char *url = g_strdup_printf ("http://127.0.0.1:%u/%s/v1", server.port, kind);

  expect_url (url, extra, states, good, says);
}

static void
test_right (void)
{
  expect ("good", "", "gggg", TRUE, "Vibe can call");
  g_assert_nonnull (strstr (server.bodies, "\"thinking\":{\"type\":\"disabled\"}"));
  g_assert_nonnull (strstr (server.bodies, "\"stream\":true"));
  g_assert_null (strstr (server.headers, "Bearer"));
  expect ("key", "key=right\n", "gggg", TRUE, NULL);
}

static void
test_wrong (void)
{
  expect ("key", "", "b---", FALSE, "wants a key");
  expect ("key", "key=wrong\n", "b---", FALSE, "does not accept the key");
  expect ("page", "", "gb--", FALSE, "not a model server");
  expect ("none", "", "gb--", FALSE, "not a model server");
  expect ("away", "key=mine\n", "gb--", FALSE, "not a model server");
  /* not followed: the key went to one place */
  g_assert_cmpstr (server.headers, ==, "Bearer mine;;");
  expect ("whole", "", "ggb-", FALSE, "not piece by piece");
  expect ("odd", "", "ggb-", FALSE, "does not understand");
  expect ("cut", "", "ggb-", FALSE, "broke off");
  expect ("thinks", "", "ggb-", FALSE, "only thinks");
}

static void
test_in_part (void)
{
  expect ("toolless", "", "gggw", TRUE, "may not be able");
  expect ("good", "model=other\n", "gwgg", TRUE, NULL);
}

/* nothing at the port (it was free a moment ago), and a name nobody has */
static void
test_nobody (void)
{
  g_autoptr (GSocketListener) listener = g_socket_listener_new ();
  guint port = g_socket_listener_add_any_inet_port (listener, NULL, NULL);
  g_autofree char *url = g_strdup_printf ("http://127.0.0.1:%u/v1", port);

  g_socket_listener_close (listener);
  expect_url (url, "", "b---", FALSE, "Nothing is running at 127.0.0.1:");
  expect_url ("http://nobody.invalid:8000/v1", "", "b---", FALSE, "cannot find nobody.invalid:8000");
}

static void
test_models (void)
{
  g_autofree char *conf = g_strdup_printf ("[chat]\nprovider=ds4\n[ds4]\nurl=http://127.0.0.1:%u/good/v1\n", server.port);
  g_autoptr (GError) error = NULL;
  g_auto (GStrv) models = NULL;

  write_conf (conf);
  models = dictate_check_models (dictate_provider_by_id ("ds4"), NULL, &error);
  g_assert_no_error (error);
  g_assert_cmpuint (g_strv_length (models), ==, 1);
  g_assert_cmpstr (models[0], ==, "deepseek-v4.1-flash");
}

static void
test_claude (void)
{
  g_autofree char *url = g_strdup_printf ("http://127.0.0.1:%u/claude/v1", server.port);
  Result r = { "----", NULL };

  g_setenv ("VIBE_CLAUDE_URL", url, TRUE);
  write_conf ("[chat]\nprovider=claude\n[claude]\nkey=ck\n");
  g_assert_true (dictate_check_run (dictate_provider_by_id ("claude"), on_news, &r, NULL));
  g_assert_cmpstr (r.states, ==, "gggw");       /* (the stand-in only talks) */
  g_unsetenv ("VIBE_CLAUDE_URL");
  g_free (r.last);
}

/* stopped: nothing more is said */
static void
test_stopped (void)
{
  g_autoptr (GCancellable) stop = g_cancellable_new ();
  Result r = { "----", NULL };

  g_cancellable_cancel (stop);
  g_assert_false (dictate_check_run (dictate_provider_by_id ("ds4"), on_news, &r, stop));
  g_assert_cmpstr (r.states, ==, ".---");
  g_free (r.last);
}

int
main (int argc, char **argv)
{
  GThread *thread;
  int status;

  g_setenv ("GIO_USE_PROXY_RESOLVER", "dummy", TRUE);
  g_test_init (&argc, &argv, G_TEST_OPTION_ISOLATE_DIRS, NULL);
  server.headers = g_strdup ("");
  server.bodies = g_strdup ("");
  thread = g_thread_new ("server", server_thread, NULL);
  g_mutex_lock (&server.lock);
  while (!server.loop)
    g_cond_wait (&server.ready, &server.lock);
  g_mutex_unlock (&server.lock);
  g_test_add_func ("/check/right", test_right);
  g_test_add_func ("/check/wrong", test_wrong);
  g_test_add_func ("/check/in-part", test_in_part);
  g_test_add_func ("/check/nobody", test_nobody);
  g_test_add_func ("/check/models", test_models);
  g_test_add_func ("/check/claude", test_claude);
  g_test_add_func ("/check/stopped", test_stopped);
  status = g_test_run ();
  g_main_loop_quit (server.loop);
  g_thread_join (thread);
  return status;
}
