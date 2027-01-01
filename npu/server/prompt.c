/* SPDX-License-Identifier: GPL-3.0-or-later */
/* prompt.c: a chat request as LFM3's own text, and LFM3's text as an answer.  All that is known here about LFM3 and about Vibe's actions was found by
 * asking Vibe's own test requests (test/vibe.py). */
#define _GNU_SOURCE
#include "prompt.h"
#include "json.h"
#include "spoken.h"
#include "../engine/tok.h"
#include <stdarg.h>
#include <strings.h>

static void add(struct prompt *p, const char *f, ...) __attribute__((format(printf, 2, 3)));
static void add(struct prompt *p, const char *f, ...)
{
	va_list v; int room = P_MAX - p->len, n;
	va_start(v, f); n = vsnprintf(p->text + p->len, room, f, v); va_end(v);
	p->len += n < room ? n : room - 1;
}
static void add_text(struct prompt *p, const char *v) { p->len += js_text(v, p->text + p->len, P_MAX - p->len); }
static void add_spaced(struct prompt *p, const char *v) { if (v && P_MAX - p->len > 16) p->len += js_spaced(v, p->text + p->len, P_MAX - p->len); }
static void add_content(struct prompt *p, const char *v, int sees)	/* a string, or a list of texts and pictures */
{
	if (!v) return;
	if (*v == '"') { add_text(p, v); return; }
	for (const char *i = js_item(v); i; i = js_next(i)) {
		const char *u = js_member(i, "image_url");
		if (u && *u == '{') u = js_member(u, "url");
		if (!u) add_text(p, js_member(i, "text"));
		else if (!sees || strncmp(u, "\"data:image/", 12)) add(p, "(a picture, which you cannot see) ");
		else p->picture = u, add(p, "<|vision_start|><|image|><|vision_end|>");		/* the newest one is looked at, the others stay an empty mark */
	}
}
static int from_vibe(const char *messages)	/* Vibe shows an app's screen in the middle of a task and says so */
{
	int yes = 0;
	for (const char *m = js_item(messages); m; m = js_next(m)) if (js_is(js_member(m, "role"), "user")) {
		yes = 0;
		for (const char *i = js_item(js_member(m, "content")); i; i = js_next(i)) { const char *t = js_member(i, "text"); yes |= t && !strncmp(t, "\"(Not from the user", 19); }
	}
	return yes;
}

