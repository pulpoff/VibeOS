/* SPDX-License-Identifier: GPL-3.0-or-later */
/* facts.c: the file is a head, a table of places and the texts.  A place holds 24 bits of the name's hash and where its text is: nothing is read into
 * memory, a question touches two or three pages of it */
#include "facts.h"
#include "facts-file.h"
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
static const struct facts_head *table; static uint64_t size_;
enum { WORDS = 32, NAME = 400 };

int facts_open(const char *file)
{
	struct stat st; const int f = open(file, O_RDONLY | O_CLOEXEC); if (f < 0) return 0;
	const void *m = fstat(f, &st) || st.st_size < (off_t)sizeof *table ? MAP_FAILED : mmap(NULL, st.st_size, PROT_READ, MAP_PRIVATE, f, 0); close(f);
	if (m == MAP_FAILED) return 0;
	const struct facts_head *h = m; size_ = st.st_size;
	if (memcmp(h->magic, FACTS_MAGIC, 8) || !h->places || h->bytes < 4 || facts_texts(h) + h->bytes != size_ || memcmp((const char *)m + size_ - 4, "\0\0\0", 4)) { munmap((void *)m, size_); return 0; }
	table = h; madvise((void *)m, size_, MADV_RANDOM); return 1;
}
static const char *look(int relation, const char *name)
{
	const uint64_t h = facts_hash(relation, name); const struct facts_place *p = (const void *)(table + 1); uint32_t i = facts_at(table, h), t;
	for (uint32_t k = 0; (t = facts_3(p[i].text)) && k < table->places; i = i + 1 < table->places ? i + 1 : 0, k++) if (facts_3(p[i].check) == h >> 40 && 4ull * t < table->bytes) return (const char *)table + facts_texts(table) + 4ull * t;
	return NULL;
}
struct words { char text[NAME]; const char *w[WORDS]; int n; };
static void cut(struct words *q, const char *s, int n)
{
	q->n = 0; facts_plain(s, n, q->text, sizeof q->text, 0);
	for (char *c = q->text; *c && q->n < WORDS;) { q->w[q->n++] = c; c += strcspn(c, " "); if (*c) *c++ = 0; }
}
static int among(const char *w, const char *list)	/* "who/which": one of them?  By their stems, as the question's words */
{
	for (const char *c = list; *c && *c != ' ';) {
		char t[64]; const int n = strcspn(c, "/ "); memcpy(t, c, n); t[facts_stems(t, n)] = 0;
		if (!strcmp(t, w)) return 1;
		c += n; if (*c == '/') c++;
	}
	return 0;
}
/* what is asked for: the words before the name and behind it.  OPEN: what kind of thing it is decides ("who wrote the opera ...") */
enum { OPEN = 64 };
static const struct { uint8_t is; const char *before, *behind; } ASK[] = {
	{ AUTHOR | OPEN, "who wrote/authored", "" }, { AUTHOR | OPEN, "who is/was the author/writer of", "" }, { DIRECTOR, "who directed/filmed", "" }, { DIRECTOR, "who is/was the director of", "" },
	{ COMPOSER, "who composed", "" }, { COMPOSER, "who is/was the composer of", "" }, { CREATOR, "who painted/sculpted/drew", "" }, { CREATOR | OPEN, "who created/made/designed", "" },
	{ CREATOR, "which author/writer created/invented", "" }, { INVENTOR, "who invented/discovered/developed", "" }, { INVENTOR, "who was the inventor/discoverer of", "" },
	{ CAPITAL, "what is/s the capital of", "" }, { CAPITAL, "what is the capital city of", "" }, { CAPITAL, "capital of", "" }, { CURRENCY, "what is the currency/money of/in", "" }, { CURRENCY, "what/which currency is used in", "" }, { CURRENCY, "what is the currency used in", "" }, { CURRENCY, "what/which currency does", "use/have" },
	{ BORNCOUNTRY, "in which/what country was", "born" }, { BORNCOUNTRY, "which/what country was", "born in" }, { BORNCITY, "where was", "born" }, { BORNCITY, "in which/what city/town was", "born" },
	{ BORN, "when was", "born" }, { BORN, "in which/what year was", "born" }, { BORN, "which/what year was", "born" }, { BORN, "which/what year was", "born in" }, { DIED, "when did", "die" }, { DIED, "in which/what year did", "die" },
	{ NUMBER, "what is the atomic number of", "" }, { SYMBOL, "what is the symbol of/for", "" }, { SYMBOL, "what is the chemical symbol of/for", "" }, { WATER, "which/what river flows through", "" }, { WATER, "which/what river runs through", "" },
	{ COUNTRY, "in which/what country is/are", "" }, { COUNTRY, "in which/what country is/are", "located/situated" }, { COUNTRY, "which/what country is/are", "in" }, { COUNTRY, "which/what country is/are", "located/situated in" }, { CITY, "in which/what city is/are", "" }, { CITY, "in which/what city is/are", "located/situated" }, { CITY, "which/what city is/are", "in" }, { CITY, "which/what city is/are", "located/situated in" },
	{ ARCHITECT, "who designed/built", "" }, { ARCHITECT, "who was the architect of", "" }, { FOUNDER, "who founded/established", "" }, { FOUNDER, "who is/was the founder of", "" }, { LANGUAGE, "what is the official language/languages of/in", "" }, { LANGUAGE, "what are the official languages of/in", "" }, { LANGUAGE, "what/which language do they speak in", "" }, { LANGUAGE, "what/which language is spoken in", "" },
	{ FOUNDED, "when was", "founded/established/created" }, { FOUNDED, "in which/what year was", "founded/established/created" },
	{ EVENT, "when was/were", "" }, { EVENT, "in which/what year was/were", "" }, { EVENT, "when did", "happen/occur" }, { EVENT, "in which/what year did", "happen/occur" }, { BEGAN, "when did", "begin/start" }, { BEGAN, "in which/what year did", "begin/start" }, { ENDED, "when did", "end/finish" }, { ENDED, "in which/what year did", "end/finish" }, { EVENT, "when did", "take place" }, { EVENT, "in which/what year did", "take place" },
	{ AUTHOR | OPEN, "кто написал/написала/автор", "" }, { AUTHOR | OPEN, "кто является автором", "" }, { DIRECTOR, "кто снял/режиссер/поставил", "" }, { DIRECTOR, "кто снимал", "" }, { COMPOSER, "кто сочинил/композитор", "" },
	{ CREATOR, "кто нарисовал", "" }, { CREATOR | OPEN, "кто создал/придумал/изваял", "" }, { CREATOR, "какои писатель придумал/создал", "" }, { INVENTOR, "кто изобрел/открыл/придумал/создал/разработал", "" },
	{ CAPITAL, "какая/назови столица/столицу у", "" }, { CAPITAL, "какая столица", "" }, { CAPITAL, "столица", "" }, { CURRENCY, "какая валюта/денежная у/в", "" },
	{ BORNCOUNTRY, "в какои стране родился/родилась", "" }, { BORNCITY, "где родился/родилась", "" }, { BORNCITY, "в каком городе родился/родилась", "" },
	{ BORN, "когда родился/родилась", "" }, { BORN, "в каком году родился/родилась", "" }, { DIED, "когда умер/умерла/погиб/погибла", "" }, { DIED, "в каком году умер/умерла/погиб/погибла", "" },
	{ NUMBER, "какои атомныи номер у", "" }, { SYMBOL, "какои символ у", "" }, { SYMBOL, "какои химическии символ у", "" }, { WATER, "какая река протекает/течет через/в", "" }, { WATER, "на какои реке стоит/находится", "" },
	{ FOUNDED, "в каком году основан/основали/основана/основано/построен/построена/построили", "" }, { FOUNDED, "когда основан/основали/основана/основано/построен/построена/построили", "" },
	{ EVENT, "в каком году был/произошла/произошел/состоялась/состоялся/случилась/случился/прошла/прошел", "" }, { EVENT, "когда был/произошла/произошел/состоялась/состоялся/случилась/случился/прошла/прошел", "" },
	{ BEGAN, "когда началась/начался", "" }, { BEGAN, "в каком году началась/начался", "" }, { ENDED, "когда закончилась/закончился/кончилась/кончился", "" }, { ENDED, "в каком году закончилась/закончился/кончилась/кончился", "" },
	{ COUNTRY, "в какои стране находится/стоит/расположен/лежит", "" }, { CITY, "в каком городе находится/стоит/расположен", "" }, { ARCHITECT, "кто построил/архитектор/спроектировал", "" }, { FOUNDER, "кто основал/основатель", "" }, { LANGUAGE, "какои официальныи/государственныи язык в", "" }, { LANGUAGE, "на каком языке говорят в", "" } };
