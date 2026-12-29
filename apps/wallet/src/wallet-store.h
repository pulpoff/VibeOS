/* Wallet card vault: cards kept in a GKeyFile owned by the user. */
#ifndef VIBEOS_WALLET_STORE_H
#define VIBEOS_WALLET_STORE_H

#include <glib.h>

typedef struct WalletCard {
  char *id;
  char *name;
  char *pan;
  char *exp;
  char *cvv;
  char *holder;
  char *network;
  char *service;
  char *discretionary;
  char *track2;
  gboolean is_default;
} WalletCard;

const char *wallet_store_path (void);
GPtrArray *wallet_store_load (void);
gboolean wallet_store_save (GPtrArray *cards, GError **error);
void wallet_store_free (GPtrArray *cards);

WalletCard *wallet_card_new (void);
void wallet_card_free (gpointer data);

/* strip non-digits; NULL when not 12..19 digits */
char *wallet_card_normalize_pan (const char *raw);
/* accepts MM/YY or MMYY; returns normalized "MM/YY" or NULL */
char *wallet_card_normalize_expiry (const char *raw);
/* visa/mastercard from the PAN prefix; unknown -> visa */
char *wallet_card_network_from_pan (const char *pan);
char *wallet_card_last4 (const char *pan);
char *wallet_card_display_name (const WalletCard *card);

gboolean wallet_card_validate (WalletCard *card, char **error_message);

/* 7-byte EMV AID for the card's network, or NULL for an unsupported one. */
const guint8 *wallet_card_aid (const WalletCard *card);

/* Track 2 Equivalent Data bytes (hex-decoded track2 with '=' -> 'D', odd
 * nibble padded with 'F'), for the Visa/Mastercard MSD emulation. */
gboolean wallet_card_track2_bytes (const WalletCard *card, guint8 **out, size_t *out_len);

#endif
