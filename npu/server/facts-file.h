/* SPDX-License-Identifier: GPL-3.0-or-later */
/* facts-file.h: what the table's file looks like, for the one who reads it and the one who writes it (tools/facts.c) */
#ifndef FACTS_FILE_H
#define FACTS_FILE_H
#include <stdint.h>
#include <string.h>
#define FACTS_MAGIC "FACTS\0\2"
enum { CAPITAL = 1, CURRENCY, AUTHOR, DIRECTOR, COMPOSER, CREATOR, INVENTOR, BORNCOUNTRY, BORNCITY, NUMBER, SYMBOL, LANGUAGE, WATER, COUNTRY, CITY, ARCHITECT, FOUNDER, WROTE, FILMED, COMPOSED, CREATED, FOUND, BORN, DIED, EVENT, FOUNDED, BEGAN, ENDED, RELATIONS };	/* from BORN on: years */
struct facts_head { char magic[8]; uint32_t places, bytes, names, reserved; };	/* then the places, then the texts */
struct facts_place { uint8_t check[3], text[3]; };		/* text: where, in steps of four bytes; 0: empty.  A text: English \0 Russian \0 the name in Russian \0.  Four zeros behind the last, so that none is read past the end */
static inline uint64_t facts_texts(const struct facts_head *h) { return sizeof *h + (uint64_t)sizeof(struct facts_place) * h->places; }
static inline uint32_t facts_3(const uint8_t *b) { return b[0] | b[1] << 8 | (uint32_t)b[2] << 16; }
static inline uint32_t facts_at(const struct facts_head *h, uint64_t hash) { return (hash & 0xffffffff) * h->places >> 32; }
static inline uint64_t facts_hash(int relation, const char *s)
{
	uint64_t h = 14695981039346656037u ^ relation; h *= 1099511628211u;
	for (; *s; s++) h = (h ^ (unsigned char)*s) * 1099511628211u;
	return h ^ h >> 29;
}
/* Russian words without their endings: "Гамлета" = "Гамлет", "Звёздную ночь" = "Звёздная ночь".  Three letters stay */
static inline int facts_stems(char *t, int l)
{
	static const char *const END[] = { "ого", "его", "ому", "ему", "ыми", "ими", "ами", "ями", "иеи", "ая", "яя", "ую", "юю", "ое", "ее", "ие", "ые", "ои", "еи", "ии", "ыи", "ых", "их", "ым", "им", "ом", "ем", "ам", "ям", "ах", "ях", "ов", "ев", "ию", "ия", "ью", "а", "я", "у", "ю", "о", "е", "и", "ы", "ь" };
	int n = 0;
	for (int i = 0, k; i < l; i = k + 1) {
		for (k = i; k < l && t[k] != ' '; k++) ;
		int w = k - i;
		if ((unsigned char)t[i] >= 0xd0 && (unsigned char)t[i] <= 0xd1) {
			for (unsigned e = 0; e < sizeof END / sizeof *END; e++) { const int m = strlen(END[e]); if (w - m >= 6 && !memcmp(t + i + w - m, END[e], m)) { w -= m; break; } }
			if (w >= 10 && (!memcmp(t + i + w - 4, "ов", 4) || !memcmp(t + i + w - 4, "ев", 4))) w -= 4;		/* Булгакове, Булгаков; but not радио, радий */
		}
		if (n) t[n++] = ' ';
		memmove(t + n, t + i, w); n += w;
	}
	return n;
}
/* small letters and digits without accents, one space between words, none of the signs: "Amélie" = "amelie", "Moby-Dick" = "moby dick", "Ёлка" = "елка" */
static inline int facts_plain(const char *s, int n, char *to, int room, int name)
{
	static const char PLAIN[] = "aaaaaaaceeeeiiiidnooooo ouuuuytsaaaaaaaceeeeiiiidnooooo ouuuuytyaaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiiiiijjkkkllllllllllnnnnnnnnnoooooooorrrrrrssssssssttttttuuuuuuuuuuuuwwyyyzzzzzzs";	/* U+00C0 to U+017F */
	const unsigned char *c = (const unsigned char *)s, *end = c + n; int l = 0, gap = 0;
	while (c < end && l < room - 5) {
		unsigned u = *c++; const int more = u >= 0xf0 ? 3 : u >= 0xe0 ? 2 : u >= 0xc0 ? 1 : 0; if (more) u &= 0x3f >> more;
		for (int i = 0; i < more && c < end; i++) u = u << 6 | (*c++ & 63);
		if (u >= 'A' && u <= 'Z') u += 32;
		else if (u >= 0xc0 && u < 0x180) u = PLAIN[u - 0xc0];
		else if (u == 0x218 || u == 0x219) u = 's'; else if (u == 0x21a || u == 0x21b) u = 't';
		else if (u >= 0x410 && u < 0x430) u += 32; else if (u == 0x401 || u == 0x451) u = 0x435;
		if (u == 0x439) u = 0x438;		/* й = и: some write it as two signs */
		if (u == '\'' || u == 0x2019 || u == 0x2bc || u == 0x301 || u == 0x306 || u == 0x308 || u == 0xad) continue;
		if (!((u >= 'a' && u <= 'z') || (u >= '0' && u <= '9') || (u >= 0x370 && u < 0x2000) || u >= 0x3040)) { gap = l > 0; continue; }
		if (gap) to[l++] = ' ', gap = 0;
		if (u < 0x80) to[l++] = u; else if (u < 0x800) to[l++] = 0xc0 | u >> 6, to[l++] = 0x80 | (u & 63); else if (u < 0x10000) to[l++] = 0xe0 | u >> 12, to[l++] = 0x80 | (u >> 6 & 63), to[l++] = 0x80 | (u & 63);
	}
	l = facts_stems(to, l);
	to[l] = 0; if (name && l > 4 && !memcmp(to, "the ", 4)) l -= 4, memmove(to, to + 4, l + 1);
	return l;
}
#endif