static const struct { uint8_t is; const char *words; } KIND[] = {	/* words that only say what kind of thing the name is */
	{ AUTHOR, "novel/book/play/poem/story/tale/tragedy/comedy/epic/short/fairy/роман/романа/книгу/книги/пьесу/пьесы/поэму/поэмы/рассказ/рассказа/повесть/повести/сказку/сказки/трагедию/комедию/стихотворение/стихотворения" },
	{ DIRECTOR, "film/movie/фильм/фильма/кино/кинофильм/мультфильм" }, { COMPOSER, "opera/ballet/symphony/song/music/piece/musical/waltz/оперу/оперы/балет/балета/симфонию/симфонии/песню/песни/музыку/музыки/мюзикл/вальс" },
	{ CREATOR, "painting/picture/sculpture/statue/fresco/character/картину/скульптуру/статую/фреску/персонажа/героя/образ" },
	{ 0, "the/a/an/element/chemical/country/state/city/of/for/to/famous/элемент/элемента/страны/страна/стране/государства/города/город/у/к/знаменитыи/знаменитую/химическии/химического" } };

static int pre(const char *a, const char *b) { int n = 0; while (a[n] && a[n] == b[n]) n++; return n; }
static int said(const char *name, const struct words *q)	/* endings may differ: Кения, Кении */
{
	struct words w; cut(&w, name, strlen(name)); if (!w.n) return 0;
	for (int i = 0; i < w.n; i++) {
		const int l = strlen(w.w[i]), letters = (unsigned char)w.w[i][0] >= 0x80 ? 2 : 1; int is = l <= 2 * letters;
		for (int k = 0; k < q->n && !is; k++) { const int n = pre(w.w[i], q->w[k]), d = (int)strlen(q->w[k]) - l; is = n >= 3 * letters - letters + 1 && n > l - 4 * letters && d < 4 * letters && d > -4 * letters; }
		if (!is) return 0;
	}
	return 1;
}
static int words_match(const struct words *q, int at, const char *list)	/* how many of them, -1: they are others */
{
	int n = 0;
	for (const char *c = list; *c; c += strcspn(c, " "), c += *c == ' ', n++) if (at + n < 0 || at + n >= q->n || !among(q->w[at + n], c)) return -1;
	return n;
}
static int count(const char *list) { int n = *list != 0; for (; *list; list++) n += *list == ' '; return n; }
/* "the author of Hamlet" in the place of a name: one relation behind the other, as matrices are multiplied */
static const struct { uint8_t is; const char *before, *behind; } INNER[] = { { AUTHOR, "author/writer of", "" }, { DIRECTOR, "director of", "" }, { COMPOSER, "composer of", "" }, { CREATOR, "painter/creator/sculptor of", "" }, { INVENTOR, "inventor/discoverer of", "" },
	{ ARCHITECT, "architect of", "" }, { FOUNDER, "founder of", "" }, { CAPITAL, "capital of", "" }, { CAPITAL, "capital city of", "" }, { AUTHOR, "man/woman/person/writer who wrote", "" }, { DIRECTOR, "man/woman/person who directed", "" }, { CREATOR, "man/woman/person/artist/painter who painted", "" }, { INVENTOR, "man/woman/person who invented/discovered", "" },
	{ BORNCOUNTRY, "country where", "was born" }, { BORNCITY, "city/town where", "was born" }, { COUNTRY, "country where", "is/stands/lies" }, { BORNCITY, "birthplace of", "" },
	{ AUTHOR, "автор", "" }, { DIRECTOR, "режиссер", "" }, { COMPOSER, "композитор", "" }, { CREATOR, "создатель/художник/скульптор", "" }, { INVENTOR, "изобретатель/создатель/первооткрыватель", "" }, { ARCHITECT, "архитектор", "" }, { FOUNDER, "основатель", "" }, { CAPITAL, "столица", "" },
	{ AUTHOR, "человек/писатель/поэт которыи написал", "" }, { DIRECTOR, "человек/режиссер которыи снял", "" }, { CREATOR, "человек/художник которыи написал/нарисовал", "" }, { INVENTOR, "человек/ученыи которыи изобрел/открыл", "" }, { BORNCOUNTRY, "страна где/которои родился/родилась", "" }, { BORNCOUNTRY, "страна в которои родился/родилась", "" }, { BORNCITY, "город где родился/родилась", "" }, { BORNCITY, "город в котором родился/родилась", "" } };
