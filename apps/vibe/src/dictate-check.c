/* dictate-check: see dictate-check.h. */
#include "dictate-check.h"
#include "dictate-chip.h"
#include "dictate-claude.h"

#include <glib/gi18n.h>
#include <json-glib/json-glib.h>
#include <libsoup/soup.h>
#include <string.h>

#define FIND_TIMEOUT_S  10      /* a list of models is there at once, or nobody is */
#define REPLY_TIMEOUT_S 60      /* as a turn's (dictate-remote.c): a server of one's own may read slowly */
#define MODELS_MAX      (4 * 1024 * 1024)
#define EVENT_MAX       (1024 * 1024)
#define ASK_WORDS       "This is a connection test. Reply with the single word: ready"
#define ASK_TOOL        "This is a connection test. Call the tool connection_test with word set to \"ready\"."
#define TOOL_NAME       "connection_test"
static const char TOOL[] =
  "[{\"type\":\"function\",\"function\":{\"name\":\"" TOOL_NAME "\",\"description\":\"Reports that the connection "
  "works.\",\"parameters\":{\"type\":\"object\",\"properties\":{\"word\":{\"type\":\"string\"}},"
  "\"required\":[\"word\"]}}}]";

typedef struct {
  const DictateProvider *provider;
  char *base, *key, *model;
  GCancellable *cancellable;
} Check;

/* what one streamed answer was made of */
typedef struct {
  GString *text, *name, *arguments;
  gboolean thought, finished;
  guint events, strange;        /* the "data:" lines, and those that are not what they should be */
  double first_ms;
} Answer;

static void
check_init (Check *c, const DictateProvider *provider, GCancellable *cancellable)
{
  c->provider = provider;
  c->base = dictate_provider_url (provider);
  while (g_str_has_suffix (c->base, "/"))
    c->base[strlen (c->base) - 1] = '\0';
  c->key = dictate_provider_key (provider);
  c->model = dictate_provider_model (provider);
  c->cancellable = cancellable;
}

static void
check_clear (Check *c)
{
  g_free (c->base);
  g_free (c->key);
  g_free (c->model);
}

static void
answer_clear (Answer *a)
{
  g_string_free (a->text, TRUE);
  g_string_free (a->name, TRUE);
  g_string_free (a->arguments, TRUE);
}

/* the address as a person knows it: "192.168.1.20:8000" */
static char *
where (Check *c)
{
  g_autoptr (GUri) uri = g_uri_parse (c->base, G_URI_FLAGS_NONE, NULL);

  if (!uri)
    return g_strdup (c->base);
  if (c->provider->chip)
    return g_strdup (_("This phone's own chip"));
  return g_uri_get_port (uri) > 0 ? g_strdup_printf ("%s:%d", g_uri_get_host (uri), g_uri_get_port (uri))
                                  : g_strdup (g_uri_get_host (uri));
}

/* why nothing came back, and what can be done about it */
static char *
unreachable (Check *c, GError *cause)
{
  g_autofree char *at = where (c);

  if (c->provider->chip)
    return g_strdup (_("The service for this phone's chip does not answer."));
  if (g_error_matches (cause, G_RESOLVER_ERROR, G_RESOLVER_ERROR_NOT_FOUND)
      || g_error_matches (cause, G_RESOLVER_ERROR, G_RESOLVER_ERROR_TEMPORARY_FAILURE))
    /* TRANSLATORS: %s is a server's address: mac.local:8000 */
    return g_strdup_printf (_("The phone cannot find %s. Check the name, or use the number address."), at);
  if (g_error_matches (cause, G_IO_ERROR, G_IO_ERROR_CONNECTION_REFUSED))
    return g_strdup_printf (_("Nothing is running at %s. Start the server, and check the port."), at);
  if (g_error_matches (cause, G_IO_ERROR, G_IO_ERROR_TIMED_OUT))
    return g_strdup_printf (_("%s does not answer. Check that the phone is on the same network."), at);
  if (cause->domain == G_TLS_ERROR)
    return g_strdup_printf (_("The secure connection to %s failed."), at);
  return g_strdup_printf (_("The phone cannot reach %s."), at);
}