/* ---- the actions on offer */
static const char *function(const char *tool) { const char *f = js_member(tool, "function"); return f ? f : tool; }
static int all_actions;
static int everyday(const char *f)	/* of all of Vibe's actions this small model picks well among some thirty; someone else's are all on offer */
{
	static const char *const N[] = {
		"get_battery", "get_time", "get_alarms", "set_alarm", "cancel_alarm", "set_timer", "cancel_timer", "set_flashlight", "set_wifi_bluetooth",
		"set_volume", "set_brightness", "media_control", "open_app", "propose_call", "propose_message", "get_messages", "get_recent_calls", "get_weather",
		"get_events", "navigate_to", "web_search", "answer_call", "decline_call", "find_contacts", "get_storage", "get_wifi_bluetooth",
		"get_mobile_network", "what_did_i_miss", "get_place_hours", "propose_contact", "propose_event", "open_settings_page",
	};
	const char *name = js_member(f, "name");
	if (!name || *name != '"') return 0;
	if (all_actions) return 1;
	for (size_t i = 0; i < sizeof N / sizeof *N; i++) if (js_is(name, N[i])) return 1;
	return 0;
}
static void add_action(struct prompt *p, const char *f)		/* its name, one sentence, its parameters' names, types and choices */
{
	static char d[8192], q[2048];
	int n = js_text(js_member(f, "description"), d, sizeof d), first = 1;
	const char *ps = js_member(f, "parameters"), *v = js_member(ps, "properties"), *r = js_member(ps, "required");
	for (int i = 1; i + 1 < n; i++) if (strchr(".!?", d[i - 1]) && d[i] == ' ' && d[i + 1] >= 'A' && d[i + 1] <= 'Z') { n = i; break; }
	if (n > 170) for (n = 170; (d[n] & 0xc0) == 0x80; n--) ;
	js_quoted(d, n, q, sizeof q);
	add(p, "{\"name\": "); add_spaced(p, js_member(f, "name")); add(p, ", \"description\": \"%s\", \"parameters\": {\"properties\": {", q);
	if (v && *v == '{') for (v = js_ws(v + 1); *v == '"'; first = 0) {
		const char *x = js_ws(js_over(v)); if (*x != ':') break;
		x = js_ws(x + 1);
		const char *type = js_member(x, "type"), *few = js_member(x, "enum");
		if (!first) add(p, ", ");
		add_spaced(p, v); add(p, ": {\"type\": ");
		if (type) add_spaced(p, type); else add(p, "\"string\"");
		if (few) add(p, ", \"enum\": "), add_spaced(p, few);
		add(p, "}");
		v = js_ws(js_over(x)); if (*v == ',') v = js_ws(v + 1);
	}
	add(p, "}, \"required\": "); if (r) add_spaced(p, r); else add(p, "[]");
	add(p, "}}\n");
}
static void add_calls(struct prompt *p, const char *calls)	/* what the assistant did before */
{
	static char args[1 << 16], name[200]; int k = 0;
	for (const char *c = js_item(calls); c; c = js_next(c)) {
		const char *f = js_member(c, "function"), *a; if (!f) continue;
		js_text(js_member(f, "name"), name, sizeof name);
		add(p, "%s<tool_call>\n<function=%s>\n", k++ ? "\n\n" : "", name);
		js_text(js_member(f, "arguments"), args, sizeof args);
		if (*(a = js_ws(args)) == '{') for (a = js_ws(a + 1); *a == '"';) {
			js_text(a, name, sizeof name); add(p, "<parameter=%s>\n", name);
			a = js_ws(js_over(a)); if (*a != ':') break;
			a = js_ws(a + 1);
			if (*a == '"') add_text(p, a); else add_spaced(p, a);
			add(p, "\n</parameter>\n");
			a = js_ws(js_over(a)); if (*a == ',') a = js_ws(a + 1);
		}
		add(p, "</function>\n</tool_call>");
	}
}

/* ---- questions about the world */
#define SHOT(q, a) "<|im_start|>user\n" q "<|im_end|>\n<|im_start|>assistant\n<think></think>" a "<|im_end|>\n"
const char prompt_aside[] = "<|startoftext|><|im_start|>system\nWrite every question in English, then its answer in English, in a few words.<|im_end|>\n"
	SHOT("Столица Сирии?", "What is the capital of Syria? Damascus.")
	SHOT("Кто написал «Остров сокровищ»?", "Who wrote \"Treasure Island\"? Robert Louis Stevenson.")
	SHOT("Сколько букв в английском алфавите?", "How many letters are in the English alphabet? 26.")
	SHOT("Почему небо голубое?", "Why is the sky blue? Air scatters blue light more than red light.");
int prompt_aside_ask(const struct prompt *p, char *out, int max) { return snprintf(out, max, "<|im_start|>user\n%s<|im_end|>\n<|im_start|>assistant\n<think></think>", p->question); }

