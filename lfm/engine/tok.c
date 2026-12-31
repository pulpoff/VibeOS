/* SPDX-License-Identifier: GPL-3.0-or-later */
/* tok.c: byte pair encoding.  Of all neighbouring parts whose joined text is a token, the pair with the lowest token id
 * is joined first; so a hash of the vocabulary replaces the table of merges. */
#include "tok.h"
#include <string.h>

struct tok { uint32_t magic, n, base, bits, ranges, bytes, pad[2]; uint32_t off[]; };
#define HASH(t) ((const int32_t *)((t)->off + (t)->n + 1))
#define COL(t) (HASH(t) + (1u << (t)->bits))
#define RANGE(t) ((const uint32_t *)(COL(t) + (t)->n))
#define TEXT(t) ((const uint8_t *)(RANGE(t) + (t)->ranges))

static int find(const struct tok *t, const uint8_t *s, int n)	/* token id of a byte string, or -1 */
{
	uint32_t x = 2166136261u, mask = (1u << t->bits) - 1;
	for (int i = 0; i < n; i++)
		x = (x ^ s[i]) * 16777619u;
	for (x = (x ^ x >> 15) & mask; HASH(t)[x] >= 0; x = (x + 1) & mask) {
		int k = HASH(t)[x];
		if ((int)(t->off[k + 1] - t->off[k]) == n && !memcmp(TEXT(t) + t->off[k], s, n))
			return k;
	}
	return -1;
}

static int piece(const struct tok *t, const uint8_t *s, int n, int32_t *out, int max)
{
	uint16_t at[513];		/* starts of the parts */
	int32_t join[513];		/* token of part i joined with part i+1 */
	int k = find(t, s, n), m = n, c = 0;

	if (k >= 0) {
		if (max > 0)
			out[0] = COL(t)[k];
		return max > 0;
	}
	for (int i = 0; i <= n; i++)
		at[i] = i;
	for (int i = 0; i + 1 < n; i++)
		join[i] = find(t, s + i, 2);
	for (;;) {
		int b = -1;
		for (int i = 0; i + 1 < m; i++)
			if (join[i] >= 0 && (b < 0 || join[i] < join[b]))
				b = i;
		if (b < 0)
			break;
		memmove(at + b + 1, at + b + 2, (m - b - 1) * sizeof *at);
		memmove(join + b, join + b + 1, (m - b - 1) * sizeof *join);
		m--;
		if (b + 1 < m)
			join[b] = find(t, s + at[b], at[b + 2] - at[b]);
		if (b)
			join[b - 1] = find(t, s + at[b - 1], at[b + 1] - at[b - 1]);
	}
	for (int i = 0; i < m && c < max; i++)
		out[c++] = COL(t)[find(t, s + at[i], at[i + 1] - at[i])];
	return c;
}

/* class of the character at s: 1 letter, 2 number, 3 space, 0 other; *w its bytes */
static int class(const struct tok *t, const uint8_t *s, int n, int *w)
{
	uint32_t c = s[0], lo = 0, hi = t->ranges;
	*w = c < 0x80 ? 1 : c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : c >= 0xc0 ? 2 : 1;
	if (*w > n)
		*w = 1;
	if (*w > 1) {
		c &= 0xff >> (*w + 1);
		for (int i = 1; i < *w; i++)
			c = c << 6 | (s[i] & 63);
	}
	while (lo < hi) {		/* first range that starts after c */
		uint32_t mid = (lo + hi) / 2;
		if ((RANGE(t)[mid] & 0xffffff) <= c)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo ? RANGE(t)[lo - 1] >> 24 : 0;
}

/* length of the next piece: 's 't 're 've 'm 'll 'd | [^\r\n L N]? L+ | N{1,3} | ' '? [^ space L N]+ [\r\n]* | \s*[\r\n]+ | \s+(?!\S) | \s+ */
static int next(const struct tok *t, const uint8_t *s, int n)
{
	int w, v, i, k = class(t, s, n, &w), j;

	if (s[0] == '\'' && n > 1) {
		int a = s[1] | 32, b = n > 2 ? s[2] | 32 : 0;
		if (a == 's' || a == 't' || a == 'm' || a == 'd')
			return 2;
		if ((a == 'r' && b == 'e') || (a == 'v' && b == 'e') || (a == 'l' && b == 'l'))
			return 3;
	}
	i = 0;
	if (k != 1 && k != 2 && s[0] != '\r' && s[0] != '\n')
		i = w;			/* one other character may lead a word */
	if (k == 1 || (i && i < n && class(t, s + i, n - i, &v) == 1)) {
		while (i < n && class(t, s + i, n - i, &v) == 1)
			i += v;
		return i;
	}
	if (k == 2) {
		for (i = j = 0; j < 3 && i < n && class(t, s + i, n - i, &v) == 2; j++)
			i += v;
		return i;
	}
	i = s[0] == ' ';
	if (i < n && class(t, s + i, n - i, &v) == 0) {
		while (i < n && class(t, s + i, n - i, &v) == 0)
			i += v;
		while (i < n && (s[i] == '\r' || s[i] == '\n'))
			i++;
		return i;
	}
	for (i = j = w = 0; i < n && class(t, s + i, n - i, &v) == 3; i += v) {
		if (s[i] == '\r' || s[i] == '\n')
			j = i + 1;	/* behind the last line break of the run */
		w = v;
	}
	return j ? j : i == n || i == w ? i : i - w;	/* the last space belongs to the next word */
}

int tok_encode(const void *tok, const char *text, int len, int special, int32_t *out, int max)
{
	const struct tok *t = tok;
	const uint8_t *s = (const uint8_t *)text;
	int n = 0;

	while (len > 0 && n < max) {
		int end = len, hit = -1, m;
		for (int i = 0; special && i < len && hit < 0; i++)
			if (s[i] == '<')
				for (uint32_t k = t->base; k < t->n; k++)
					if ((m = t->off[k + 1] - t->off[k]) <= len - i && m > 0 && !memcmp(s + i, TEXT(t) + t->off[k], m)) {
						end = i;
						hit = k;
						break;
					}
		for (int i = 0; i < end && n < max; i += m) {
			m = next(t, s + i, end - i);
			if (m > 512)
				m = 512;	/* bounds the quadratic search; only runs this long are cut */
			n += piece(t, s + i, m, out + n, max - n);
		}
		if (hit >= 0) {
			if (n < max)
				out[n++] = COL(t)[hit];
			end += t->off[hit + 1] - t->off[hit];
		}
		s += end;
		len -= end;
	}
	return n;
}

const char *tok_text(const void *tok, const int32_t *order, int column, int *len)
{
	const struct tok *t = tok;
	uint32_t k = column < (int)t->n ? (uint32_t)order[column] : 0;
	*len = column < (int)t->n ? (int)(t->off[k + 1] - t->off[k]) : 0;
	return (const char *)TEXT(t) + t->off[k];
}

int tok_special(const void *tok, const char *name)
{
	const struct tok *t = tok;
	for (uint32_t k = t->base; k < t->n; k++)
		if (t->off[k + 1] - t->off[k] == strlen(name) && !memcmp(TEXT(t) + t->off[k], name, strlen(name)))
			return COL(t)[k];
	return -1;
}
