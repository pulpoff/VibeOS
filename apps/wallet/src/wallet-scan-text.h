/* What Wallet's scanner makes of the text read off a card: the card number and the expiry in it. */
#ifndef VIBEOS_WALLET_SCAN_TEXT_H
#define VIBEOS_WALLET_SCAN_TEXT_H

#include <glib.h>

/* the card number in `text`: its digits, of a length its network has and with the check digit right; NULL for none */
char *wallet_scan_find_pan    (const char *text);

/* the expiry in `text` as MM/YY: the latest date, a card may print "valid from" too. Only the ten years before
 * `year` (of four digits) and the twenty after it count; NULL for none */
char *wallet_scan_find_expiry (const char *text, int year);

#endif