/* a request as Vibe's are: the key to its own provider only, and to nowhere a redirect points */
static SoupMessage *
request (Check *c, const char *method, const char *path, GBytes *body)
{
  g_autofree char *url = g_strconcat (c->base, path, NULL);
  SoupMessage *msg = soup_message_new (method, url);
  SoupMessageHeaders *headers = msg ? soup_message_get_request_headers (msg) : NULL;

  if (!msg)
    return NULL;
  if (c->provider->api == DICTATE_API_CLAUDE)
    {
      soup_message_headers_replace (headers, "x-api-key", c->key ? c->key : "");
      soup_message_headers_replace (headers, "anthropic-version", DICTATE_CLAUDE_VERSION);
      if (body && dictate_claude_has_fallbacks (c->model))
        soup_message_headers_replace (headers, "anthropic-beta", "server-side-fallback-2026-07-01");
    }
  else if (c->key)
    {
      g_autofree char *bearer = g_strconcat ("Bearer ", c->key, NULL);

      soup_message_headers_replace (headers, "Authorization", bearer);
    }
  soup_message_add_flags (msg, SOUP_MESSAGE_NO_REDIRECT);
  if (body)
    soup_message_set_request_body_from_bytes (msg, "application/json", body);
  return msg;
}

static SoupSession *
session_new (Check *c, guint timeout)
{
  g_autoptr (GSocketConnectable) socket = c->provider->chip && g_str_equal (c->base, DICTATE_CHIP_URL)
                                            ? dictate_chip_address () : NULL;

  return soup_session_new_with_options ("timeout", timeout, "user-agent", "vibeos-agent/1.0 ",
                                        "remote-connectable", socket, NULL);
}

/* ---------------- the models ---------------- */

/* an account lists what cannot chat, too */
static gboolean
other_kind (const char *id)
{
  static const char *const kinds[] = { "embedding", "whisper", "tts", "dall-e", "image", "audio", "realtime",
                                       "moderation", "transcribe", "sora" };

  for (guint i = 0; i < G_N_ELEMENTS (kinds); i++)
    if (strstr (id, kinds[i]))
      return TRUE;
  return FALSE;
}

/* the ids in {"data": [{"id": …}]}, or NULL when it is not that */
static GStrv
model_ids (GBytes *bytes)
{
  g_autoptr (JsonParser) parser = json_parser_new ();
  g_autoptr (GStrvBuilder) ids = g_strv_builder_new ();
  JsonNode *root, *data;
  JsonArray *all;

  if (!json_parser_load_from_data (parser, g_bytes_get_data (bytes, NULL), g_bytes_get_size (bytes), NULL))
    return NULL;
  root = json_parser_get_root (parser);
  data = root && JSON_NODE_HOLDS_OBJECT (root) ? json_object_get_member (json_node_get_object (root), "data") : NULL;
  if (!data || !JSON_NODE_HOLDS_ARRAY (data))
    return NULL;
  all = json_node_get_array (data);
  for (guint i = 0; i < json_array_get_length (all); i++)
    {
      JsonNode *one = json_array_get_element (all, i);
      JsonNode *id = JSON_NODE_HOLDS_OBJECT (one) ? json_object_get_member (json_node_get_object (one), "id") : NULL;
      const char *name = id && json_node_get_value_type (id) == G_TYPE_STRING ? json_node_get_string (id) : NULL;

      if (name && *name && !other_kind (name))
        g_strv_builder_add (ids, name);
    }
  return g_strv_builder_end (ids);
}

