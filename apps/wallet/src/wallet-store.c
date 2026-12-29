/* Wallet card vault: a GKeyFile of cards in the user's data dir. */
#include "wallet-store.h"

#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>
#include <ctype.h>
#include <stdlib.h>

static char *wallet_store_dir (void)
{
  return g_build_filename (g_get_user_data_dir (), "vibeos", "Wallet", NULL);
}

const char *wallet_store_path (void)
{
  static char *path = NULL;

  if (!path)
    path = g_build_filename (wallet_store_dir (), "cards.ini", NULL);
  return path;
}

WalletCard *wallet_card_new (void)
{
  WalletCard *card = g_new0 (WalletCard, 1);
  card->id = g_strdup ("");
  card->name = g_strdup ("");
  card->pan = g_strdup ("");
  card->exp = g_strdup ("");
  card->cvv = g_strdup ("");
  card->holder = g_strdup ("");
  card->network = g_strdup ("");
  card->service = g_strdup ("201");
  card->discretionary = g_strdup ("");
  card->track2 = g_strdup ("");
  card->is_default = FALSE;
  return card;
}

void wallet_card_free (gpointer data)
{
  WalletCard *card = data;

  if (!card)
    return;
  g_free (card->id);
  g_free (card->name);
  g_free (card->pan);
  g_free (card->exp);
  g_free (card->cvv);
  g_free (card->holder);
  g_free (card->network);
  g_free (card->service);
  g_free (card->discretionary);
  g_free (card->track2);
  g_free (card);
}

static char *get_key (GKeyFile *kf, const char *group, const char *key)
{
  char *value = g_key_file_get_string (kf, group, key, NULL);
  return value ? value : g_strdup ("");
}

GPtrArray *wallet_store_load (void)
{
  GPtrArray *cards = g_ptr_array_new_with_free_func (wallet_card_free);
  GKeyFile *kf = g_key_file_new ();
  GError *error = NULL;

  if (!g_key_file_load_from_file (kf, wallet_store_path (), G_KEY_FILE_NONE, &error)) {
    g_clear_error (&error);
    g_key_file_free (kf);
    return cards;
  }

  gchar **groups = g_key_file_get_groups (kf, NULL);
  for (guint i = 0; groups && groups[i]; i++) {
    if (!g_str_has_prefix (groups[i], "card"))
      continue;

    WalletCard *card = wallet_card_new ();
    g_free (card->id);
    card->id = get_key (kf, groups[i], "id");
    if (!card->id[0]) {
      g_free (card->id);
      card->id = g_strdup (groups[i]);
    }
    g_free (card->name);
    card->name = get_key (kf, groups[i], "name");
    g_free (card->pan);
    card->pan = get_key (kf, groups[i], "pan");
    g_free (card->exp);
    card->exp = get_key (kf, groups[i], "exp");
    g_free (card->cvv);
    card->cvv = get_key (kf, groups[i], "cvv");
    g_free (card->holder);
    card->holder = get_key (kf, groups[i], "holder");
    g_free (card->network);
    card->network = get_key (kf, groups[i], "network");
    g_free (card->service);
    card->service = get_key (kf, groups[i], "service");
    if (!card->service[0]) {
      g_free (card->service);
      card->service = g_strdup ("201");
    }
    g_free (card->discretionary);
    card->discretionary = get_key (kf, groups[i], "discretionary");
    g_free (card->track2);
    card->track2 = get_key (kf, groups[i], "track2");
    card->is_default = g_key_file_get_boolean (kf, groups[i], "is_default", NULL);

    if (!card->network[0]) {
      g_free (card->network);
      card->network = wallet_card_network_from_pan (card->pan);
    }
    g_ptr_array_add (cards, card);
  }
  g_strfreev (groups);
  g_key_file_free (kf);
  return cards;
}

void wallet_store_free (GPtrArray *cards)
{
  if (cards)
    g_ptr_array_free (cards, TRUE);
}