enum { NOTES = 16, DOUBTED = 3 };		/* Vibe does not know the notes: they go back behind their questions in every later request, so that what was read stays read */
static struct note { uint64_t of; int kind; char say[400]; } notes[NOTES]; static unsigned nnotes;
static uint64_t name_of(const char *q, int n) { uint64_t h = 14695981039346656037u; while (n--) h = (h ^ (uint8_t)*q++) * 1099511628211u; return h ? h : 1; }
static const struct note *note_of(const char *q, int n) { const uint64_t h = name_of(q, n); for (int i = 0; i < NOTES; i++) if (notes[i].of == h) return notes + i; return NULL; }
static void put_in(struct prompt *p, int at, const char *t)
{
	const int n = strlen(t);
	if (p->len + n >= P_MAX) return;
	memmove(p->text + at + n, p->text + at, p->len - at + 1); memcpy(p->text + at, t, n); p->len += n;
}
static int behind(const struct prompt *p, int from)	/* a question's last word: Vibe writes "[Answer in Russian.]" behind it */
{
	const char *hint = NULL;
	for (const char *h = p->text + from; (h = strstr(h, "\n\n[Answer in ")); h++) hint = h;
	return hint ? hint - p->text : p->len;
}
/* something one knows or does not know, and that stands for itself: nothing about the user, this phone, today, or what was said before */
static int leaning(void);
static int worldly(const char *q)
{
	static const char ASKS[] = "кто кого кому кем чего чем где когда откуда сколько какой какая какое какие какого каком какую каким каких чей чья чье чьи столица назови",
		OURS[] = "я меня мне мной мой моя мое мои моего моей моему моих моим мою мы нас нам нами наш наша наше наши ты тебя тебе тобой твой твоя твое твои твоего вы вас вам вами ваш ваша "
			"он она оно они его ее их ему ей им ним нем ней них это этот эта эти этого этой этом этих тот та те того той там тогда туда тут здесь сюда "
			"сегодня сейчас завтра вчера теперь телефон телефоне телефона";
	static const char ASKS_EN[] = "who whom whose what which where when",
		OURS_EN[] = "i me my mine we us our you your yours he him his she her it its they them their this that these those here there today tonight tomorrow yesterday now currently latest phone near nearest next last weather time "
			"am did do does think should could would can will";
	int asks = 0, latin = 0;
	for (const unsigned char *c = (const unsigned char *)q; *c; c++) latin |= (*c | 32) >= 'a' && (*c | 32) <= 'z';
	for (const unsigned char *c = (const unsigned char *)q; *c; c++) if (*c == 0xd1 && c[1] >= 0x94 && c[1] <= 0x97) return 0;		/* є і ї: Ukrainian */
	listen_to(q);
	if (nword < 2 || nword > 16) return 0;
	if (latin && !strpbrk(q, "\xd0\xd1")) {		/* "Who did", "what do" ask about people and plans more often than about the world */
		for (int i = 0; i < nword; i++) if (among(W(i), OURS_EN)) return 0;
		for (int i = 0; i < 3; i++) asks |= among(W(i), ASKS_EN) || (!strcmp(W(i), "how") && among(W(i + 1), "many old high long tall far deep"));
		return asks && strchr(q, '?') ? 2 : 0;
	}
	for (int i = 0; i < nword; i++) {
		if (among(W(i), OURS)) return 0;
		asks |= (i < 3 && among(W(i), ASKS)) || (!strcmp(W(i), "что") && !strcmp(W(i + 1), "такое")) || (!i && !strcmp(W(0), "как") && among(W(1), "называется называются звали зовут"));
	}
	return asks;
}
static struct note *new_note(const struct prompt *p)
{
	const uint64_t h = name_of(p->question, strlen(p->question)); struct note *o = NULL;
	for (int i = 0; i < NOTES; i++) if (notes[i].of == h) o = notes + i;
	if (!o) o = notes + nnotes++ % NOTES;
	o->of = h; *o->say = 0;
	return o;
}
int prompt_looks(const struct prompt *p)
{
	for (const char *i = js_item(p->tools); i; i = js_next(i)) if (js_is(js_member(function(i), "name"), "web_search")) return strcmp(p->failed, "web_search") != 0;
	return 0;
}
void prompt_doubt(struct prompt *p, int looked_up)
{
	struct note *o = new_note(p); const int english = !strpbrk(p->question, "\xd0\xd1");
	o->kind = DOUBTED;
	if (looked_up) return;
	snprintf(o->say, sizeof o->say, "\n(You do not know this for certain. Say only that, in one short sentence%s.)", english ? "" : " in Russian");
	put_in(p, p->ask, o->say); p->known = english ? 2 : 1;
}
void prompt_note(struct prompt *p, char *back)
{
	char *e = strchr(back, '\n'), *q; if (e) *e = 0;
	if (!(q = strchr(back, '?')) || strlen(q) < 4 || strlen(back) > 280 || strcasestr(q, "not sure") || strcasestr(q, "unknown") || strcasestr(q, "don't know") || strcasestr(q, "cannot")) return;
	struct note *o = new_note(p); const int english = !strpbrk(p->question, "\xd0\xd1");
	snprintf(o->say, sizeof o->say, english ? "\n(Looked up: %s Now answer in one short sentence.)" : "\n(Looked up: %s Now answer in Russian, in one short sentence, every name in Russian letters.)", back);
	put_in(p, p->ask, o->say);
	for (q++; *q == ' '; q++) ;
	const int n = strcspn(q, ".");
	p->known = o->kind = english ? 2 : n && n < 4 && (n < 3 || !(q[1] >= 'a' && q[2] >= 'a')) ? 2 : 1;
}