/* GET /models: its status (0: nobody answered, `*error` says why), and the ids when they are there */
static guint
fetch_models (Check *c, GStrv *models, GError **error)
{
  g_autoptr (SoupSession) session = session_new (c, FIND_TIMEOUT_S);
  g_autoptr (SoupMessage) msg = request (c, "GET", c->provider->api == DICTATE_API_CLAUDE ? "/models?limit=100"
                                                                                         : "/models", NULL);
  g_autoptr (GInputStream) in = NULL;
  g_autoptr (GByteArray) all = g_byte_array_new ();
  g_autoptr (GBytes) bytes = NULL;
  guint8 buffer[8192];
  gssize n;

  *models = NULL;
  if (!msg)
    {
      g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "not an address");
      return 0;
    }
  if (!(in = soup_session_send (session, msg, c->cancellable, error)))
    return 0;
  /* (what answers may be anything: not read without end) */
  while ((n = g_input_stream_read (in, buffer, sizeof buffer, c->cancellable, error)) > 0 && all->len < MODELS_MAX)
    g_byte_array_append (all, buffer, n);
  if (n < 0)
    return 0;
  bytes = g_byte_array_free_to_bytes (g_steal_pointer (&all));
  if (soup_message_get_status (msg) == SOUP_STATUS_OK)
    *models = model_ids (bytes);
  return soup_message_get_status (msg);
}

static gboolean
key_refused (guint status)
{
  return status == SOUP_STATUS_UNAUTHORIZED || status == SOUP_STATUS_FORBIDDEN;
}

static char *
refused_words (Check *c)
{
  return c->key ? g_strdup (_("It answers, but does not accept the key.")) : g_strdup (_("It answers, but wants a key."));
}

GStrv
dictate_check_models (const DictateProvider *provider, GCancellable *cancellable, GError **error)
{
  Check c = { 0 };
  g_autoptr (GError) cause = NULL;
  g_autofree char *why = NULL;
  GStrv models = NULL;
  guint status;

  check_init (&c, provider, cancellable);
  status = fetch_models (&c, &models, &cause);
  if (!status)
    why = unreachable (&c, cause);
  else if (key_refused (status))
    why = refused_words (&c);
  else if (!models || !models[0])
    why = g_strdup (_("It gives no list of models."));
  check_clear (&c);
  if (!why)
    return models;
  g_strfreev (models);
  g_set_error_literal (error, G_IO_ERROR, G_IO_ERROR_FAILED, why);
  return NULL;
}

/* ---------------- a question ---------------- */

static JsonNode *
message (const char *words)
{
  g_autoptr (JsonBuilder) b = json_builder_new ();

  json_builder_begin_object (b);
  json_builder_set_member_name (b, "role");
  json_builder_add_string_value (b, "user");
  json_builder_set_member_name (b, "content");
  json_builder_add_string_value (b, words);
  json_builder_end_object (b);
  return json_builder_get_root (b);
}

