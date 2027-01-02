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
enum { PLACES = 1 << 15, FILES = 5, LONG = 80 };
static const char *const DOMAIN_[FILES] = { "iso_3166-1", "iso_4217", "iso_639-3", "libgweather-4-locations", "libgweather-4.0-locations" };		/* the first that has a name counts */
static struct { const char *name, *to; } place[PLACES]; static int filled; static char now_in[8];

static uint32_t hash(const char *s, int n) { uint32_t h = 2166136261u; while (n--) h = (h ^ (unsigned char)tolower((unsigned char)*s++)) * 16777619u; return h; }
static int find(const char *s, int n)	/* its place, or the empty one where it belongs */
{
	uint32_t i = hash(s, n) % PLACES;
	while (place[i].name && !(strlen(place[i].name) == (size_t)n && !strncasecmp(place[i].name, s, n))) i = (i + 1) % PLACES;
	return i;
}
static void take(const char *file)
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
		const int k = find(name, l); if (!place[k].name) place[k].name = name, place[k].to = m + b[1], filled++;
	}
}
const char *name_translated(const char *s, const char *language)
{
	if (strncmp(now_in, language, sizeof now_in - 1)) {
		const char *root = getenv("VIBEOS_NPU_LOCALES") ?: "/usr/share/locale"; char p[512];
		memset(place, 0, sizeof place); filled = 0; snprintf(now_in, sizeof now_in, "%s", language);
		for (int i = 0; i < FILES; i++) { snprintf(p, sizeof p, "%s/%s/LC_MESSAGES/%s.mo", root, language, DOMAIN_[i]); take(p); }
		fprintf(stderr, "%d names in %s\n", filled, language);
	}
	while (*s == ' ') s++;
	if (!strncasecmp(s, "the ", 4)) s += 4;
	int n = strlen(s); while (n && strchr(" .!\n", s[n - 1])) n--;
	if (!n || n > LONG) return NULL;
	return place[find(s, n)].to;
}
