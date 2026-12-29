/* vibeos-walletd: host-card-emulation responder for the VibeOS Wallet app.
 *
 * Reads APDU commands from /dev/vibeos_hce (provided by the patched kernel NFC
 * NCI stack) and answers Visa/Mastercard MSD-style transactions using the
 * selected card in the local Wallet vault.
 */
#include "wallet-store.h"

#include <glib.h>
#include <glib/gstdio.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

static const uint8_t ppse_prefix[] = {
  0x6F, 0x23, 0x84, 0x0E, '2', 'P', 'A', 'Y', '.', 'S', 'Y', 'S', '.', 'D', 'D', 'F', '0', '1',
  0xA5, 0x11, 0xBF, 0x0C, 0x0E, 0x61, 0x0C, 0x4F, 0x07
};

static const uint8_t ppse_tail[] = { 0x87, 0x01, 0x01, 0x90, 0x00 };

static const uint8_t select_prefix[] = { 0x6F, 0x1E, 0x84, 0x07 };
static const uint8_t select_mid[] = { 0xA5, 0x13, 0x50, 0x0B };
static const uint8_t select_tail[] = { 0x9F, 0x38, 0x03, 0x9F, 0x66, 0x02, 0x90, 0x00 };

static const uint8_t gpo_response[] = {
  0x80, 0x06, 0x00, 0x80, 0x08, 0x01, 0x01, 0x00, 0x90, 0x00
};

static const uint8_t unknown_response[] = { 0x6F, 0x00 };

static WalletCard *wallet_select_default_card (GPtrArray *cards)
{
  for (guint i = 0; cards && i < cards->len; i++) {
    WalletCard *card = g_ptr_array_index (cards, i);
    if (card->is_default)
      return card;
  }
  return cards && cards->len ? g_ptr_array_index (cards, 0) : NULL;
}

static gboolean apdu_select_name (const uint8_t *apdu, size_t len,
                                  const uint8_t **data, size_t *data_len)
{
  if (len < 5)
    return FALSE;
  if (apdu[0] != 0x00 || apdu[1] != 0xA4 || apdu[2] != 0x04)
    return FALSE;
  size_t lc = apdu[4];
  if (5 + lc > len)
    return FALSE;
  *data = apdu + 5;
  *data_len = lc;
  return TRUE;
}

static gboolean is_ppse_name (const uint8_t *data, size_t len)
{
  return len == 14 && !memcmp (data, "2PAY.SYS.DDF01", 14);
}

static gboolean is_gpo_command (const uint8_t *apdu, size_t len)
{
  return len >= 4 && apdu[0] == 0x80 && apdu[1] == 0xA8;
}

static gboolean is_read_record_command (const uint8_t *apdu, size_t len)
{
  return len >= 4 && apdu[0] == 0x00 && apdu[1] == 0xB2;
}

static size_t build_ppse_response (const WalletCard *card, uint8_t *resp, size_t cap)
{
  const uint8_t *aid = wallet_card_aid (card);
  if (!aid || cap < sizeof (ppse_prefix) + 7 + sizeof (ppse_tail))
    return 0;
  size_t n = 0;
  memcpy (resp + n, ppse_prefix, sizeof (ppse_prefix));
  n += sizeof (ppse_prefix);
  memcpy (resp + n, aid, 7);
  n += 7;
  memcpy (resp + n, ppse_tail, sizeof (ppse_tail));
  n += sizeof (ppse_tail);
  return n;
}

static size_t build_select_response (const WalletCard *card, uint8_t *resp, size_t cap)
{
  const uint8_t *aid = wallet_card_aid (card);
  if (!aid)
    return 0;
  const char *label = !g_strcmp0 (card->network, "mastercard") ? "MASTERCARD " : "VISA CREDIT";
  if (cap < sizeof (select_prefix) + 7 + sizeof (select_mid) + 11 + sizeof (select_tail))
    return 0;
  size_t n = 0;
  memcpy (resp + n, select_prefix, sizeof (select_prefix));
  n += sizeof (select_prefix);
  memcpy (resp + n, aid, 7);
  n += 7;
  memcpy (resp + n, select_mid, sizeof (select_mid));
  n += sizeof (select_mid);
  memcpy (resp + n, label, 11);
  n += 11;
  memcpy (resp + n, select_tail, sizeof (select_tail));
  n += sizeof (select_tail);
  return n;
}

static size_t build_read_record_response (const WalletCard *card, uint8_t *resp, size_t cap)
{
  uint8_t *track2 = NULL;
  size_t track2_len = 0;
  if (!wallet_card_track2_bytes (card, &track2, &track2_len) || track2_len == 0) {
    g_free (track2);
    return 0;
  }
  if (track2_len > 255 || cap < 4 + track2_len + 2) {
    g_free (track2);
    return 0;
  }
  size_t n = 0;
  resp[n++] = 0x70;
  resp[n++] = (uint8_t)(track2_len + 2);
  resp[n++] = 0x57;
  resp[n++] = (uint8_t)track2_len;
  memcpy (resp + n, track2, track2_len);
  n += track2_len;
  resp[n++] = 0x90;
  resp[n++] = 0x00;
  g_free (track2);
  return n;
}

static size_t build_response (GPtrArray *cards, const uint8_t *apdu, size_t len,
                              uint8_t *resp, size_t cap)
{
  WalletCard *card = wallet_select_default_card (cards);
  const uint8_t *data = NULL;
  size_t data_len = 0;

  if (!card)
    return 0;

  if (apdu_select_name (apdu, len, &data, &data_len)) {
    if (is_ppse_name (data, data_len))
      return build_ppse_response (card, resp, cap);
    const uint8_t *aid = wallet_card_aid (card);
    if (aid && data_len == 7 && !memcmp (data, aid, 7))
      return build_select_response (card, resp, cap);
    return 0;
  }

  if (is_gpo_command (apdu, len)) {
    if (cap < sizeof (gpo_response))
      return 0;
    memcpy (resp, gpo_response, sizeof (gpo_response));
    return sizeof (gpo_response);
  }

  if (is_read_record_command (apdu, len))
    return build_read_record_response (card, resp, cap);

  return 0;
}

int main (int argc, char **argv)
{
  (void) argc;
  (void) argv;

  int fd = open ("/dev/vibeos_hce", O_RDWR);
  if (fd < 0) {
    fprintf (stderr, "vibeos-walletd: cannot open /dev/vibeos_hce: %s\n", g_strerror (errno));
    return 1;
  }

  for (;;) {
    uint8_t apdu[4096];
    ssize_t n = read (fd, apdu, sizeof (apdu));
    if (n < 0) {
      if (errno == EINTR)
        continue;
      fprintf (stderr, "vibeos-walletd: read: %s\n", g_strerror (errno));
      break;
    }
    if (n == 0)
      continue;

    GPtrArray *cards = wallet_store_load ();
    uint8_t resp[4096];
    size_t rlen = build_response (cards, apdu, (size_t)n, resp, sizeof (resp));
    if (rlen == 0) {
      memcpy (resp, unknown_response, sizeof (unknown_response));
      rlen = sizeof (unknown_response);
    }
    wallet_store_free (cards);

    ssize_t written = write (fd, resp, rlen);
    if (written < 0)
      fprintf (stderr, "vibeos-walletd: write: %s\n", g_strerror (errno));
  }

  close (fd);
  return 0;
}