/* the question as dictate-remote.c's chat_body () puts one */
static GBytes *
question (Check *c, const char *words, JsonNode *tools)
{
  g_autoptr (GPtrArray) messages = g_ptr_array_new_with_free_func ((GDestroyNotify) json_node_unref);
  g_autoptr (JsonBuilder) b = json_builder_new ();
  g_autoptr (JsonGenerator) generator = json_generator_new ();
  g_autoptr (JsonNode) root = NULL;
  DictateThinking thinking = dictate_provider_thinking (c->provider, c->model);
  gboolean openai = g_str_equal (c->provider->id, "openai");
  g_autofree char *session = dictate_provider_session (c->provider);
  gsize length;
  char *text;

  g_ptr_array_add (messages, message (words));
  if (c->provider->api == DICTATE_API_CLAUDE)
    return dictate_claude_body (c->model, messages, tools);
  json_builder_begin_object (b);
  json_builder_set_member_name (b, "model");
  json_builder_add_string_value (b, c->model);
  /* in this phone's own session: another phone's is not pushed out for a test */
  if (session)
    {
      json_builder_set_member_name (b, "prompt_cache_key");
      json_builder_add_string_value (b, session);
    }
  json_builder_set_member_name (b, "stream");
  json_builder_add_boolean_value (b, TRUE);
  json_builder_set_member_name (b, "stream_options");
  json_builder_begin_object (b);
  json_builder_set_member_name (b, "include_usage");
  json_builder_add_boolean_value (b, TRUE);
  json_builder_end_object (b);
  json_builder_set_member_name (b, openai ? "max_completion_tokens" : "max_tokens");
  json_builder_add_int_value (b, openai ? 1600 : thinking == DICTATE_THINKING_LOW ? 4000 : 400);
  if (thinking == DICTATE_THINKING_OFF)
    {
      json_builder_set_member_name (b, "thinking");
      json_builder_begin_object (b);
      json_builder_set_member_name (b, "type");
      json_builder_add_string_value (b, "disabled");
      json_builder_end_object (b);
    }
  else if (thinking == DICTATE_THINKING_LOW)
    {
      json_builder_set_member_name (b, "reasoning_effort");
      json_builder_add_string_value (b, "low");
    }
  if (tools)
    {
      json_builder_set_member_name (b, "tools");
      json_builder_add_value (b, json_node_copy (tools));
      json_builder_set_member_name (b, "tool_choice");
      json_builder_add_string_value (b, "auto");
    }
  json_builder_set_member_name (b, "messages");
  json_builder_begin_array (b);
  json_builder_add_value (b, json_node_copy (messages->pdata[0]));
  json_builder_end_array (b);
  json_builder_end_object (b);
  root = json_builder_get_root (b);
  json_generator_set_root (generator, root);
  text = json_generator_to_data (generator, &length);
  return g_bytes_new_take (text, length);
}

static JsonObject *
object_member (JsonObject *o, const char *name)
{
  JsonNode *node = o ? json_object_get_member (o, name) : NULL;

  return node && JSON_NODE_HOLDS_OBJECT (node) ? json_node_get_object (node) : NULL;
}

/* the first of the array `name`, if that is an object */
static JsonObject *
first_member (JsonObject *o, const char *name)
{
  JsonNode *node = o ? json_object_get_member (o, name) : NULL;
  JsonArray *list = node && JSON_NODE_HOLDS_ARRAY (node) ? json_node_get_array (node) : NULL;
  JsonNode *first = list && json_array_get_length (list) ? json_array_get_element (list, 0) : NULL;

  return first && JSON_NODE_HOLDS_OBJECT (first) ? json_node_get_object (first) : NULL;
}

static void
append_string (GString *to, JsonObject *o, const char *name)
{
  JsonNode *node = o ? json_object_get_member (o, name) : NULL;

  if (node && json_node_get_value_type (node) == G_TYPE_STRING)
    g_string_append (to, json_node_get_string (node));
}

/* one event, the OpenAI way: every one is an object with "choices" (none in the token count's), or an "error" */
static void
read_event (Answer *a, const char *json)
{
  g_autoptr (JsonParser) parser = json_parser_new ();
  g_autoptr (GString) thought = g_string_new (NULL);
  JsonNode *root;
  JsonObject *o, *delta, *function;

  root = json_parser_load_from_data (parser, json, -1, NULL) ? json_parser_get_root (parser) : NULL;
  o = root && JSON_NODE_HOLDS_OBJECT (root) ? json_node_get_object (root) : NULL;
  if (!o || !json_object_has_member (o, "choices"))
    {
      a->strange++;
      return;
    }
  delta = object_member (first_member (o, "choices"), "delta");
  append_string (a->text, delta, "content");
  append_string (thought, delta, "reasoning_content");
  a->thought |= thought->len > 0;
  function = object_member (first_member (delta, "tool_calls"), "function");
  append_string (a->name, function, "name");
  append_string (a->arguments, function, "arguments");
}