void prompt_build(struct prompt *p, const char *body, int sees, int skip)
{
	const char *ms = js_member(body, "messages"), *m = js_item(ms), *said = NULL; static char last[4096]; char called[sizeof p->failed] = ""; int system = 0, doubted = 0;
	p->tools = js_item(js_member(body, "tools")) ? js_member(body, "tools") : NULL;
	p->picture = NULL; p->len = p->tools_end = p->asked = p->ask = p->known = p->turn = 0; *p->failed = 0; p->looked = from_vibe(ms);
	if (sees && p->tools && !p->looked) for (const char *u = m; u; u = js_next(u))		/* a question about a picture is answered, not acted on */
		for (const char *i = js_item(js_member(u, "content")); i; i = js_next(i)) if (js_member(i, "image_url")) p->tools = NULL;
	all_actions = 0;
	if (p->tools) { int k = 0; for (const char *i = js_item(p->tools); i; i = js_next(i)) k += everyday(function(i)); all_actions = !k; }
	add(p, "<|startoftext|><|im_start|>system\n");
	if (p->tools) {		/* the actions come first: they stay the same for weeks, the words behind them hold the date */
		add(p, "<tools>\n");
		for (const char *i = js_item(p->tools); i; i = js_next(i)) if (everyday(function(i))) add_action(p, function(i));
		add(p, "</tools>\n\n");
		p->tools_end = p->len;
	}
	if (m && js_is(js_member(m, "role"), "system")) { system = 1; add_content(p, js_member(m, "content"), 0); m = js_next(m); }
	/* last, or it is forgotten: 12 of 18 plain questions left alone for 4 */
	if (p->tools) add(p, "\n\nThe tools are only for this phone and its data. Answer general knowledge, advice, jokes, translations, sums and small talk yourself, without a tool.");
	if (system || p->tools) add(p, "<|im_end|>\n"); else p->len = 0, add(p, "<|startoftext|>");
	p->fixed = p->len; p->russian = strstr(p->text + p->tools_end, "nswer in Russian") != NULL;
	for (int k = 0; m && skip && (k < skip || !js_is(js_member(m, "role"), "user")); k++) {	/* the oldest go, and what is left begins with a question */
		const char *u = js_next(m);
		if (!u) break;
		m = u;
	}
	for (; m; m = js_next(m)) {
		const char *role = js_member(m, "role"), *c = js_member(m, "content");
		p->asked = js_is(role, "user");
		if (p->asked) *p->failed = *called = 0;
		for (const char *i = js_item(js_member(m, "tool_calls")); i; i = js_next(i)) js_text(js_member(js_member(i, "function"), "name"), called, sizeof called);
		if (js_is(role, "tool")) { char z[16]; js_text(c, z, sizeof z); strcpy(p->failed, strncmp(z, "{\"error\"", 8) ? "" : called); }
		if (js_is(role, "user")) {
			p->turn = p->len; add(p, "<|im_start|>user\n");
			const int from = p->len; add_content(p, c, sees); said = c;
			const int to = behind(p, from), n = to - from; const struct note *note = n > 0 && n < (int)sizeof p->question ? note_of(p->text + from, n) : NULL;
			p->ask = p->known = 0;
			doubted = note && note->kind == DOUBTED;
			if (note && !(doubted && !js_next(m))) { put_in(p, to, note->say); if (!js_next(m)) p->known = note->kind; }		/* what it did not know is tried again when it is asked again */
			else if (n > 0 && n < (int)sizeof p->question && !js_next(m)) { memcpy(p->question, p->text + from, n); p->question[n] = 0; if (worldly(p->question)) p->ask = to; }
		}
		else if (js_is(role, "system")) add(p, "<|im_start|>system\n"), add_content(p, c, sees);
		else if (js_is(role, "tool")) add(p, "<|im_start|>tool\n<tool_response>\n"), add_content(p, c, sees), add(p, "\n</tool_response>");
		else if (js_is(role, "assistant")) add(p, "<|im_start|>assistant\n<think></think>"), add_content(p, c, sees), add_calls(p, js_member(m, "tool_calls"));
		else continue;
		add(p, "<|im_end|>\n");
		if (js_is(role, "tool") && !strcmp(p->failed, "web_search")) {	/* left to itself it thinks aloud about the error, in English, for half a minute */
			const char *l = said ? strstr(said, "[Answer in ") : NULL; int n = l ? strcspn(l += 11, "].,;:\\\"") : 0;
			if (!n || n > 60) l = "its own language", n = strlen(l);
			if (doubted) add(p, "<|im_start|>user\n(The search gave nothing, and you do not know it for certain. Say that in %.*s, in one short sentence.)<|im_end|>\n", n, l);
			else add(p, "<|im_start|>user\n(The search gave nothing. Answer my question in %.*s now, in one or two short sentences: what you know yourself, or that you could not look it up.)<|im_end|>\n", n, l);
		}
	}
	p->thinks = p->picture && p->tools;	/* with actions on offer the model that sees only acts well when it may think first */
	add(p, "<|im_start|>assistant\n%s", p->thinks ? "<think>" : "<think></think>");
	if (js_member(body, "start")) add_text(p, js_member(body, "start"));		/* EXPERIMENT: the answer's first words */
	nword = 0;
	if (said && *said == '"') js_text(said, last, sizeof last), listen_to(last);
	else for (const char *i = js_item(said); i; i = js_next(i)) if (js_text(js_member(i, "text"), last, sizeof last)) listen_to(last);
	p->leans = leaning();
}
static int leaning(void)		/* words that point back, in the languages Vibe's orders were tried in; not those that are articles as well */
{
	static const char BACK[] = "he him his she her hers it its they them their that those these there then again too also same another instead one yes ok okay no "
		"он его ему него нему им ним она ее ей ней нее они их них это этот эту эти этого этому этой то тот ту те того тому там туда тогда еще снова опять тоже также другой другую другое да нет давай лучше "
		"ihn ihm ihnen dort dorthin davon damit dazu nochmal wieder auch stattdessen ja nein lieber eso ese esa esto allí también otra otro sí mejor";
	for (int i = 0; i < nword; i++) if (among(W(i), BACK)) return 1;
	return nword < 2;
}
int prompt_sum(char *out)
{
	for (int i = 0; i + 2 < nword && nword < 24; i++) {
		if (word[i].n < 0) continue;
		int j = i + 1;
		char op = among(W(j), "умножить times multiplied помножить x") ? '*' : among(W(j), "плюс plus прибавить") ? '+' : among(W(j), "минус minus отнять") ? '-' : among(W(j), "разделить divided делить поделить") ? '/' : 0;
		if (!op) continue;
		if (among(W(++j), "на by к")) j++;
		if (j >= nword || word[j].n < 0 || (op == '/' && !word[j].n)) continue;
		long a = word[i].n, c = word[j].n; const char *sign = op == '*' ? "×" : op == '/' ? ":" : op == '-' ? "−" : "+";
		if (op == '/' && a % c) return sprintf(out, "%ld %s %ld = %.2f", a, sign, c, (double)a / c);
		return sprintf(out, "%ld %s %ld = %ld", a, sign, c, op == '*' ? a * c : op == '+' ? a + c : op == '-' ? a - c : a / c);
	}
	return 0;
}

