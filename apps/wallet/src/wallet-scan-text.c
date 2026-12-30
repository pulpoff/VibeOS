/* wallet-scan-text: see wallet-scan-text.h. */
#include "wallet-scan-text.h"

#include <stdlib.h>
#include <string.h>

/* the last digit of a card number is worked out from the others (ISO/IEC 7812-1, Luhn) */
static gboolean
check_digit_right (const char *digits, size_t length)
{
  int sum = 0;

  for (size_t i = 0; i < length; i++) {
    int d = digits[length - 1 - i] - '0';

    if (i % 2)
      d = d > 4 ? d * 2 - 9 : d * 2;
    sum += d;
  }
  return sum % 10 == 0;
}

/* whether a network has numbers that begin and are as long as this */
static gboolean
length_right (const char *digits, size_t length)
{
  switch (digits[0]) {
  case '4':
    return length == 13 || length == 16 || length == 19;
  case '2': case '5':
    return length == 16;
  case '3':
    return digits[1] == '4' || digits[1] == '7' ? length == 15 : length == 14 || length == 16;
  case '6':
    return length >= 16 && length <= 19;
  default:
    return FALSE;
  }
}

char *
wallet_scan_find_pan (const char *text)
{
  /* the runs of digits, each with the line it is on */
  g_autoptr (GArray) starts = g_array_new (FALSE, FALSE, sizeof (const char *));
  g_autoptr (GArray) lengths = g_array_new (FALSE, FALSE, sizeof (int));
  g_autoptr (GArray) lines = g_array_new (FALSE, FALSE, sizeof (int));
  int line = 0;

  for (const char *p = text; *p; ) {
    int n = 0;

    while (g_ascii_isdigit (p[n]))
      n++;
    if (n) {
      g_array_append_val (starts, p);
      g_array_append_val (lengths, n);
      g_array_append_val (lines, line);
    } else {
      line += *p == '\n';
      n = 1;
    }
    p += n;
  }

  /* the number may stand in groups: runs that follow each other are tried together, those of another line only in
   * fours (cards that print the number as four lines of four) */
  for (guint i = 0; i < starts->len; i++) {
    char digits[20];
    int length = 0;
    gboolean fours = TRUE;

    for (guint j = i; j < starts->len; j++) {
      int n = g_array_index (lengths, int, j);

      fours = fours && n == 4;
      if (length + n > 19 || (g_array_index (lines, int, j) != g_array_index (lines, int, i) && !fours))
        break;
      memcpy (digits + length, g_array_index (starts, const char *, j), n);
      length += n;
      if (length > 1 && length_right (digits, length) && check_digit_right (digits, length))
        return g_strndup (digits, length);
    }
  }
  return NULL;
}

char *
wallet_scan_find_expiry (const char *text, int year)
{
  g_autoptr (GRegex) regex = g_regex_new ("(?<!\\d)(0[1-9]|1[0-2]) ?/ ?(?:20)?(\\d\\d)(?!\\d)", 0, 0, NULL);
  g_autoptr (GMatchInfo) match = NULL;
  int latest = 0;

  g_regex_match (regex, text, 0, &match);
  for (; g_match_info_matches (match); g_match_info_next (match, NULL)) {
    g_autofree char *mm = g_match_info_fetch (match, 1), *yy = g_match_info_fetch (match, 2);
    int y = 2000 + atoi (yy);

    if (y >= year - 10 && y <= year + 20)
      latest = MAX (latest, y * 12 + atoi (mm) - 1);
  }
  return latest ? g_strdup_printf ("%02d/%02d", latest % 12 + 1, latest / 12 % 100) : NULL;
}