/* `words` asked, and the streamed answer read into `a`. FALSE with what went wrong in `*why` (NULL: stopped) */
static gboolean
ask (Check *c, const char *words, const char *tools, Answer *a, char **why)
{
  g_autoptr (SoupSession) session = session_new (c, REPLY_TIMEOUT_S);
  g_autoptr (JsonNode) list = tools ? json_from_string (tools, NULL) : NULL;
  g_autoptr (GBytes) body = question (c, words, list);
  gboolean claude = c->provider->api == DICTATE_API_CLAUDE;
  g_autoptr (SoupMessage) msg = request (c, "POST", claude ? "/messages" : "/chat/completions", body);
  g_autoptr (DictateClaude) reply = claude ? dictate_claude_new () : NULL;
  g_autoptr (GInputStream) in = NULL;
  g_autoptr (GDataInputStream) lines = NULL;
  g_autoptr (GError) error = NULL;
  gint64 t0 = g_get_monotonic_time ();
  const char *type;
  guint status;

  *why = NULL;
  a->text = g_string_new (NULL);
  a->name = g_string_new (NULL);
  a->arguments = g_string_new (NULL);
  a->first_ms = -1;
  if (!(in = soup_session_send (session, msg, c->cancellable, &error)))
    {
      if (!g_cancellable_is_cancelled (c->cancellable))
        *why = unreachable (c, error);
      return FALSE;
    }
  status = soup_message_get_status (msg);
  if (key_refused (status))
    *why = refused_words (c);
  else if (c->provider->chip && status == SOUP_STATUS_SERVICE_UNAVAILABLE)
    *why = g_strdup (_("The model is not on this phone yet."));
  else if (status == SOUP_STATUS_PAYMENT_REQUIRED || status == 429)
    *why = g_strdup (_("The account has no credit left, or too many questions were asked."));
  else if (status != SOUP_STATUS_OK)
    *why = g_strdup_printf (_("It did not take a question (error %u). Check the model."), status);
  if (*why)
    return FALSE;
  type = soup_message_headers_get_content_type (soup_message_get_response_headers (msg), NULL);
  if (g_strcmp0 (type, "text/event-stream"))
    {
      *why = g_strdup (_("It answers, but not piece by piece, as Vibe needs."));
      return FALSE;
    }
  lines = g_data_input_stream_new (in);
  while (!a->finished)
    {
      g_autofree char *line = g_data_input_stream_read_line_utf8 (lines, NULL, c->cancellable, &error);
      gsize before = a->text->len + a->name->len;
      const char *data;

      if (!line)
        break;
      if (!g_str_has_prefix (line, "data:") || strlen (line) > EVENT_MAX)
        continue;
      data = g_strstrip (line + 5);
      if (!claude && g_str_equal (data, "[DONE]"))
        {
          a->finished = TRUE;
          break;
        }
      a->events++;
      if (claude)
        {
          g_autofree char *piece = dictate_claude_event (reply, data, &error);

          if (error)
            break;
          a->finished = piece == NULL;
          g_string_append (a->text, piece ? piece : "");
        }
      else
        read_event (a, data);
      if (a->first_ms < 0 && a->text->len + a->name->len > before)
        a->first_ms = (g_get_monotonic_time () - t0) / 1000.0;
    }
  if (g_cancellable_is_cancelled (c->cancellable))
    return FALSE;
  if (claude)
    {
      g_autoptr (GPtrArray) calls = g_ptr_array_new_with_free_func ((GDestroyNotify) dictate_brain_call_free);

      dictate_claude_calls (reply, calls);
      if (calls->len)
        {
          DictateBrainCall *call = calls->pdata[0];

          g_string_append (a->name, call->name ? call->name : "");
          g_string_append (a->arguments, call->arguments ? call->arguments : "");
        }
    }
  if (error || !a->events || a->strange || !a->finished)
    *why = error || (a->events && !a->strange) ? g_strdup (_("The answer broke off before its end."))
                                               : g_strdup (_("It answers in a way Vibe does not understand."));
  return *why == NULL;
}

/* ---------------- the steps ---------------- */

