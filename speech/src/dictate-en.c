/* dictate-en: see dictate-en.h. */
#include "dictate-en.h"

#include <string.h>

/* tiny-voca's English symbols, in the order the voice was trained with; the phones from FIRST_PHONE */
static const char *const SYMBOLS[] = {
  "<pad>", "<bos>", "<eos>", "<sp>", "<unk>", ",", ".", "?", "!", ";", ":", "\"", "'", "(", ")", "—", "…",
  "p", "b", "t", "d", "k", "ɡ", "f", "v", "θ", "ð", "s", "z", "ʃ", "ʒ", "h", "m", "n", "ŋ", "l", "ɹ", "j", "w", "tʃ",
  "dʒ", "ɾ", "ʔ", "ə", "ɐ", "ɚ", "ᵻ", "ɪ", "i", "iː", "ɛ", "æ", "ʌ", "ɑː", "ɔ", "ɔː", "ʊ", "uː", "ɜː", "eɪ", "aɪ", "ɔɪ",
  "oʊ", "aʊ", "iə", "oː", "ɑːɹ", "ɔːɹ", "oːɹ", "ɪɹ", "ɛɹ", "ʊɹ", "aɪɚ", "aɪə", "əl", "n̩",
};
enum { BOS = 1, EOS = 2, SPACE = 3, COMMA = 5, FULL_STOP = 6, QUESTION = 7, EXCLAMATION = 8, COLON = 10,
       FIRST_PHONE = 17 };

/* sounds of other languages' words, by the English ones nearest to them */
static const char *const NEAREST[][2] = {
  { "x", "k" }, { "ç", "k" }, { "r", "ɹ" }, { "ɬ", "l" }, { "ɫ", "l" }, { "e", "ɛ" }, { "o", "ɔ" }, { "a", "æ" },
  { "ɑ", "ɑː" }, { "u", "ʊ" }, { "ɒ", "ɔ" }, { "ɜ", "ɜː" }, { "y", "i" }, { "ø", "ɜː" }, { "œ", "ɜː" }, { "ɨ", "ɪ" },
  { "ɯ", "ʊ" }, { "β", "v" }, { "ɣ", "ɡ" }, { "ʁ", "ɹ" }, { "ɲ", "n" }, { "ʎ", "l" }, { "ʂ", "ʃ" }, { "ʐ", "ʒ" },
  { "ɕ", "ʃ" }, { "g", "ɡ" },
};

const char *const *
dictate_en_symbols (guint *n)
{
  *n = G_N_ELEMENTS (SYMBOLS);
  return SYMBOLS;
}

/* the longest phone `text` (of `length` bytes) begins with: its id, and its bytes in `*taken`; -1 for none */
static gint64
phone (const char *text, gsize length, gsize *taken)
{
  gint64 id = -1;

  *taken = 0;
  for (guint i = FIRST_PHONE; i < G_N_ELEMENTS (SYMBOLS); i++)
    {
      gsize n = strlen (SYMBOLS[i]);

      if (n > *taken && n <= length && !strncmp (text, SYMBOLS[i], n))
        id = i, *taken = n;
    }
  for (guint i = 0; id < 0 && i < G_N_ELEMENTS (NEAREST); i++)
    if (g_str_has_prefix (text, NEAREST[i][0]) && strlen (NEAREST[i][0]) <= length)
      {
        gsize same;

        *taken = strlen (NEAREST[i][0]);
        return phone (NEAREST[i][1], strlen (NEAREST[i][1]), &same);
      }
  return id;
}

static void
put (GArray *ids, GArray *stress, gint64 id, gint64 how)
{
  g_array_append_val (ids, id);
  g_array_append_val (stress, how);
}

static gint64
last (GArray *ids)
{
  return g_array_index (ids, gint64, ids->len - 1);
}

/* the phoneme at `p`, whose letters '^' joins: its tokens (one, but for a sound the voice has no token for); the
 * first of them stressed; what comes after it */
static const char *
phoneme (const char *p, GArray *ids, GArray *stress, gint64 *how)
{
  char letters[32];
  gsize n = 0, taken;

  do
    {
      const char *next = g_utf8_next_char (p);

      /* a length mark and the combining ones (U+0300 to U+036F) are the letter's before them */
      while (g_str_has_prefix (next, "ː") || (g_utf8_get_char (next) >= 0x300 && g_utf8_get_char (next) < 0x370))
        next = g_utf8_next_char (next);
      if (n + (gsize) (next - p) < sizeof letters)
        {
          memcpy (letters + n, p, next - p);
          n += next - p;
        }
      p = next;
    }
  while (*p == '^' && *++p);
  letters[n] = '\0';
  for (gsize at = 0; at < n; at += taken)
    {
      gint64 id = phone (letters + at, n - at, &taken);

      if (id < 0)
        {
          /* nothing of the voice's: left out */
          taken = g_utf8_next_char (letters + at) - (letters + at);
          continue;
        }
      put (ids, stress, id, *how);
      *how = 0;
    }
  return p;
}

gboolean
dictate_en_next (const char **ipa, guint most, GArray *ids, GArray *stress)
{
  const char *p = *ipa, *cut = NULL;
  guint cut_len = 0;
  gboolean cut_clause = FALSE, space = FALSE;
  gint64 how = 0;

  g_array_set_size (ids, 0);
  g_array_set_size (stress, 0);
  put (ids, stress, BOS, 0);
  while (*p)
    {
      const char *mark = *p ? strchr (",.?!;:", *p) : NULL;

      if (ids->len + 4 >= most && ids->len > 1)
        {
          /* full: back to where a clause ended, else a word */
          if (cut)
            {
              g_array_set_size (ids, cut_len);
              g_array_set_size (stress, cut_len);
              p = cut;
            }
          break;
        }
      if (mark)
        {
          gint64 id = COMMA + (mark - ",.?!;:");

          p++;
          space = FALSE;
          how = 0;
          if (last (ids) < FIRST_PHONE)
            continue;
          put (ids, stress, id, 0);
          if (id >= FULL_STOP && id <= EXCLAMATION)
            break;
          cut = p, cut_len = ids->len, cut_clause = TRUE;
        }
      else if (g_ascii_isspace (*p))
        {
          space = TRUE;
          if (!cut_clause && last (ids) >= FIRST_PHONE)
            cut = p, cut_len = ids->len;
          p++;
        }
      else if (*p == '(')
        {
          /* espeak-ng names the language of a word it reads by another's rules: "(ru)" */
          const char *end = strchr (p, ')');
          p = end ? end + 1 : p + 1;
        }
      else if (g_str_has_prefix (p, "ˈ"))
        p += strlen ("ˈ"), how = 1;
      else if (g_str_has_prefix (p, "ˌ"))
        p += strlen ("ˌ"), how = 2;
      else if (*p == '^' || *p == '-' || *p == '_')
        p++;
      else
        {
          if (space && last (ids) >= FIRST_PHONE)
            put (ids, stress, SPACE, 0);
          space = FALSE;
          p = phoneme (p, ids, stress, &how);
        }
    }
  *ipa = p;
  if (ids->len == 1)
    return FALSE;
  while (last (ids) == SPACE)
    {
      g_array_set_size (ids, ids->len - 1);
      g_array_set_size (stress, stress->len - 1);
    }
  /* without a mark at its end the last word breaks off */
  if (last (ids) >= FIRST_PHONE)
    put (ids, stress, *p ? COMMA : FULL_STOP, 0);
  put (ids, stress, EOS, 0);
  return TRUE;
}
