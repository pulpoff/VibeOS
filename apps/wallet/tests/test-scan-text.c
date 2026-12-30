/* The card number and the expiry in what tesseract reads off a card. The numbers are the networks' test numbers. */
#include "wallet-scan-text.h"

static void
test_pan (void)
{
  static const struct { const char *text, *pan; } cards[] = {
    { "My Bank\n4111 1111 1111 1111\nVALID 12/34\n", "4111111111111111" },
    { "4111111111111111", "4111111111111111" },
    { "41111111 1111 1111\n", "4111111111111111" },             /* a gap missed */
    { "7 4111 1111 1111 1111 3\n", "4111111111111111" },        /* a mark read as a digit beside it */
    { "3782 822463 10005\n", "378282246310005" },
    { "5555 5555 5555 4444", "5555555555554444" },
    { "2223 0031 2200 3222", "2223003122003222" },
    { "4111\n1111\n1111\n1111\n12/34", "4111111111111111" },     /* four lines of four */
    { "4111 1111 1111 1112\n", NULL },                          /* the check digit wrong */
    { "4111 1111 1111\n", NULL },
    { "9111 1111 1111 1111", NULL },
    { "tel. 0800 123 4567\n12/34", NULL },
    { "", NULL },
  };

  for (guint i = 0; i < G_N_ELEMENTS (cards); i++) {
    g_autofree char *pan = wallet_scan_find_pan (cards[i].text);
    g_assert_cmpstr (pan, ==, cards[i].pan);
  }
}

static void
test_expiry (void)
{
  static const struct { const char *text, *exp; } cards[] = {
    { "VALID\nTHRU 09/31\n", "09/31" },
    { "FROM 01/24 THRU 01/29", "01/29" },
    { "01/29 01/24", "01/29" },
    { "05 / 28", "05/28" },
    { "11/2030", "11/30" },
    { "13/28 00/30", NULL },
    { "4111 1111 1111 1111", NULL },
    { "112/281", NULL },
    { "12/99", NULL },                                          /* not a date a card has */
  };

  for (guint i = 0; i < G_N_ELEMENTS (cards); i++) {
    g_autofree char *exp = wallet_scan_find_expiry (cards[i].text, 2026);
    g_assert_cmpstr (exp, ==, cards[i].exp);
  }
}

int
main (int argc, char **argv)
{
  g_test_init (&argc, &argv, NULL);
  g_test_add_func ("/scan-text/pan", test_pan);
  g_test_add_func ("/scan-text/expiry", test_expiry);
  return g_test_run ();
}
