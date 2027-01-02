/* SPDX-License-Identifier: GPL-3.0-or-later */
/* names.c: reads gettext's compiled catalogues (.mo) themselves: gettext would need the language as the process' locale.  Opened with the first question, one table of
 * 32,768 places for all of them: a name is found at once */
#include "names.h"
#include <ctype.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
enum { PLACES = 1 << 15, FILES = 6, LONG = 80 };
static const char *const DOMAIN_[FILES] = { "iso_3166-1", "iso_4217", "iso_639-3", "libgweather-4.0-locations", "libgweather-4-locations", "iso_3166-2" };		/* the first that has a name counts */
enum { MONEY = 1 };
static struct { const char *name, *to; int from; } place[PLACES]; static int filled; static char now_in[8];

/* small letters, without accents: "Reykjavik" and "Reykjavík" are the same.  Returns the next one, 0: the end */
static int letter(const char **s, const char *end)
{
	static const char PLAIN[] = "AAAAAAACEEEEIIIIDNOOOOO*OUUUUYTsaaaaaaaceeeeiiiidnooooo/ouuuuyty"
		"AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIiIiJjKkkLlLlLlL"
		"lLlNnNnNnnNnOoOoOoOoRrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";		/* U+00C0 to U+017F */
	if (*s >= end) return 0;
	const unsigned char c = *(*s)++;
	if (c >= 0xc3 && c <= 0xc5 && *s < end) { const int u = (c & 31) << 6 | (*(*s)++ & 63); return tolower(PLAIN[u - 0xc0]); }
	if (c == 0xc8 && *s < end) { const int d = *(*s)++ & 0xff; return d == 0x98 || d == 0x99 ? 's' : d == 0x9a || d == 0x9b ? 't' : d; }
	return tolower(c);
}
static uint32_t hash(const char *s, int n) { uint32_t h = 2166136261u; const char *end = s + n; for (int c; (c = letter(&s, end));) h = (h ^ c) * 16777619u; return h; }
static int same(const char *a, const char *s, int n) { const char *ae = a + strlen(a), *se = s + n; for (int c, d;;) { c = letter(&a, ae); d = letter(&s, se); if (c != d) return 0; if (!c) return 1; } }
static int find(const char *s, int n)	/* its place, or the empty one where it belongs */
{
	uint32_t i = hash(s, n) % PLACES;
	while (place[i].name && !same(place[i].name, s, n)) i = (i + 1) % PLACES;
	return i;
}
static void take(const char *file, int which)
{
	struct stat st; const int f = open(file, O_RDONLY | O_CLOEXEC); if (f < 0) return;
	const char *m = fstat(f, &st) || st.st_size < 28 ? MAP_FAILED : mmap(NULL, st.st_size, PROT_READ, MAP_PRIVATE, f, 0); close(f);
	if (m == MAP_FAILED) return;
	const uint32_t *h = (const uint32_t *)m, n = h[2], from = h[3], to = h[4]; const uint64_t size = st.st_size;
	if (h[0] != 0x950412deu || from % 4 || to % 4 || from + 8ull * n > size || to + 8ull * n > size) return;
	for (uint32_t i = 0; i < n && filled < PLACES * 3 / 4; i++) {
		const uint32_t *a = (const uint32_t *)(m + from) + 2 * i, *b = (const uint32_t *)(m + to) + 2 * i;
		if (a[0] + (uint64_t)a[1] >= size || b[0] + (uint64_t)b[1] >= size || !a[0] || !b[0] || m[a[1] + a[0]] || m[b[1] + b[0]]) continue;
		const char *name = strchr(m + a[1], 4); name = name ? name + 1 : m + a[1];		/* "City in Egypt" ^D "Cairo" */
		const int l = strlen(name); if (!l || l > LONG) continue;
		const int k = find(name, l); if (!place[k].name) place[k].name = name, place[k].to = m + b[1], place[k].from = which, filled++;
	}
}
const char *name_translated(const char *s, const char *language)
{
	if (strncmp(now_in, language, sizeof now_in - 1)) {
		const char *root = getenv("VIBEOS_NPU_LOCALES") ?: "/usr/share/locale"; char p[512];
		memset(place, 0, sizeof place); filled = 0; snprintf(now_in, sizeof now_in, "%s", language);
		for (int i = 0; i < FILES; i++) { snprintf(p, sizeof p, "%s/%s/LC_MESSAGES/%s.mo", root, language, DOMAIN_[i]); take(p, i); }
		fprintf(stderr, "%d names in %s\n", filled, language);
	}
	static const char *const OWN[][2] = { { "Quito", "Кито" } };		/* where the translations are wrong */
	static char out[256]; int n, k = -1;
	while (*s == ' ') s++;
	if (!strncasecmp(s, "the ", 4)) s += 4;
	/* "Hanoi (formerly ...)", "Cairo, Egypt", "Kyoto." */
	for (const char *ends = "\n";; ends = *ends == '\n' ? "(\n" : "(,;\n") {
		for (n = strcspn(s, ends); n && strchr(" .!*", s[n - 1]); n--) ;
		if (!n) return NULL;
		if (n <= LONG && place[k = find(s, n)].name) break;
		if (strchr(ends, ',')) { k = -1; break; }
	}
	if (k < 0) {		/* "Japanese yen": of money the last word is enough */
		int from = n; while (from && s[from - 1] != ' ') from--;
		if (!from || n - from > LONG || !place[k = find(s + from, n - from)].name || place[k].from != MONEY) return NULL;
	}
	snprintf(out, sizeof out, "%s", place[k].to);
	if (!strcmp(language, "ru")) for (size_t i = 0; i < sizeof OWN / sizeof *OWN; i++) if (same(place[k].name, OWN[i][0], strlen(OWN[i][0]))) snprintf(out, sizeof out, "%s", OWN[i][1]);
			/* an answer of its own begins with a capital letter */
	unsigned char *o = (unsigned char *)out;
	if (*o >= 'a' && *o <= 'z') *o -= 32;
	else if (*o == 0xd0 && o[1] >= 0xb0) o[1] -= 0x20;
	else if (*o == 0xd1 && o[1] >= 0x80 && o[1] <= 0x8f) *o = 0xd0, o[1] += 0x20;
	return out;
}