/* ---- texts that are known before the model says them: behind '<tool_call>', behind a name as soon as it is the only one, and behind a value */
struct rules { const void *tok; int32_t *at; int max, n, len; };
static int tokens_of(const struct rules *r, const char *t, int len, int32_t *o, int max) { return tok_encode(r->tok, t, len, 1, o, max); }
static void lay(struct rules *r, const char *known, const char *more, const char *forced, int sign)
{
	enum { M = 600 };
	static char t[4096]; int32_t a[M], b[M], c[M], *z = r->at + r->len; int na, nb, k = 0, f0 = 0, f1 = 0;
	const int l = snprintf(t, sizeof t, "%s%s", known, more), lk = strlen(known);
	if (l >= (int)sizeof t) return;
	na = tokens_of(r, t, l, a, M); nb = tokens_of(r, t, lk, b, M);
	while (k < na && k < nb && a[k] == b[k]) k++;		/* signs end where the tokens of both agree */
	if (!k || k == na) return;
	const char *f = forced ? strstr(t + lk, forced) : NULL;
	if (f) {
		const int before = f - t, n1 = tokens_of(r, t, before + strlen(forced), c, M);
		while (f1 < n1 && f1 < na && a[f1] == c[f1]) f1++;
		f1 -= k; f0 = tokens_of(r, t, before, c, M) - k;
	}
	const int h = k < sign ? k : sign, d = na - k < 15 ? na - k : 15;
	if (r->len + 4 + h + d > r->max) return;
	z[0] = h; z[1] = d; z[2] = f0; z[3] = f1;
	memcpy(z + 4, a + k - h, 4 * h); memcpy(z + 4 + h, a + k, 4 * d);
	r->len += 4 + h + d; r->n++;
}
int prompt_rules(const struct prompt *p, const void *tok, int32_t *at, int max, int *len)
{
	static char name[64][64], need[64][64]; char known[256], more[512], when[8] = ""; int n = 0;
	struct rules r = { tok, at, max, 0, 0 }; static const char end[] = "\n</parameter>\n</function>\n</tool_call><|im_end|>";
	*len = 0;
	if (!p->tools) return 0;
	for (const char *i = js_item(p->tools); i && n < 64; i = js_next(i)) if (everyday(function(i))) {
		js_text(js_member(function(i), "name"), name[n], 64);
		js_text(js_item(js_member(js_member(function(i), "parameters"), "required")), need[n], 64); n++;
	}
	for (int i = 0; i < n; i++) {
		int l = strlen(name[i]), only = 1;		/* so many letters name it and no other */
		for (int j = 0; j < n; j++) if (j != i) { int c = 0; while (c < l && name[i][c] == name[j][c]) c++; if (c + 1 > only) only = c + 1; }
		const int timed = !strcmp(need[i], "time") && spoken_time(when);
		if (*need[i]) snprintf(more, sizeof more, ">\n<parameter=%.63s>\n%s%s", need[i], timed ? when : "", timed ? end : "");
		else snprintf(more, sizeof more, ">\n");
		snprintf(known, sizeof known, "<tool_call>\n<function=%s", name[i]);
		lay(&r, known, more, timed ? when : NULL, 8);
		if (only < l) {
			char rest[600];
			snprintf(known, sizeof known, "<tool_call>\n<function=%.*s", only, name[i]); snprintf(rest, sizeof rest, "%s%s", name[i] + only, more);
			lay(&r, known, rest, timed ? when : NULL, 8);
		}
	}
	lay(&r, "<tool_call>", "\n<function=", NULL, 1);
	lay(&r, "<parameter=x>\n1\n</parameter>", "\n</function>\n</tool_call><|im_end|>", NULL, 2);
	*len = r.len;
	return r.n;
}

