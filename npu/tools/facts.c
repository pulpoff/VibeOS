/* SPDX-License-Identifier: GPL-3.0-or-later */
/* facts.c FOLDER OUT: makes the table of facts (server/facts.c) from what tools/facts.sh fetched from Wikidata: FOLDER/raw/RELATION.tsv (in how many languages there is
 * an article, name en, name ru, answer en, answer ru) and FOLDER/alias/RELATION.tsv (articles, name, another name).  Of two things with one name the better known counts */
#include "../server/facts-file.h"
#include <stdio.h>
#include <stdlib.h>
enum { SUBJECTS = 1 << 21, PLACES = 1 << 22, TEXT = 96 << 20, ANSWERS = 3 };
static const char *const FILE_[RELATIONS] = { 0, "capital", "currency", "author", "director", "composer", "creator", "inventor", "borncountry", "borncity", "number", "symbol", "language", "water", "country", "city", "architect", "founder", "<author", "<director", "<composer", "<creator", "<inventor", "born", "died", "event", "founded", "began", "ended" };
static struct subject { uint64_t key; uint32_t n, text; char *en, *ru, *is[ANSWERS], *isr[ANSWERS]; char eng[ANSWERS]; int count; } *sub; static uint32_t *order, subs;
static struct place { uint64_t h; uint32_t text, n, second; uint8_t last; } *pl; static uint32_t names;
static struct seen { uint64_t h; uint32_t at; } *seen; static char *text; static uint32_t bytes = 4;
static char pool[200 << 20]; static size_t used;
static uint64_t mix(const char *s, uint64_t h) { for (; *s; s++) h = (h ^ (unsigned char)*s) * 1099511628211u; h = (h ^ 1) * 1099511628211u; return h ^ h >> 31; }
static char *field(char **l)	/* "..."@en, "..."^^<...>, 12 */
{
	char *s = *l, *e = s + strcspn(s, "\t\n"), *to; *l = *e ? e + 1 : e; *e = 0;
	if (*s != '"') return s;
	while (e > s && *e != '"') e--;
	*e = 0; for (char *c = to = ++s; *c; c++) if (*c != '\\' || !c[1]) *to++ = *c; else if (c[1] != '"' && c[1] != '\\') *to++ = ' ', c++;
	*to = 0; return s;
}
static char *keep(const char *s) { const size_t l = strlen(s) + 1; if (used + l > sizeof pool) exit(3); memcpy(pool + used, s, l); used += l; return pool + used - l; }
static uint32_t put(const char *en, const char *ru, const char *subject)
{
	const uint64_t h = mix(subject, mix(ru, mix(en, 7))); uint32_t i = h % PLACES;
	for (; seen[i].at; i = (i + 1) % PLACES) if (seen[i].h == h) return seen[i].at;
	const uint32_t at = bytes; bytes += sprintf(text + bytes, "%s", en) + 1; bytes += sprintf(text + bytes, "%s", ru) + 1; bytes += sprintf(text + bytes, "%s", subject) + 1; bytes = (bytes + 3) & ~3u; if (bytes > TEXT - 4096 || bytes >> 26) exit(4);
	seen[i].h = h; seen[i].at = at; return at;
}
static struct place *at(int relation, const char *name) { const uint64_t h = facts_hash(relation, name); uint32_t i = h % PLACES; while (pl[i].text && pl[i].h != h) i = (i + 1) % PLACES; pl[i].h = h; return pl + i; }
static void name_(int relation, const char *raw, uint32_t t, uint32_t n, int last)
{
	char p[400]; if (strlen(raw) > 150 || !facts_plain(raw, strlen(raw), p, sizeof p, 1)) return;
	struct place *z = at(relation, p); if (!z->text && ++names > PLACES * 3 / 4) exit(5);
	if (z->text == t && z->text) { if (n > z->n) z->n = n; return; }
	if (!z->text || n > z->n) z->second = z->text ? z->n : 0, z->text = t, z->n = n, z->last = last; else if (n > z->second) z->second = n;
}
static const char *surname(const char *s) { const char *c = strrchr(s, ' '); return c && !strchr(s, ',') && strlen(c) > 4 ? c + 1 : NULL; }
static const char *without_middle(const char *s)	/* Юрий Алексеевич Гагарин, Wolfgang Amadeus Mozart: nobody asks for it */
{
	static char t[200]; const char *a = strchr(s, ' '), *b = a ? strchr(a + 1, ' ') : NULL;
	if (!b || strchr(b + 1, ' ') || strlen(s) > 150 || strchr(s, ',')) return NULL;
	sprintf(t, "%.*s%s", (int)(a - s), s, b); return t;
}
static int year(char *o)	/* -0043-03-15T00:00:00Z */
{
	char t[32]; const int bc = *o == '-', y = abs(atoi(o)); if (!y || strlen(o) < 8) return 0;
	sprintf(t, bc ? "%d BC" : "%d", y); strcpy(o, t); return 1;
}
static void take(const char *dir, int r)
{
	const int back = *FILE_[r] == '<'; char f[600], *line = NULL; size_t room = 0; snprintf(f, sizeof f, "%s/raw/%s.tsv", dir, FILE_[r] + back); FILE *in = fopen(f, "r"); if (!in) { fprintf(stderr, "no %s\n", f); return; }
	memset(sub, 0, SUBJECTS * sizeof *sub); subs = 0; used = 0; const int person = r == BORN || r == DIED || r == BORNCITY || r == BORNCOUNTRY, small = person || r == CAPITAL || r == CURRENCY || r == NUMBER || r == SYMBOL || r == WATER || r == INVENTOR || r == EVENT || r >= FOUNDED || r == COUNTRY || r == CITY;
	while (getline(&line, &room, in) > 0) {
		char *l = line; const int n = atoi(field(&l)); char *en = field(&l), *ru = field(&l), *tag = l + strcspn(l, "\t\n"); const int english = tag - l > 3 && !memcmp(tag - 3, "@en", 3); char *o = field(&l), *or = field(&l); if (!n || !*en || !*o || strstr(o, "_:") || strlen(o) > 120 || strlen(or) > 200) continue;
		if (back) { char *x = en; en = o; o = x; x = ru; ru = or; or = x; }		/* the other way round: what has this person written?  The best known first */
		if (r >= BORN && !year(o)) continue;
		if (r == NUMBER && strchr(o, '.')) *strchr(o, '.') = 0;
		const uint64_t k = mix(en, mix(ru, back ? 0 : n)) | 1; uint32_t i = k % SUBJECTS; while (sub[i].key && sub[i].key != k) i = (i + 1) % SUBJECTS;
		struct subject *s = sub + i; if (!s->key) { if (subs > SUBJECTS / 2) exit(6); s->key = k; s->n = n; s->en = keep(en); s->ru = keep(ru); order[subs++] = i; }
		int is = s->count >= ((r >= BORN || r == CAPITAL || r == NUMBER || r == SYMBOL || r == WATER || r == COUNTRY || r == CITY) ? 1 : ANSWERS);
		for (int a = 0; a < s->count; a++) { char x[400], y[400]; facts_plain(o, strlen(o), x, sizeof x, 0); facts_plain(s->is[a], strlen(s->is[a]), y, sizeof y, 0); if (strcmp(x, y) && !(*or && !strcmp(or, s->isr[a]))) continue; is = 1; if (english && !s->eng[a]) s->is[a] = keep(o), s->eng[a] = 1; break; }	/* Lisboa, in all languages, and Lisbon */
		if (!is) s->eng[s->count] = english, s->is[s->count] = keep(o), s->isr[s->count++] = keep(or);
	}
	fclose(in); const uint32_t before = names;
	for (uint32_t k = 0; k < subs; k++) {
		struct subject *s = sub + order[k]; char en[800] = "", ru[1200] = "";
		for (int a = 0; a < s->count; a++) { if (a) strcat(en, ", "), strcat(ru, ", "); strcat(en, s->is[a]); strcat(ru, *s->isr[a] ? s->isr[a] : s->is[a]); }
		if (!strcmp(en, ru)) *ru = 0;
		s->text = put(en, ru, small ? s->ru : ""); name_(r, s->en, s->text, 2 * s->n, 0); if (*s->ru) name_(r, s->ru, s->text, 2 * s->n, 0);
		for (int z = 0; z < 2; z++) {		/* "Frankenstein; or, The Modern Prometheus" */
			char t[200]; const char *x = z ? s->ru : s->en, *e = strstr(x, "; ") ?: strstr(x, ", or ") ?: strstr(x, ", или "); if (e && e > x && e - x < 199) sprintf(t, "%.*s", (int)(e - x), x), name_(r, t, s->text, s->n, 0);
		}
		if ((person || back) && s->n >= 50) { const char *z = surname(s->en); if (z) name_(r, z, s->text, s->n, 1); z = surname(s->ru); if (z) name_(r, z, s->text, s->n, 1); }
		if (person || back) { const char *z = without_middle(s->en); if (z) name_(r, z, s->text, s->n, 0); z = without_middle(s->ru); if (z) name_(r, z, s->text, s->n, 0); }
	}
	snprintf(f, sizeof f, "%s/alias/%s.tsv", dir, person || back ? "person" : r == CURRENCY ? "capital" : r == SYMBOL ? "number" : FILE_[r]);
	if ((in = fopen(f, "r"))) {
		while (getline(&line, &room, in) > 0) {
			char *l = line, p[400]; const int n = atoi(field(&l)); char *s = field(&l), *a = field(&l); if (!n || !*a || strlen(s) > 150 || !facts_plain(s, strlen(s), p, sizeof p, 1)) continue;
			const struct place *z = at(r, p); if (z->text && (back || z->n == 2 * (uint32_t)n)) name_(r, a, z->text, n, 0);
		}
		fclose(in);
	}
	fprintf(stderr, "%-12s %6u things, %7u names\n", FILE_[r], subs, names - before);
}
int main(int c, char **v)
{
	if (c != 3) return 1;
	sub = calloc(SUBJECTS, sizeof *sub); order = calloc(SUBJECTS, sizeof *order); pl = calloc(PLACES, sizeof *pl); seen = calloc(PLACES, sizeof *seen); text = calloc(1, TEXT);
	for (int r = 1; r < RELATIONS; r++) take(v[1], r);
	struct facts_head h = { .magic = FACTS_MAGIC, .places = names * 5ull / 4 + 1, .bytes = bytes + 4 }; uint32_t lost = 0; struct facts_place *out = calloc(h.places, sizeof *out);
	for (uint32_t i = 0; i < PLACES; i++) if (pl[i].text) {
		if (pl[i].last && pl[i].second * 10 >= pl[i].n * 6) { lost++; continue; }	/* two Strausses: neither */
		uint32_t k = facts_at(&h, pl[i].h); while (facts_3(out[k].text)) k = k + 1 < h.places ? k + 1 : 0;
		for (int b = 0; b < 3; b++) out[k].check[b] = pl[i].h >> (40 + 8 * b), out[k].text[b] = (pl[i].text / 4) >> 8 * b;
		h.names++;
	}
	FILE *o = fopen(v[2], "w"); if (!o) return 2;
	fwrite(&h, sizeof h, 1, o); fwrite(out, sizeof *out, h.places, o); fwrite(text, 1, h.bytes, o); fclose(o);
	fprintf(stderr, "%u names, %u of them two people's and left out, table %.1f MB, texts %.1f MB\n", h.names, lost, sizeof *out * (double)h.places / 1e6, bytes / 1e6); return 0;
}