gboolean wallet_store_save (GPtrArray *cards, GError **error)
{
  char *dir = wallet_store_dir ();
  if (g_mkdir_with_parents (dir, 0700) != 0) {
    g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
                 "Cannot create %s", dir);
    g_free (dir);
    return FALSE;
  }
  g_free (dir);

  GKeyFile *kf = g_key_file_new ();
  for (guint i = 0; cards && i < cards->len; i++) {
    WalletCard *card = g_ptr_array_index (cards, i);
    char *group = g_strdup_printf ("card%u", i);
    g_key_file_set_string (kf, group, "id", card->id ? card->id : "");
    g_key_file_set_string (kf, group, "name", card->name ? card->name : "");
    g_key_file_set_string (kf, group, "pan", card->pan ? card->pan : "");
    g_key_file_set_string (kf, group, "exp", card->exp ? card->exp : "");
    g_key_file_set_string (kf, group, "cvv", card->cvv ? card->cvv : "");
    g_key_file_set_string (kf, group, "holder", card->holder ? card->holder : "");
    g_key_file_set_string (kf, group, "network", card->network ? card->network : "");
    g_key_file_set_string (kf, group, "service", card->service ? card->service : "201");
    g_key_file_set_string (kf, group, "discretionary", card->discretionary ? card->discretionary : "");
    g_key_file_set_string (kf, group, "track2", card->track2 ? card->track2 : "");
    g_key_file_set_boolean (kf, group, "is_default", card->is_default);
    g_free (group);
  }

  gboolean ok = g_key_file_save_to_file (kf, wallet_store_path (), error);
  if (ok)
    g_chmod (wallet_store_path (), 0600);
  g_key_file_free (kf);
  return ok;
}

char *wallet_card_normalize_pan (const char *raw)
{
  GString *s = g_string_new (NULL);

  for (const char *p = raw ? raw : ""; *p; p++) {
    if (g_ascii_isdigit (*p))
      g_string_append_c (s, *p);
  }
  if (s->len < 12 || s->len > 19) {
    g_string_free (s, TRUE);
    return NULL;
  }
  return g_string_free (s, FALSE);
}

char *wallet_card_normalize_expiry (const char *raw)
{
  GString *digits = g_string_new (NULL);
  for (const char *p = raw ? raw : ""; *p; p++) {
    if (g_ascii_isdigit (*p))
      g_string_append_c (digits, *p);
  }

  int month = 0, year = 0;
  if (digits->len == 4) {
    char m[3] = { digits->str[0], digits->str[1], 0 };
    char y[3] = { digits->str[2], digits->str[3], 0 };
    month = atoi (m);
    year = atoi (y);
  } else if (digits->len == 6) {
    /* YYYYMM (e.g. 2026/12) */
    char y[5] = { digits->str[0], digits->str[1], digits->str[2], digits->str[3], 0 };
    char m[3] = { digits->str[4], digits->str[5], 0 };
    year = atoi (y) % 100;
    month = atoi (m);
  } else {
    g_string_free (digits, TRUE);
    return NULL;
  }
  g_string_free (digits, TRUE);
  if (month < 1 || month > 12 || year < 0 || year > 99)
    return NULL;
  return g_strdup_printf ("%02d/%02d", month, year);
}

char *wallet_card_network_from_pan (const char *pan)
{
  if (!pan || !pan[0])
    return g_strdup ("visa");
  if (pan[0] == '4')
    return g_strdup ("visa");
  if (pan[0] == '5' || pan[0] == '2')
    return g_strdup ("mastercard");
  return g_strdup ("visa");
}

char *wallet_card_last4 (const char *pan)
{
  if (!pan)
    return g_strdup ("");
  size_t len = strlen (pan);
  if (len <= 4)
    return g_strdup (pan);
  return g_strdup (pan + len - 4);
}

char *wallet_card_display_name (const WalletCard *card)
{
  if (!card)
    return g_strdup ("");
  if (card->name && card->name[0])
    return g_strdup (card->name);
  char *last4 = wallet_card_last4 (card->pan);
  char *name = g_strdup_printf ("%s ••%s", card->network, last4);
  g_free (last4);
  return name;
}

static gboolean is_digits (const char *s, size_t n)
{
  if (!s || strlen (s) != n)
    return FALSE;
  for (size_t i = 0; i < n; i++)
    if (!g_ascii_isdigit (s[i]))
      return FALSE;
  return TRUE;
}