/* ---- the model's words as actions */
static const char *parameter(const struct prompt *p, const char *action, const char *name)
{
	for (const char *i = js_item(p->tools); i; i = js_next(i)) if (js_is(js_member(function(i), "name"), action)) return js_member(js_member(js_member(function(i), "parameters"), "properties"), name);
	return NULL;
}
static int nearest(const char *list, const char *v, char *out, int max)	/* "Mon" or "Monday" -> "monday"; 0: none is near */
{
	char e[64]; const int len = strlen(v), n = len < 3 ? len : 3;
	for (int whole = 1; whole >= 0; whole--) for (const char *i = js_item(list); i; i = js_next(i)) {
		const int l = js_text(i, e, sizeof e);
		if (whole ? l == len && !strncasecmp(e, v, l) : n && l >= n && !strncasecmp(e, v, n)) return snprintf(out, max, "%s", e);
	}
	return 0;
}
/* a value as JSON, or 0: left out.  It has to be of the parameter's type and among its choices; a time comes from the user's words; a label has to */
static int value(const char *type, const char *few, const char *key, char *v, char *out, int max)
{
	char when[8], one[64]; int n = 0;
	if (js_is(type, "string")) {
		if (!strcmp(key, "time") && spoken_time(when)) v = when;
		else if (!strcmp(key, "label") && !heard(v)) return 0;
		if (few && !nearest(few, v, one, sizeof one)) return 0;
		if (few) v = one;
		out[n++] = '"'; n += js_quoted(v, strlen(v), out + n, max - n - 2); out[n++] = '"'; out[n] = 0;
		return n;
	}
	if (js_is(type, "array") && few) {
		int k = 0; char want[64];
		for (const char *i = *v == '[' ? js_item(v) : NULL; i && n < max - 80; i = js_next(i)) { js_text(i, want, sizeof want); if (nearest(few, want, one, sizeof one)) n += sprintf(out + n, "%s\"%s\"", k++ ? ", " : "[", one); }
		if (!k) return 0;
		out[n++] = ']'; out[n] = 0;
		return n;
	}
	if (js_is(type, "boolean") ? strcmp(v, "true") && strcmp(v, "false") : js_is(type, "array") || js_is(type, "object") ? *v != (js_is(type, "array") ? '[' : '{') || *js_ws(js_over(v))
	    : !*v || strspn(v, "0123456789.-") != strlen(v)) return 0;
	return snprintf(out, max, "%s", v) < max ? (int)strlen(out) : 0;
}
int prompt_called(const struct prompt *p, char *said, void (*event)(void *, int, const char *, const char *), void *to)
{
	static char args[1 << 16], esc[1 << 17], v1[1 << 15], known[100]; int calls = 0;
	for (char *f, *stop; (f = strstr(said, "<function=")); said = stop) {
		char *name = f + 10, *e = strchr(name, '>'); int n = 0, k = 0;
		if (!e) break;
		*e = 0; f = e + 1;
		if ((stop = strstr(f, "</function>"))) *stop++ = 0; else stop = f + strlen(f);
		args[n++] = '{';
		for (char *q = f; (q = strstr(q, "<parameter="));) {
			char *key = q + 11, *v = strchr(key, '>'), *end;
			if (!v) break;
			*v++ = 0; if (*v == '\n') v++;
			if ((end = strstr(v, "</parameter>"))) *end = 0; else end = v + strlen(v) - 1;
			q = end + 1;
			for (char *t = v + strlen(v); t > v && t[-1] == '\n';) *--t = 0;
			const char *o = parameter(p, name, key), *type = js_member(o, "type"), *few = js_member(o, "enum") ? js_member(o, "enum") : js_member(js_member(o, "items"), "enum");
			if (o && value(type ? type : "\"string\"", few, key, v, v1, sizeof v1) && n + strlen(v1) + strlen(key) + 16 < sizeof args) n += sprintf(args + n, "%s\"%s\": %s", k++ ? ", " : "", key, v1);
		}
		args[n++] = '}'; args[n] = 0;
		js_quoted(args, n, esc, sizeof esc); js_quoted(name, strlen(name), known, sizeof known);
		event(to, calls++, known, esc);
	}
	return calls;
}
/* A look-up nobody asked for ("Thank you!" -> the time) shows in how little the action led before plain words.  Only look-ups: an order is never
 * thrown away */
int prompt_doubtful(const struct prompt *p, const char *said, float lead)
{
	static const char *const N[] = { "get_weather", "get_time", "get_battery", "web_search", "get_messages", "get_events", "get_alarms", "get_storage", "get_recent_calls", "get_mobile_network", "get_wifi_bluetooth", "what_did_i_miss", "get_place_hours", "find_contacts" };
	const char *f = strstr(said, "<function=");
	for (size_t i = 0, n; f && i < sizeof N / sizeof *N; i++) if (n = strlen(N[i]), !strncmp(f + 10, N[i], n) && f[10 + n] == '>') return lead < (i < 3 ? 4 : 2) || !strcmp(N[i], p->failed);
	return 0;
}
