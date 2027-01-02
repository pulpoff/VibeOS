/* dictate-tools-picture: Vibe draws. A sentence goes to the phone's own chip (the service vibeos-npu, POST
 * images/generations) and a picture comes back: nothing leaves the phone. It is shown in the conversation and kept in
 * Pictures/Vibe. Offered only where the chip has a model that draws: its description is there then. */
#include "dictate-npu.h"
#include "dictate-tools-private.h"

#include <libsoup/soup.h>
#include <string.h>

#define DRAWS           "/run/vibeos-npu/ready/draw.json"
#define DRAW_TIMEOUT_S  60      /* the chip may have to bring its models in first */
#define DRAW_MAX        (16 << 20)

gboolean
tool_can_draw (void)
{
  return g_file_test (g_getenv ("VIBEOS_DRAWS") ? g_getenv ("VIBEOS_DRAWS") : DRAWS, G_FILE_TEST_IS_REGULAR);
}

static void
add_string (JsonBuilder *b, const char *name, const char *value)
{
  json_builder_set_member_name (b, name);
  json_builder_add_string_value (b, value);
}

/* Pictures/Vibe/a-red-fox.png, or a-red-fox-2.png… */
static char *
picture_path (const char *what)
{
  const char *pictures = g_get_user_special_dir (G_USER_DIRECTORY_PICTURES);
  g_autofree char *dir = g_build_filename (pictures ? pictures : g_get_home_dir (), "Vibe", NULL);
  g_autofree char *plain = g_str_to_ascii (what, "C");  /* "café" is cafe */
  g_autoptr (GString) name = g_string_new (NULL);

  for (const char *c = plain; *c && name->len < 48; c++)
    if (g_ascii_isalnum (*c))
      g_string_append_c (name, g_ascii_tolower (*c));
    else if (name->len && name->str[name->len - 1] != '-')
      g_string_append_c (name, '-');
  while (name->len && name->str[name->len - 1] == '-')
    g_string_truncate (name, name->len - 1);
  if (!name->len)
    g_string_append (name, "picture");
  g_mkdir_with_parents (dir, 0700);
  for (guint i = 1; i < 10000; i++)
    {
      g_autofree char *file = i > 1 ? g_strdup_printf ("%s-%u.png", name->str, i) : g_strdup_printf ("%s.png", name->str);
      g_autofree char *path = g_build_filename (dir, file, NULL);

      if (!g_file_test (path, G_FILE_TEST_EXISTS))
        return g_steal_pointer (&path);
    }
  return NULL;
}

JsonNode *
tool_draw_picture (JsonObject *args, ToolRun *run, GError **error)
{
  const char *what = tool_arg_string (args, "picture");
  g_autoptr (GSocketConnectable) chip = dictate_npu_address ();
  g_autoptr (SoupSession) session = soup_session_new_with_options ("timeout", DRAW_TIMEOUT_S, "proxy-resolver", NULL,
                                                                   "remote-connectable", chip, NULL);
  g_autoptr (SoupMessage) msg = soup_message_new ("POST", DICTATE_NPU_CHIP_URL "/images/generations");
  g_autoptr (JsonBuilder) q = json_builder_new (), b = json_builder_new ();
  g_autoptr (JsonNode) root = NULL;
  g_autoptr (GBytes) sent = NULL, reply = NULL;
  g_autoptr (GError) why = NULL;
  g_autofree char *body = NULL, *path = NULL;
  const char *rows[2] = { NULL, NULL };
  gsize size;

  if (!what || !*what || strlen (what) > 600)
    {
      tool_error (error, "picture is missing, or too long: say in one sentence what is to be seen.");
      return NULL;
    }
  json_builder_begin_object (q);
  add_string (q, "prompt", what);
  json_builder_set_member_name (q, "seed");
  json_builder_add_int_value (q, g_random_int_range (1, G_MAXINT32));
  json_builder_end_object (q);
  root = json_builder_get_root (q);
  body = json_to_string (root, FALSE);
  size = strlen (body);
  sent = g_bytes_new_take (g_steal_pointer (&body), size);
  soup_message_set_request_body_from_bytes (msg, "application/json", sent);
  reply = soup_session_send_and_read (session, msg, tool_run_cancellable (run), &why);
  if (!reply || soup_message_get_status (msg) != SOUP_STATUS_OK || g_bytes_get_size (reply) < 64
      || g_bytes_get_size (reply) > DRAW_MAX || memcmp (g_bytes_get_data (reply, NULL), "\x89PNG", 4))
    {
      if (soup_message_get_status (msg) == SOUP_STATUS_UNPROCESSABLE_ENTITY)
        tool_error (error, "That is not something Vibe draws. Say so kindly, in one sentence.");
      else
        tool_error (error, "The phone's chip could not draw it just now.");
      return NULL;
    }
  path = picture_path (what);
  if (!path || !g_file_set_contents_full (path, g_bytes_get_data (reply, NULL), g_bytes_get_size (reply),
                                          G_FILE_SET_CONTENTS_CONSISTENT, 0600, &why))
    {
      tool_error (error, "The picture is drawn, but it could not be saved: no room, or Pictures cannot be written.");
      return NULL;
    }
  rows[0] = path;
  tool_run_show (run, "picture", rows);
  json_builder_begin_object (b);
  json_builder_set_member_name (b, "ok");
  json_builder_add_boolean_value (b, TRUE);
  add_string (b, "note", "The user sees the picture now, and it is saved in Pictures, Vibe. Say only \"Here it is.\" or "
                         "the like, in their language. Do not describe the picture: you have not seen it.");
  json_builder_end_object (b);
  return json_builder_get_root (b);
}