gboolean
dictate_check_run (const DictateProvider *provider, DictateCheckNews news, gpointer data, GCancellable *cancellable)
{
  Check c = { 0 };
  Answer words = { 0 }, tool = { 0 };
  g_auto (GStrv) models = NULL;
  g_autoptr (GError) error = NULL;
  g_autofree char *why = NULL, *at = NULL;
  gboolean good = FALSE;
  guint status;

  check_init (&c, provider, cancellable);
  at = where (&c);

  news (DICTATE_CHECK_SERVER, DICTATE_CHECK_RUNNING, at, data);
  status = fetch_models (&c, &models, &error);
  if (g_cancellable_is_cancelled (cancellable))
    goto out;
  if (!status || key_refused (status))
    {
      why = status ? refused_words (&c) : unreachable (&c, error);
      news (DICTATE_CHECK_SERVER, DICTATE_CHECK_BAD, why, data);
      goto out;
    }
  news (DICTATE_CHECK_SERVER, DICTATE_CHECK_GOOD, at, data);

  if (!c.model)
    {
      news (DICTATE_CHECK_MODEL, DICTATE_CHECK_BAD, _("No model is chosen yet."), data);
      goto out;
    }
  if (!models && provider->own)
    {
      /* a router's page, a file server: something else has that address */
      news (DICTATE_CHECK_MODEL, DICTATE_CHECK_BAD, _("Something answers there, but it is not a model server. Check "
                                                      "the address."), data);
      goto out;
    }
  /* (a company need not list its models, and the question tells) */
  if (models && !g_strv_contains ((const char *const *) models, c.model))
    {
      g_autofree char *other = g_strdup_printf (_("%s is not in its list of models."), c.model);

      news (DICTATE_CHECK_MODEL, DICTATE_CHECK_WARNING, other, data);
    }
  else
    news (DICTATE_CHECK_MODEL, DICTATE_CHECK_GOOD, c.model, data);

  news (DICTATE_CHECK_REPLY, DICTATE_CHECK_RUNNING, _("Waiting for the first word…"), data);
  if (!ask (&c, ASK_WORDS, NULL, &words, &why))
    {
      if (why)
        news (DICTATE_CHECK_REPLY, DICTATE_CHECK_BAD, why, data);
      goto out;
    }
  if (!*g_strstrip (words.text->str))
    {
      news (DICTATE_CHECK_REPLY, DICTATE_CHECK_BAD, words.thought ? _("It only thinks, and says nothing.")
                                                                  : _("The answer is empty."), data);
      goto out;
    }
  {
    /* TRANSLATORS: how long a server took to begin its answer, in seconds: 0.8 */
    g_autofree char *took = g_strdup_printf (_("First word after %.1f seconds"), words.first_ms / 1000);

    news (DICTATE_CHECK_REPLY, DICTATE_CHECK_GOOD, took, data);
  }
  good = TRUE;

  news (DICTATE_CHECK_TOOLS, DICTATE_CHECK_RUNNING, NULL, data);
  if (!ask (&c, ASK_TOOL, TOOL, &tool, &why))
    {
      if (why)
        news (DICTATE_CHECK_TOOLS, DICTATE_CHECK_WARNING, why, data);
      goto out;
    }
  {
    g_autoptr (JsonNode) arguments = json_from_string (tool.arguments->str, NULL);
    gboolean called = g_str_equal (tool.name->str, TOOL_NAME) && arguments && JSON_NODE_HOLDS_OBJECT (arguments);

    news (DICTATE_CHECK_TOOLS, called ? DICTATE_CHECK_GOOD : DICTATE_CHECK_WARNING,
          called ? _("Vibe can call, write and look things up with it")
                 : _("It chats, but Vibe may not be able to do things on the phone with it."), data);
  }
out:
  if (words.text)
    answer_clear (&words);
  if (tool.text)
    answer_clear (&tool);
  check_clear (&c);
  return good;
}