/* "Вьетнама" has lost its ending, "Вьетнам" another one that is none; "Египта", but "Египет" */
static const char *look_again(int relation, const char *name)
{
	char t[NAME]; int l = strlen(name); if (l < 8 || l > NAME - 8 || strchr(name, ' ') || (unsigned char)*name < 0xd0) return NULL;
	memcpy(t, name, l + 1);
	if (!memcmp(t + l - 2, "м", 2)) { t[facts_stems(t, l)] = 0; return strcmp(t, name) ? look(relation, t) : NULL; }
	memmove(t + l, t + l - 2, 3); memcpy(t + l - 2, "е", 2); return look(relation, t);
}
static const char *reach(const struct words *q, int from, int to, int is, int open, const struct words *own, int *relation, int deep)
{
	for (int i = from; i < to; i++) {
		char name[NAME] = ""; for (int k = i, n = 0; k < to; k++) n += snprintf(name + n, sizeof name - n, k > i ? " %s" : "%s", q->w[k]);
		const char *t = look(is, name); if (!t) t = look_again(is, name);
		if (t) { const char *ru = t + strlen(t) + 1, *subject = ru + strlen(ru) + 1; if (!own || said(name, own) || said(subject, own)) { *relation = is; return t; } }
		for (size_t a = 0; deep < 3 && a < sizeof INNER / sizeof *INNER; a++) {
			const int n = words_match(q, i, INNER[a].before), tail = count(INNER[a].behind); int r;
			if (n < 0 || i + n >= to - tail || (tail && words_match(q, to - tail, INNER[a].behind) < 0) || !(t = reach(q, i + n, to - tail, INNER[a].is, 0, own, &r, deep + 1))) continue;
			facts_plain(t, strlen(t), name, sizeof name, 1); const char *u = look(is, name);		/* its answer is the name that is asked for */
			if (!u && strchr(t, ',')) facts_plain(t, strcspn(t, ","), name, sizeof name, 1), u = look(is, name);
			if (u) { *relation = is; return u; }
		}
		int kind = -1; for (size_t k = 0; k < sizeof KIND / sizeof *KIND; k++) if (among(q->w[i], KIND[k].words)) { kind = KIND[k].is; break; }
		if (kind < 0) break;
		if (kind && open) is = kind;
	}
	return NULL;
}
static const char *find(const struct words *q, const struct words *own, int *relation)	/* own: the user's words, where q is not them */
{
	for (size_t a = 0; a < sizeof ASK / sizeof *ASK; a++) {
		const int from = words_match(q, 0, ASK[a].before), tail = count(ASK[a].behind), to = q->n - tail;
		if (from < 0 || to <= from || (tail && words_match(q, to, ASK[a].behind) < 0)) continue;
		const char *t = reach(q, from, to, ASK[a].is & (OPEN - 1), ASK[a].is & OPEN, own, relation, 0);
		if (t) return t;
	}
	return NULL;
}
const char *fact_of(const char *question, const char *english, int russian)
{
	static char out[512]; struct words q, e; int is = 0; if (!table) return NULL;
	cut(&q, question, strcspn(question, "?\n")); const char *t = find(&q, NULL, &is);
	if (!t && english) { while (*english == ' ' || *english == '\n') english++; cut(&e, english, strcspn(english, "?\n")); t = find(&e, &q, &is); }
	if (!t) return NULL;
	const char *ru = t + strlen(t) + 1, *s = russian && *ru ? ru : t;
	if (is >= BORN && is <= FOUNDED) {
		const int n = strcspn(s, " "), bc = s[n] != 0;
		snprintf(out, sizeof out, russian ? "В %.*s году%s." : "In %.*s%s.", n, s, !bc ? "" : russian ? " до нашей эры" : " BC");
	}
	else snprintf(out, sizeof out, s[strlen(s) - 1] == '.' ? "%.480s" : "%.480s.", s);
	return out;
}

