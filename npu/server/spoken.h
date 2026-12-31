/* SPDX-License-Identifier: GPL-3.0-or-later */
/* spoken.h: what the user said, for the values the model is bad at.  LFM3 chooses the action well and reads times and numbers badly ("half past
 * seven" became 07:00, 17 x 23 became 1173): those are read out of the user's own words here, in English and Russian. */
#ifndef SPOKEN_H
#define SPOKEN_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { WORDS = 256, WORD = 48 };
struct spoken { char w[WORD]; int n; };		/* a word in small letters; its number, -1: none */
static struct spoken word[WORDS]; static int nword;

static int number_word(const char *w)
{
	static const struct { const char *w; int n; } N[] = {
		{ "one", 1 }, { "two", 2 }, { "three", 3 }, { "four", 4 }, { "five", 5 }, { "six", 6 }, { "seven", 7 }, { "eight", 8 }, { "nine", 9 }, { "ten", 10 },
		{ "eleven", 11 }, { "twelve", 12 }, { "thirteen", 13 }, { "fourteen", 14 }, { "fifteen", 15 }, { "sixteen", 16 }, { "seventeen", 17 },
		{ "eighteen", 18 }, { "nineteen", 19 }, { "twenty", 20 }, { "thirty", 30 }, { "forty", 40 }, { "fifty", 50 },
		{ "один", 1 }, { "одну", 1 }, { "одна", 1 }, { "два", 2 }, { "две", 2 }, { "три", 3 }, { "четыре", 4 }, { "пять", 5 }, { "шесть", 6 }, { "семь", 7 },
		{ "восемь", 8 }, { "девять", 9 }, { "десять", 10 }, { "одиннадцать", 11 }, { "двенадцать", 12 }, { "тринадцать", 13 }, { "четырнадцать", 14 },
		{ "пятнадцать", 15 }, { "шестнадцать", 16 }, { "семнадцать", 17 }, { "восемнадцать", 18 }, { "девятнадцать", 19 }, { "двадцать", 20 },
		{ "тридцать", 30 }, { "сорок", 40 }, { "пятьдесят", 50 }, { "пяти", 5 }, { "десяти", 10 }, { "пятнадцати", 15 }, { "четверти", 15 }, { "двадцати", 20 },
	};
	if (*w && strspn(w, "0123456789") == strlen(w) && strlen(w) < 5) return atoi(w);
	for (size_t i = 0; i < sizeof N / sizeof *N; i++) if (!strcmp(N[i].w, w)) return N[i].n;
	return -1;
}
static int split(const char *s, struct spoken *to, int max)	/* "7:30" as 7 and 30, "twenty five" as 25; Latin and Cyrillic letters */
{
	int k = 0, n = 0;
	for (const unsigned char *p = (const unsigned char *)s;; p++) {
		int c = *p, d = c ? p[1] : 0, digit = c >= '0' && c <= '9', latin = (c | 32) >= 'a' && (c | 32) <= 'z';
		char *w = to[k].w;
		if ((digit || latin || (c >= 0xc3 && d)) && n < WORD - 4 && k < max - 1) {
			if (digit || latin) { w[n++] = c >= 'A' && c <= 'Z' ? c | 32 : c; continue; }
			p++;
			if (c == 0xd0 && d >= 0x90 && d <= 0x9f) d += 0x20;
			else if (c == 0xd0 && d >= 0xa0 && d <= 0xaf) c = 0xd1, d -= 0x20;
			else if ((c == 0xd1 && d == 0x91) || (c == 0xd0 && d == 0x81)) c = 0xd0, d = 0xb5;
			w[n++] = c; w[n++] = d;
			continue;
		}
		if (n) {
			w[n] = 0; n = 0; to[k].n = number_word(w);
			if (k && to[k].n > 0 && to[k].n < 10 && to[k - 1].n >= 20 && to[k - 1].n % 10 == 0 && !strspn(w, "0123456789")) to[k - 1].n += to[k].n;
			else k++;
		}
		if (!c) return k;
	}
}
static void listen_to(const char *s) { nword = split(s, word, WORDS); }
static const char *W(int i) { return i >= 0 && i < nword ? word[i].w : ""; }
static int among(const char *w, const char *list)
{
	size_t n = strlen(w);
	for (const char *p = list; n && (p = strstr(p, w)); p += n) if ((p == list || p[-1] == ' ') && (p[n] == ' ' || !p[n])) return 1;
	return 0;
}
static int spoken_time(char out[8])		/* "HH:MM" */
{
	static const char *const ORD[] = { "первого", "второго", "третьего", "четвертого", "пятого", "шестого", "седьмого", "восьмого", "девятого", "десятого", "одиннадцатого", "двенадцатого" };
	int h = -1, m = 0;
	for (int i = 0; i < nword && h < 0; i++) {
		int j = i + 1;
		if (!strcmp(W(i), "без") && j < nword && word[j].n > 0) {		/* без десяти восемь */
			m = word[j++].n;
			if (!strncmp(W(j), "минут", 10)) j++;
			h = !strcmp(W(j), "час") ? 1 : j < nword ? word[j].n : -1;
			if (h > 0) h = (h + 23) % 24, m = 60 - m;
			continue;
		}
		for (int k = 0; k < 12; k++) if (!strcmp(W(i), ORD[k]) || (!strncmp(W(i), "пол", 6) && !strcmp(W(i) + 6, ORD[k]))) {	/* половина, четверть, десять минут восьмого */
			int v = strcmp(W(i), ORD[k]) || !strncmp(W(i - 1), "половин", 14) ? 30 : !strcmp(W(i - 1), "четверть") ? 15 : !strncmp(W(i - 1), "минут", 10) && i > 1 ? word[i - 2].n : -1;
			if (v > 0) h = k ? k : 12, m = v;
		}
		if (h >= 0) break;
		if (among(W(i), "past after to before") && i && i + 1 < nword) {
			int q = !strcmp(W(i - 1), "half") ? 30 : !strcmp(W(i - 1), "quarter") ? 15 : !strncmp(W(i - 1), "minute", 6) && i > 1 ? word[i - 2].n : word[i - 1].n, to = among(W(i), "to before");
			if (q > 0 && q < 60 && word[i + 1].n > 0 && word[i + 1].n < 13) h = to ? (word[i + 1].n + 23) % 24 : word[i + 1].n, m = to ? 60 - q : q;
		}
	}
	for (int i = 0; i < nword && h < 0; i++) {
		if (word[i].n < 0 || word[i].n > 23 || !strncmp(W(i + 1), "минут", 10) || !strncmp(W(i + 1), "minute", 6) || !strncmp(W(i + 1), "second", 6) || !strncmp(W(i + 1), "секунд", 12)) continue;
		int j = i + 1;
		h = word[i].n;
		if (!strncmp(W(j), "час", 6) || among(W(j), "o clock")) j++;
		if (j < nword && word[j].n >= 0 && word[j].n < 60) m = word[j].n;
	}
	if (h < 0 || h > 23 || m < 0 || m > 59) return 0;
	for (int i = 0; i < nword; i++) {
		if (h < 12 && among(W(i), "pm evening afternoon tonight вечера вечером дня")) h += 12;
		if (h == 12 && among(W(i), "am ночи")) h = 0;
	}
	return snprintf(out, 8, "%02d:%02d", h, m);
}
static int heard(const char *v)		/* is every word of this value among the user's, endings aside? */
{
	static struct spoken mine[WORDS]; int k = split(v, mine, WORDS), all = 1;
	for (int i = 0; i < k && all; i++) {
		size_t l = strlen(mine[i].w), c = l > 8 ? l - 4 : l > 4 ? l - 2 : l;
		all = 0;
		for (int j = 0; j < nword && !all; j++) all = !strncmp(word[j].w, mine[i].w, c);
	}
	return all && k;
}
#endif
