/* SPDX-License-Identifier: GPL-3.0-or-later */
/* clip.h: a sentence as the 77 numbers the image model reads (CLIP's word pieces). merges: the model's own list, one pair a line */
#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
enum { CL_HASH = 1 << 17, CL_WORDS = 49408 };
struct clip { char *text; const char *word[CL_WORDS]; uint8_t len[CL_WORDS], left[CL_WORDS]; int slot[CL_HASH]; char byte[256][4]; };
static uint32_t cl_hash(const char *s, int n) { uint32_t h = 2166136261u; for (int i = 0; i < n; i++) h = (h ^ (uint8_t)s[i]) * 16777619u; return h & (CL_HASH - 1); }
static int cl_find(const struct clip *c, const char *s, int n) { for (uint32_t h = cl_hash(s, n);; h = (h + 1) & (CL_HASH - 1)) { const int i = c->slot[h] - 1; if (i < 0) return -1; if (c->len[i] == n && !memcmp(c->word[i], s, (size_t)n)) return i; } }
static void cl_add(struct clip *c, int id, const char *s, int n, int left) { c->word[id] = s; c->len[id] = (uint8_t)n; c->left[id] = (uint8_t)left; uint32_t h = cl_hash(s, n); while (c->slot[h]) h = (h + 1) & (CL_HASH - 1); c->slot[h] = id + 1; }
static struct clip *clip_open(const char *merges, size_t size)
{
	struct clip *c = calloc(1, sizeof *c); char *p = c->text = malloc(size + 8192); int id = 0, extra = 0, order[256], k = 0;
	for (int b = 33; b < 127; b++) order[k++] = b; for (int b = 161; b < 173; b++) order[k++] = b; for (int b = 174; b < 256; b++) order[k++] = b; const int plain = k; for (int b = 0; b < 256; b++) { int in = 0; for (int i = 0; i < plain; i++) in |= order[i] == b; if (!in) order[k++] = b; }
	for (int i = 0; i < 256; i++) { const int b = order[i], u = i < plain ? b : 256 + extra++; if (u < 128) c->byte[b][0] = (char)u; else c->byte[b][0] = (char)(0xc0 | u >> 6), c->byte[b][1] = (char)(0x80 | (u & 63)); }
	for (int e = 0; e < 2; e++) for (int i = 0; i < 256; i++, id++) { const int n = (int)strlen(c->byte[order[i]]); memcpy(p, c->byte[order[i]], (size_t)n); if (e) memcpy(p + n, "</w>", 4); cl_add(c, id, p, n + 4 * e, 0); p += n + 4 * e; }
	const char *l = memchr(merges, '\n', size), *end = merges + size; for (l++; id < CL_WORDS - 2 && l < end; id++) { const char *e = memchr(l, '\n', (size_t)(end - l)), *s; if (!e) e = end; s = memchr(l, ' ', (size_t)(e - l)); if (!s) break; const int a = (int)(s - l), b = (int)(e - s - 1); memcpy(p, l, (size_t)a); memcpy(p + a, s + 1, (size_t)b); cl_add(c, id, p, a + b, a); p += a + b; l = e + 1; }
	return c;
}
static int clip_read(const struct clip *c, const char *text, int *ids)	/* how many pieces the sentence has, both marks included */
{
	int n = 0; ids[n++] = CL_WORDS - 2; const unsigned char *s = (const unsigned char *)text;
	while (*s && n < 76) {
		while (*s && isspace(*s)) s++; if (!*s) break;
		const unsigned char *e = s; const int kind = isalpha(*s) || *s > 127 ? 1 : isdigit(*s) ? 2 : 3; if (kind == 2) e++; else if (kind == 3 && *s == '\'' && isalpha(s[1])) { e++; while (isalpha(*e)) e++; } else while (*e && !isspace(*e) && (isalpha(*e) || *e > 127 ? 1 : isdigit(*e) ? 2 : 3) == kind) e++;
		struct { char t[200]; int n; } w[64]; int m = 0; for (; s < e && m < 64; s++, m++) { w[m].n = (int)strlen(c->byte[tolower(*s)]); memcpy(w[m].t, c->byte[*s < 128 ? tolower(*s) : *s], (size_t)w[m].n); } s = e; memcpy(w[m - 1].t + w[m - 1].n, "</w>", 4); w[m - 1].n += 4;
		for (;;) {			/* the pair that comes first in the list is joined, everywhere */
			int best = CL_WORDS, at = -1; for (int i = 0; i + 1 < m; i++) { char t[200]; if (w[i].n + w[i + 1].n >= 128) continue; memcpy(t, w[i].t, (size_t)w[i].n); memcpy(t + w[i].n, w[i + 1].t, (size_t)w[i + 1].n); const int id = cl_find(c, t, w[i].n + w[i + 1].n); if (id >= 512 && id < best && c->left[id] == w[i].n) best = id, at = i; }
			if (at < 0) break;
			for (int i = at; i + 1 < m; i++) { if (w[i].n + w[i + 1].n != c->len[best] || w[i].n != c->left[best] || memcmp(w[i].t, c->word[best], (size_t)w[i].n) || memcmp(w[i + 1].t, c->word[best] + w[i].n, (size_t)w[i + 1].n)) continue; memcpy(w[i].t + w[i].n, w[i + 1].t, (size_t)w[i + 1].n); w[i].n += w[i + 1].n; memmove(w + i + 1, w + i + 2, (size_t)(m - i - 2) * sizeof *w); m--; }
		}
		for (int i = 0; i < m && n < 76; i++) { const int id = cl_find(c, w[i].t, w[i].n); if (id >= 0) ids[n++] = id; }
	}
	const int all = n + 1; while (n < 77) ids[n++] = CL_WORDS - 1;
	return all;
}