/* "Who directed the film Quiet Lanterns of Oslo?": the table has the director of every film that is known at all, and not this one.  fact_of() has looked */
int fact_missing(const char *question)
{
	struct words q; if (!table) return 0;
	cut(&q, question, strcspn(question, "?\n"));
	for (size_t a = 0; a < sizeof ASK / sizeof *ASK; a++) {
		const int is = ASK[a].is & (OPEN - 1); if (is != AUTHOR && is != DIRECTOR && is != COMPOSER && is != CREATOR && is != CAPITAL) continue;
		const int n = words_match(&q, 0, ASK[a].before); if (n > 0 && n < q.n) return 1;
	}
	return 0;
}

const char *facts_about(const char *question, int russian)
{
	static const struct { uint8_t is; const char *en, *ru; } SAY[] = { { CAPITAL, "capital", "столица" }, { LANGUAGE, "official language", "государственный язык" }, { CURRENCY, "currency", "валюта" },
		{ BORN, "born", "год рождения" }, { BORNCITY, "place of birth", "место рождения" }, { DIED, "died", "год смерти" }, { WROTE, "wrote", "написал" }, { FILMED, "directed", "снял фильмы" }, { COMPOSED, "composed", "сочинил" }, { CREATED, "created", "создал" }, { FOUND, "discovered or invented", "открыл или изобрёл" },
		{ AUTHOR, "author", "автор" }, { DIRECTOR, "director", "режиссёр" }, { COMPOSER, "composer", "композитор" }, { CREATOR, "created by", "создатель" }, { INVENTOR, "discovered or invented by", "открыл или изобрёл" }, { ARCHITECT, "architect", "архитектор" }, { FOUNDER, "founded by", "основатель" },
		{ NUMBER, "atomic number", "атомный номер" }, { SYMBOL, "symbol", "символ" }, { EVENT, "year", "год" }, { BEGAN, "began", "начало" }, { ENDED, "ended", "конец" }, { FOUNDED, "founded", "год основания" }, { CITY, "city", "город" }, { COUNTRY, "country", "страна" } };
	static const uint8_t KEY[] = { CAPITAL, BORN, NUMBER, EVENT, BEGAN, AUTHOR, CREATOR, DIRECTOR, COMPOSER, ARCHITECT, INVENTOR, FOUNDED, COUNTRY };		/* what kind of thing it is: the first that is known */
	static char out[1200]; struct words q; if (!table) return NULL;
	cut(&q, question, strlen(question));
	static const char *const ABOUT[] = { "tell me about", "tell me more about", "tell me something about", "tell me briefly about", "what do you know about", "who is/was/s", "what is/was/s/are/were", "расскажи/рассказать о/об/про", "расскажи мне о/об/про", "расскажи кратко/коротко/подробнее о/об/про", "что ты знаешь о/об/про", "кто такои/такая/такие", "кто это/был", "что такое", "что за" };
	int from = -1, kind = 0; for (size_t a = 0; a < sizeof ABOUT / sizeof *ABOUT; a++) { const int n = words_match(&q, 0, ABOUT[a]); if (n > from) from = n; }
	for (int i = from; from > 0 && i < q.n; i++) {		/* the name is all that is left, but for words like "the film" */
		char name[NAME]; int n = 0; for (int k = i; k < q.n; k++) n += snprintf(name + n, sizeof name - n, k > i ? " %s" : "%s", q.w[k]);
		if (i > from) { int is = -1; for (size_t k = 0; k < sizeof KIND / sizeof *KIND; k++) if (among(q.w[i - 1], KIND[k].words)) { is = KIND[k].is; break; } if (is < 0) break; if (is) kind = is; }
		for (size_t k = 0; k < sizeof KEY; k++) {
			if ((kind && KEY[k] != kind) || !look(KEY[k], name)) continue;
			if (!kind && KEY[k] != CAPITAL && KEY[k] != NUMBER && KEY[k] != BORN && !strchr(name, ' ')) continue;		/* "What is love?" does not ask for the series of that name */
			const int is = KEY[k], person = is == BORN, work = is == AUTHOR || is == CREATOR || is == DIRECTOR || is == COMPOSER; int o = 0;
			for (size_t f = 0; f < sizeof SAY / sizeof *SAY; f++) {
				const int r = SAY[f].is, human = (r >= WROTE && r <= FOUND) || r == BORN || r == DIED || r == BORNCITY;
				if (human != person || (work && r != is && r != COUNTRY) || (!work && !person && (r == AUTHOR || r == CREATOR || r == DIRECTOR || r == COMPOSER)) || (is == CAPITAL && r != CAPITAL && r != CURRENCY && r != LANGUAGE && r != FOUNDED) || ((is == EVENT || is == BEGAN) && r == COUNTRY)) continue;
				const char *t = look(r, name); if (!t) continue;
				const char *ru = t + strlen(t) + 1; o += snprintf(out + o, sizeof out - o, "%s%s: %.200s", o ? "; " : "", russian ? SAY[f].ru : SAY[f].en, russian && *ru ? ru : t); if (o > 900) break;
			}
			return o ? out : NULL;
		}
	}
	return NULL;
}