gboolean wallet_card_validate (WalletCard *card, char **error_message)
{
  if (!card) {
    if (error_message) *error_message = g_strdup ("No card");
    return FALSE;
  }
  if (!is_digits (card->pan, strlen (card->pan)) ||
      strlen (card->pan) < 12 || strlen (card->pan) > 19) {
    if (error_message) *error_message = g_strdup ("Card number should be 12 to 19 digits");
    return FALSE;
  }
  char *exp = wallet_card_normalize_expiry (card->exp);
  if (!exp) {
    if (error_message) *error_message = g_strdup ("Expiry should be MM/YY");
    return FALSE;
  }
  g_free (exp);

  if (!is_digits (card->service, 3)) {
    if (error_message) *error_message = g_strdup ("Service code should be 3 digits (default 201)");
    return FALSE;
  }
  if (card->cvv[0] && (!is_digits (card->cvv, strlen (card->cvv)) ||
                       (strlen (card->cvv) != 3 && strlen (card->cvv) != 4))) {
    if (error_message) *error_message = g_strdup ("CVV should be 3 or 4 digits");
    return FALSE;
  }
  if (card->discretionary[0]) {
    for (const char *p = card->discretionary; *p; p++)
      if (!g_ascii_isdigit (*p)) {
        if (error_message) *error_message = g_strdup ("Discretionary data should be digits");
        return FALSE;
      }
  }
  if (card->track2[0]) {
    for (const char *p = card->track2; *p; p++)
      if (!(g_ascii_isdigit (*p) || *p == '=' || *p == 'D' || *p == 'd' ||
            *p == ';' || *p == '?')) {
        if (error_message) *error_message = g_strdup ("Track 2 may contain digits, D and = only");
        return FALSE;
      }
  }
  if (card->network[0] && g_strcmp0 (card->network, "visa") &&
      g_strcmp0 (card->network, "mastercard")) {
    if (error_message) *error_message = g_strdup ("Network must be Visa or Mastercard");
    return FALSE;
  }
  return TRUE;
}

const guint8 *wallet_card_aid (const WalletCard *card)
{
  static const guint8 visa[7] = { 0xA0, 0x00, 0x00, 0x00, 0x03, 0x10, 0x10 };
  static const guint8 mastercard[7] = { 0xA0, 0x00, 0x00, 0x00, 0x04, 0x10, 0x10 };

  if (!card)
    return NULL;
  if (!g_strcmp0 (card->network, "mastercard"))
    return mastercard;
  if (!g_strcmp0 (card->network, "visa"))
    return visa;
  return NULL;
}

static int hexval (char c)
{
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c == 'D')
    return 13;
  return -1;
}

static gboolean wallet_card_track2_raw (const WalletCard *card, char **out_raw)
{
  if (!card || !card->pan || !card->pan[0])
    return FALSE;

  if (card->track2 && card->track2[0]) {
    char *raw = g_strstrip (g_strdup (card->track2));
    if (raw[0] == ';')
      memmove (raw, raw + 1, strlen (raw));
    size_t len = strlen (raw);
    if (len > 0 && raw[len - 1] == '?')
      raw[len - 1] = 0;
    *out_raw = raw;
    return TRUE;
  }

  char *exp = wallet_card_normalize_expiry (card->exp);
  if (!exp)
    return FALSE;
  int month = atoi (exp);
  int year = atoi (exp + 3);
  char yymm[5];
  g_snprintf (yymm, sizeof (yymm), "%02d%02d", year, month);
  g_free (exp);

  const char *service = (card->service && card->service[0]) ? card->service : "201";
  if (!is_digits (service, 3))
    return FALSE;
  if (card->discretionary && card->discretionary[0]) {
    for (const char *p = card->discretionary; *p; p++)
      if (!g_ascii_isdigit (*p))
        return FALSE;
  }
  *out_raw = g_strdup_printf ("%s=%s%s%s", card->pan, yymm, service,
                              card->discretionary ? card->discretionary : "");
  return TRUE;
}

gboolean wallet_card_track2_bytes (const WalletCard *card, uint8_t **out, size_t *out_len)
{
  char *raw = NULL;
  if (!wallet_card_track2_raw (card, &raw))
    return FALSE;

  GString *hex = g_string_new (NULL);
  for (const char *p = raw; *p; p++) {
    if (*p == '=')
      g_string_append_c (hex, 'D');
    else if (g_ascii_isdigit (*p))
      g_string_append_c (hex, *p);
    else if (*p == 'D' || *p == 'd')
      g_string_append_c (hex, 'D');
    else {
      g_string_free (hex, TRUE);
      g_free (raw);
      return FALSE;
    }
  }
  g_free (raw);
  if (hex->len == 0) {
    g_string_free (hex, TRUE);
    return FALSE;
  }
  if (hex->len % 2)
    g_string_append_c (hex, 'F');

  size_t bytes_len = hex->len / 2;
  uint8_t *bytes = g_malloc0 (bytes_len);
  for (size_t i = 0; i < bytes_len; i++) {
    int hi = hexval (hex->str[i * 2]);
    int lo = hexval (hex->str[i * 2 + 1]);
    if (hi < 0 || lo < 0) {
      g_free (bytes);
      g_string_free (hex, TRUE);
      return FALSE;
    }
    bytes[i] = (uint8_t)((hi << 4) | lo);
  }
  g_string_free (hex, TRUE);
  *out = bytes;
  *out_len = bytes_len;
  return TRUE;
}
