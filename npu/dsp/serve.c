/* SPDX-License-Identifier: GPL-3.0-or-later */
#define _GNU_SOURCE
// serve.c: LFM3 on the DSP behind the usual chat protocol (POST /v1/chat/completions, streamed), on 127.0.0.1:8000.
// One process waits in epoll: connections, the end of a DSP call (pidfd), and while words come a 20 ms timer. The DSP
// calls block, so two helpers, one for each vector unit, make them: started once, since the DSP keeps a thread for every
// process that ever called it. All buffers are fixed.
#include "fr.h"
#include "../engine/llm.h"
#include "../engine/tok.h"
#include <arpa/inet.h>
#include <stdarg.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <math.h>
#include "ring.h"
#include "../engine/eye.h"
enum { CTX = 8192, KEEP = 64 << 20, WORK = (128 << 20) - 4096, IN = 3 << 20, OUT = 1 << 18, CONNS = 8, STOP = 16000 };
int llm_cut(const struct file_head *h, uint32_t from[PIECES + 1])
{
	int n = 0;
	for (int l = 0; l < L; l += 4) from[n++] = l ? h->layer[l].norm1 : 0;
	from[n++] = h->fnorm; from[n++] = h->head + (uint64_t)(h->panels / 2 & ~7u) * (128 * (1 + 2048 / 128 + 2048 / 8)); from[n++] = h->lo; from[n] = h->tok; return n;
}
static struct conn { int fd, len, sent, end, want; char in[IN], out[OUT]; int outlen; } conns[CONNS];
static uint32_t mod; static struct dma piece[PIECES], work, answer, signs, draft, draft2, room, seen; static int np, pieces_end, ep, timer; static const void *tk; static const int32_t *order;
static char prompt[IN * 2], tools[IN], said[OUT]; static int32_t *toks; static uint32_t fixed_hash; static int fixed_n, tools_end, stage;
static struct conn *busy; static int job[2], finished[2], left, reading, ntoks, shown, saidlen, sentlen, calls, stream, maxout; static double began, first; static const char *tooldefs; static char lastcall[64];
static int units = 2, act, broken, again; static float strict = 4; static float bar = 1;
static struct shared { uint64_t q[20]; uint32_t par[2][16]; int result[2]; int32_t tok[CTX + 8192]; } *sh;

/* ---- JSON as it lies in the request: values are found by walking, strings are copied out where they are needed */
static const char *ws(const char *p) { while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') p++; return p; }
static const char *over(const char *p)		/* behind the value at p */
{
	int deep = 0; p = ws(p);
	do {
		if (*p == '"') { for (p++; *p && *p != '"'; p++) if (*p == '\\' && p[1]) p++; if (*p) p++; }
		else if (*p == '{' || *p == '[') deep++, p++;
		else if (*p == '}' || *p == ']') deep--, p++;
		else if (!*p) return p;
		else if (*p == ',' || *p == ':' || *p == ' ' || *p == '\n' || *p == '\t' || *p == '\r') p++;
		else while (*p && !strchr(",:]} \n\t\r", *p)) p++;
	} while (deep > 0);
	return p;
}
static const char *member(const char *o, const char *key)	/* the value of a member, NULL: none */
{
	size_t n = strlen(key);
	if (!o || *(o = ws(o)) != '{') return NULL;
	for (o = ws(o + 1); *o == '"'; o = ws(*o == ',' ? o + 1 : o)) {
		const char *k = o + 1; int hit = !strncmp(k, key, n) && k[n] == '"';
		o = ws(over(o)); if (*o != ':') return NULL;
		o = ws(o + 1); if (hit) return !strncmp(o, "null", 4) ? NULL : o;
		o = ws(over(o));
	}
	return NULL;
}
static const char *item(const char *a) { return a && *(a = ws(a)) == '[' && *(a = ws(a + 1)) != ']' ? a : NULL; }
static const char *next(const char *v) { v = ws(over(v)); return *v == ',' ? ws(v + 1) : NULL; }
static int utf8(char *o, unsigned c) { if (c < 128) { *o = c; return 1; } if (c < 2048) { o[0] = 192 | c >> 6; o[1] = 128 | (c & 63); return 2; } if (c < 65536) { o[0] = 224 | c >> 12; o[1] = 128 | (c >> 6 & 63); o[2] = 128 | (c & 63); return 3; } o[0] = 240 | c >> 18; o[1] = 128 | (c >> 12 & 63); o[2] = 128 | (c >> 6 & 63); o[3] = 128 | (c & 63); return 4; }
static int text(const char *v, char *o, int max)	/* a string without its quotes and escapes */
{
	int n = 0; if (!v || *v != '"') { *o = 0; return 0; }
	for (v++; *v && *v != '"' && n < max - 5; v++) {
		if (*v != '\\') { o[n++] = *v; continue; }
		switch (*++v) {
		case 'n': o[n++] = '\n'; break; case 't': o[n++] = '\t'; break; case 'r': case 'b': case 'f': break;
		case 'u': { unsigned c = 0, d = 0; sscanf(v + 1, "%4x", &c); v += 4; if (c >> 10 == 54 && v[1] == '\\' && v[2] == 'u') { sscanf(v + 3, "%4x", &d); v += 6; c = 65536 + ((c & 1023) << 10 | (d & 1023)); } n += utf8(o + n, c); break; }
		default: o[n++] = *v;
		}
	}
	o[n] = 0; return n;
}
static int spaced(const char *v, char *o)	/* a value with ", " and ": ", as the model was taught */
{
	const char *e = over(v); int n = 0;
	for (v = ws(v); v < e; v++) {
		if (*v == '"') { do { if (*v == '\\') o[n++] = *v++; o[n++] = *v++; } while (*v != '"'); o[n++] = '"'; continue; }
		if (strchr(" \n\t\r", *v)) continue;
		o[n++] = *v; if (*v == ',' || *v == ':') o[n++] = ' ';
	}
	o[n] = 0; return n;
}
static int quoted(const char *s, int len, char *o)
{
	int n = 0;
	for (int i = 0; i < len; i++) { unsigned char c = s[i]; if (c == '"' || c == '\\') o[n++] = '\\', o[n++] = c; else if (c == '\n') o[n++] = '\\', o[n++] = 'n'; else if (c < 32) n += sprintf(o + n, "\\u%04x", c); else o[n++] = c; }
	o[n] = 0; return n;
}

/* ---- what the user said, for the values the model is bad at.  LFM3 chooses the action well and reads times and numbers badly */
static char asked[4096]; static struct { char w[48]; int n; } word[256]; static int nword;
static int number_word(const char *w)
{
	static const struct { const char *w; int n; } N[] = { {"one",1},{"two",2},{"three",3},{"four",4},{"five",5},{"six",6},{"seven",7},{"eight",8},{"nine",9},{"ten",10},{"eleven",11},{"twelve",12},{"thirteen",13},{"fourteen",14},{"fifteen",15},{"sixteen",16},{"seventeen",17},{"eighteen",18},{"nineteen",19},{"twenty",20},{"thirty",30},{"forty",40},{"fifty",50},
		{"один",1},{"одну",1},{"одна",1},{"два",2},{"две",2},{"три",3},{"четыре",4},{"пять",5},{"шесть",6},{"семь",7},{"восемь",8},{"девять",9},{"десять",10},{"одиннадцать",11},{"двенадцать",12},{"тринадцать",13},{"четырнадцать",14},{"пятнадцать",15},{"шестнадцать",16},{"семнадцать",17},{"восемнадцать",18},{"девятнадцать",19},{"двадцать",20},{"тридцать",30},{"сорок",40},{"пятьдесят",50},
		{"пяти",5},{"десяти",10},{"пятнадцати",15},{"четверти",15},{"двадцати",20} };
	if (*w && strspn(w, "0123456789") == strlen(w) && strlen(w) < 5) return atoi(w);
	for (size_t i = 0; i < sizeof N / sizeof *N; i++) if (!strcmp(N[i].w, w)) return N[i].n;
	return -1;
}
static void listen_to(const char *s)	/* lower case words, "7:30" as 7 and 30, "twenty five" as 25 */
{
	int n = 0; nword = 0; snprintf(asked, sizeof asked, "%s", s);
	for (unsigned char *p = (unsigned char *)asked;; p++) {
		int c = *p, d = p[1], letter = c >= '0' && c <= '9' ? 1 : (c | 32) >= 'a' && (c | 32) <= 'z' ? 1 : c >= 0xc3 ? 2 : 0;
		if (letter && n < 44 && nword < 255) {
			char *w = word[nword].w;
			if (letter == 1) w[n++] = c >= 'A' && c <= 'Z' ? c | 32 : c;
			else { p++; if (c == 0xd0 && d >= 0x90 && d <= 0x9f) d += 0x20; else if (c == 0xd0 && d >= 0xa0 && d <= 0xaf) c = 0xd1, d -= 0x20; else if ((c == 0xd1 && d == 0x91) || (c == 0xd0 && d == 0x81)) c = 0xd0, d = 0xb5; w[n++] = c; w[n++] = d; }
			continue;
		}
		if (n) { word[nword].w[n] = 0; word[nword].n = number_word(word[nword].w); n = 0; if (nword && word[nword].n > 0 && word[nword].n < 10 && word[nword - 1].n >= 20 && word[nword - 1].n % 10 == 0 && strspn(word[nword].w, "0123456789") == 0) word[nword - 1].n += word[nword].n; else nword++; }
		if (!c) break;
	}
}
static int among(const char *w, const char *list) { size_t n = strlen(w); for (const char *p = list; n && (p = strstr(p, w)); p += n) if ((p == list || p[-1] == ' ') && (p[n] == ' ' || !p[n])) return 1; return 0; }
static const char *W(int i) { return i >= 0 && i < nword ? word[i].w : ""; }
static int spoken_time(char *out)
{
	static const char *const ORD[] = { "первого", "второго", "третьего", "четвертого", "пятого", "шестого", "седьмого", "восьмого", "девятого", "десятого", "одиннадцатого", "двенадцатого" };
	int h = -1, m = 0;
	for (int i = 0; i < nword && h < 0; i++) {
		int j = i + 1;
		if (!strcmp(W(i), "без") && word[j].n > 0 && j < nword) { m = word[j].n; j++; if (!strncmp(W(j), "минут", 10)) j++; h = !strcmp(W(j), "час") ? 1 : j < nword ? word[j].n : -1; if (h > 0) h = (h + 23) % 24, m = 60 - m; continue; }
		for (int k = 0; k < 12; k++) if (!strcmp(W(i), ORD[k]) || (!strncmp(W(i), "пол", 6) && !strcmp(W(i) + 6, ORD[k]))) { int v = strcmp(W(i), ORD[k]) || !strncmp(W(i - 1), "половин", 14) ? 30 : !strcmp(W(i - 1), "четверть") ? 15 : !strncmp(W(i - 1), "минут", 10) && i > 1 ? word[i - 2].n : -1; if (v > 0) h = k ? k : 12, m = v; }
		if (h >= 0) break;
		if (among(W(i), "past after to before") && i && i + 1 < nword) { int q = !strcmp(W(i - 1), "half") ? 30 : !strcmp(W(i - 1), "quarter") ? 15 : !strncmp(W(i - 1), "minute", 6) && i > 1 ? word[i - 2].n : word[i - 1].n; int to = among(W(i), "to before"); if (q > 0 && q < 60 && word[i + 1].n > 0 && word[i + 1].n < 13) h = to ? (word[i + 1].n + 23) % 24 : word[i + 1].n, m = to ? 60 - q : q; }
	}
	for (int i = 0; i < nword && h < 0; i++) {
		if (word[i].n < 0 || word[i].n > 23 || !strncmp(W(i + 1), "минут", 10) || !strncmp(W(i + 1), "minute", 6) || !strncmp(W(i + 1), "second", 6) || !strncmp(W(i + 1), "секунд", 12)) continue;
		int j = i + 1; h = word[i].n; if (!strncmp(W(j), "час", 6) || among(W(j), "o clock")) j++; if (j < nword && word[j].n >= 0 && word[j].n < 60) m = word[j].n;
	}
	if (h < 0) return 0;
	for (int i = 0; i < nword; i++) { if (h < 12 && among(W(i), "pm evening afternoon tonight вечера вечером дня")) h += 12; if (h == 12 && among(W(i), "am ночи")) h = 0; }
	return sprintf(out, "%02d:%02d", h, m);
}
static int sum(char *out)	/* two numbers and a sign between them: worked out here, the model cannot */
{
	for (int i = 0; i + 2 < nword; i++) {
		if (word[i].n < 0) continue;
		int j = i + 1; char op = among(W(j), "умножить times multiplied помножить x") ? '*' : among(W(j), "плюс plus прибавить") ? '+' : among(W(j), "минус minus отнять") ? '-' : among(W(j), "разделить divided делить поделить") ? '/' : 0;
		if (!op) continue;
		j++; if (among(W(j), "на by к")) j++;
		if (j >= nword || word[j].n < 0) continue;
		long a = word[i].n, c = word[j].n; const char *sign = op == '*' ? "×" : op == '/' ? ":" : op == '-' ? "−" : "+";
		if (op == '/' && (!c || a % c)) return c ? sprintf(out, "%ld %s %ld = %.2f", a, sign, c, (double)a / c) : 0;
		return sprintf(out, "%ld %s %ld = %ld", a, sign, c, op == '*' ? a * c : op == '+' ? a + c : op == '-' ? a - c : a / c);
	}
	return 0;
}
static int heard(const char *v)	/* is every word of this value among the user's, endings aside? */
{
	char keep[4096]; int n = nword, all = 1; static struct { char w[48]; int n; } save[256]; memcpy(save, word, sizeof save); snprintf(keep, sizeof keep, "%s", asked);
	listen_to(v); static char mine[256][48]; int k = nword; for (int i = 0; i < k; i++) strcpy(mine[i], word[i].w);
	memcpy(word, save, sizeof save); nword = n; strcpy(asked, keep);
	for (int i = 0; i < k && all; i++) { size_t l = strlen(mine[i]), c = l > 8 ? l - 4 : l > 4 ? l - 2 : l; all = 0; for (int j = 0; j < n; j++) if (!strncmp(word[j].w, mine[i], c)) { all = 1; break; } }
	return all && k;
}

/* ---- the request as LFM3's own chat text; returns where the fixed beginning ends */
static const char *picture;
/* With actions on offer the model that sees only acts well when it may think first; its thought is not passed on */
enum { THOUGHT = 300 };
static int brooding, thought, sees, from_vibe;	/* from_vibe: the picture shows an app's screen, the next step is wanted; else the user asks about it and gets an answer, no action */
static int content(const char *v, char *o, int max)
{
	int n = 0; if (!v) return 0;
	if (*v == '"') return text(v, o, max);
	for (const char *i = item(v); i; i = next(i)) {
		const char *u = member(i, "image_url"); if (u && *u == '{') u = member(u, "url");
		if (u && !strncmp(u, "\"data:image/", 12) && max - n > 64) { picture = u; n += sprintf(o + n, "<|vision_start|><|image|><|vision_end|>"); }	/* the newest one counts */
		else { const char *t = member(i, "text"); from_vibe |= t && !strncmp(t, "\"(Not from the user", 19); n += text(t, o + n, max - n); }
	}
	return n;
}
static int quoted(const char *s, int len, char *o);
static int brief(const char *f, char *o)
{
	static char d[8192]; int n = text(member(f, "description"), d, sizeof d), k = 0; const char *ps = member(f, "parameters"), *p = member(ps, "properties"), *r = member(ps, "required");
	for (int i = 1; i < n; i++) if (strchr(".!?", d[i - 1]) && d[i] == ' ' && d[i + 1] >= 'A' && d[i + 1] <= 'Z') { n = i; break; }
	if (n > 170) for (n = 170; (d[n] & 0xc0) == 0x80; n--) ;
	k += sprintf(o + k, "{\"name\": "); k += spaced(member(f, "name"), o + k); k += sprintf(o + k, ", \"description\": \""); k += quoted(d, n, o + k); k += sprintf(o + k, "\", \"parameters\": {\"properties\": {");
	if (p && *p == '{') for (int first_ = 1; *(p = ws(p + 1)) == '"'; first_ = 0) { const char *v = ws(ws(over(p)) + 1), *ty = member(v, "type"), *en = member(v, "enum"); if (!first_) k += sprintf(o + k, ", "); k += spaced(p, o + k); k += sprintf(o + k, ": {\"type\": "); k += ty ? spaced(ty, o + k) : sprintf(o + k, "\"string\""); if (en) { k += sprintf(o + k, ", \"enum\": "); k += spaced(en, o + k); } o[k++] = '}'; p = ws(over(v)); if (*p != ',') break; }
	k += sprintf(o + k, "}, \"required\": "); k += r ? spaced(r, o + k) : sprintf(o + k, "[]"); k += sprintf(o + k, "}}"); return k;
}
static int is(const char *v, const char *s) { size_t n = strlen(s); return v && *v == '"' && !strncmp(v + 1, s, n) && v[n + 1] == '"'; }
/* the everyday actions: of all 56 this small model picks well among some twenty (Vibe's own test set) */
static int everyday(const char *f)
{
	static const char *const N[] = { "get_battery", "get_time", "get_alarms", "set_alarm", "cancel_alarm", "set_timer", "cancel_timer", "set_flashlight", "set_wifi_bluetooth", "set_volume", "set_brightness", "media_control", "open_app", "propose_call", "propose_message", "get_messages", "get_recent_calls", "get_weather", "get_events", "navigate_to", "web_search", "answer_call", "decline_call", "find_contacts", "get_storage", "get_wifi_bluetooth", "get_mobile_network", "what_did_i_miss", "get_place_hours", "propose_contact", "propose_event", "open_settings_page" };
	if (getenv("ALL")) return 1;
	for (size_t i = 0; i < sizeof N / sizeof *N; i++) if (is(member(f, "name"), N[i])) return 1;
	return 0;
}
static int build(const char *r)
{
	const char *ms = member(r, "messages"), *t = member(r, "tools"), *m = item(ms); int n = 0, fixed, sys = 0; const int max = sizeof prompt; static char args[1 << 16];
	n = sprintf(prompt, "<|startoftext|><|im_start|>system\n"); tools_end = 0;
	const int before = getenv("BEFORE") != NULL; if (before && m && is(member(m, "role"), "system")) { sys = 1; n += content(member(m, "content"), prompt + n, max - n); n += sprintf(prompt + n, "\n\n"); m = next(m); }
	if (item(t)) {		/* the actions come first: they stay the same for weeks, the words behind them hold the date */
		n += sprintf(prompt + n, "<tools>\n");
		for (const char *i = item(t); i; i = next(i)) {		/* {"name": ..., "description": ..., "parameters": ...} */
			const char *f = member(i, "function"); if (!f) f = i;
			if (!everyday(f)) continue;
			n += brief(f, prompt + n); prompt[n++] = '\n';
		}
		n += sprintf(prompt + n, "</tools>\n\n"); tools_end = n;
	}
	if (m && is(member(m, "role"), "system")) { sys = 1; n += content(member(m, "content"), prompt + n, max - n); m = next(m); }
	if (tools_end) n += sprintf(prompt + n, "\n\nThe tools are only for this phone and its data. Answer general knowledge, advice, jokes, translations, sums and small talk yourself, without a tool.");	/* last, or it is forgotten: 12 of 18 plain questions left alone for 4 */
	if (!sys && !tools_end) n = sprintf(prompt, "<|startoftext|>"); else n += sprintf(prompt + n, "<|im_end|>\n");
	fixed = n; nword = 0;
	for (; m; m = next(m)) {
		const char *role = member(m, "role");
		if (is(role, "user") || is(role, "system")) { n += sprintf(prompt + n, "<|im_start|>%s\n", is(role, "user") ? "user" : "system"); n += content(member(m, "content"), prompt + n, max - n); }
		else if (is(role, "tool")) { n += sprintf(prompt + n, "<|im_start|>tool\n<tool_response>\n"); n += content(member(m, "content"), prompt + n, max - n); n += sprintf(prompt + n, "\n</tool_response>"); }
		else if (is(role, "assistant")) {
			n += sprintf(prompt + n, "<|im_start|>assistant\n<think></think>"); n += content(member(m, "content"), prompt + n, max - n); int k = 0;
			for (const char *c = item(member(m, "tool_calls")); c; c = next(c), k++) {
				const char *f = member(c, "function"); if (!f) continue;
				n += sprintf(prompt + n, "%s<tool_call>\n<function=", k ? "\n\n" : ""); n += text(member(f, "name"), prompt + n, 200); n += sprintf(prompt + n, ">\n");
				text(member(f, "arguments"), args, sizeof args);
				const char *a = ws(args); if (*a == '{') for (a = ws(a + 1); *a == '"';) {
					n += sprintf(prompt + n, "<parameter="); n += text(a, prompt + n, 200); n += sprintf(prompt + n, ">\n"); a = ws(ws(over(a)) + 1);
					n += *a == '"' ? text(a, prompt + n, max - n) : spaced(a, prompt + n); n += sprintf(prompt + n, "\n</parameter>\n"); a = ws(over(a)); if (*a == ',') a = ws(a + 1);
				}
				n += sprintf(prompt + n, "</function>\n</tool_call>");
			}
		} else continue;
		n += sprintf(prompt + n, "<|im_end|>\n");
	}
	brooding = picture && sees && tooldefs; sprintf(prompt + n, "<|im_start|>assistant\n%s", brooding ? "<think>" : "<think></think>");
	for (const char *u = item(ms); u; u = next(u)) if (is(member(u, "role"), "user")) { static char t2[4096]; content(member(u, "content"), t2, sizeof t2); listen_to(t2); }
	return fixed;
}

/* ---- the DSP */
static void helper(int u)
{
	prctl(PR_SET_PDEATHSIG, SIGKILL); signal(SIGTERM, SIG_IGN);
	for (uint64_t x;;) {
		if (read(job[u], &x, 8) != 8) _exit(0);
		uint32_t *p = sh->par[u]; struct fastrpc_invoke_args a[10 + PIECES] = { ARG(p, 64), ARG(sh->tok, 4 * (p[0] + p[11])), DMA(work, work.n) };
		for (int i = 0; i < np; i++) a[3 + i] = (struct fastrpc_invoke_args)DMA(piece[i], piece[i].n);
		int e = 3 + np; if (signs.p) a[e++] = (struct fastrpc_invoke_args)DMA(signs, signs.n); if (draft.p) { a[e++] = (struct fastrpc_invoke_args)DMA(draft, draft.n); a[e++] = (struct fastrpc_invoke_args)DMA(draft2, draft2.n); a[e++] = (struct fastrpc_invoke_args)DMA(room, room.n); }
		if (p[12] >> 4) a[e++] = (struct fastrpc_invoke_args)DMA(seen, seen.n);
		a[e] = (struct fastrpc_invoke_args)DMA(answer, answer.n); a[e + 1] = (struct fastrpc_invoke_args)ARG(sh->q, 160);
		sh->result[u] = u ? call(mod, SC(5, 2, 0), a) : call(mod, SC(3, e, 2), a);
		x = 1; if (write(finished[u], &x, 8) != 8) _exit(1);
	}
}
/* ---- pictures: decoded and made smaller here, looked at by the DSP; its weights are read when the first one comes */
static struct dma eyes[2], eyeroom, patches; static int look[2], seeing, rows_seen, budget = 192; static uint32_t (*eyepar)[14];
static void eye_helper(int u)
{
	prctl(PR_SET_PDEATHSIG, SIGKILL); signal(SIGTERM, SIG_IGN); static uint64_t q[6];
	for (int i = 0; i < CONNS; i++) if (conns[i].fd >= 0) close(conns[i].fd);	/* born in the middle of a request: its connection must end with the server's copy */
	for (uint64_t x;;) {
		if (read(look[u], &x, 8) != 8) _exit(0);
		uint32_t *p = eyepar[u]; struct fastrpc_invoke_args a[] = { ARG(p, 56), DMA(patches, patches.n), DMA(eyes[0], eyes[0].n), DMA(eyes[1], eyes[1].n), DMA(eyeroom, eyeroom.n), DMA(seen, seen.n), ARG(q, 48) };
		sh->result[u] = u ? call(mod, SC(9, 1, 0), a) : call(mod, SC(6, 5, 2), a);
		x = 1; if (write(finished[u], &x, 8) != 8) _exit(1);
	}
}
static int eye_load(void)
{
	if (eyeroom.p) return 1;
	int f = open("llm/eye.bin", O_RDONLY); struct eye_head h; struct stat st; if (f < 0 || fstat(f, &st) || pread(f, &h, sizeof h, 0) != sizeof h) return 0;
	const size_t cut = h.at[EYE_CUT], n[2] = { cut, st.st_size - cut };
	for (int i = 0; i < 2; i++) { eyes[i] = take_apart(n[i] + 4096); for (size_t g = 0; g < n[i];) { ssize_t r = pread(f, (char *)eyes[i].p + g, n[i] - g, (i ? cut : 0) + g); if (r <= 0) return 0; g += r; } }
	close(f); patches = take_apart(EYE_MAX * 768); eyeroom = take_apart(32 << 20); eyepar = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	for (int u = 0; u < units; u++) { look[u] = eventfd(0, 0); if (!fork()) eye_helper(u); }
	return 1;
}
static void fit(GdkPixbufLoader *l, int w, int h, gpointer to)	/* the size it is decoded in: sides of whole 32 pixels, at most `budget` such squares */
{
	int *s = to; double f = sqrt(budget * 1024.0 / ((double)w * h)); if (f > 2) f = 2;
	int W = w * f / 32 + 0.5, H = h * f / 32 + 0.5; if (W < 1) W = 1; if (H < 1) H = 1; while (W * H > EYE_MAX / 4 || W * H > budget * 1.1) { if (W > H) W--; else H--; }
	s[0] = W * 32; s[1] = H * 32; gdk_pixbuf_loader_set_size(l, s[0], s[1]);
}
static int show(const char *u)		/* starts the look at a picture given as "data:image/...;base64,..." */
{
	const char *b = strstr(u, ";base64,"), *e = b ? strchr(b, '"') : NULL; int size[2] = { 0 }, ok = 0; if (!e || !eye_load()) return 0;
	b += 8; gsize n; char *t = strndup(b, e - b); for (char *r = t, *w = t; ; r++) { if (*r == '\\') continue; if (!(*w++ = *r)) break; }	/* "\/" in JSON */
	guchar *raw = g_base64_decode_inplace(t, &n); GdkPixbufLoader *l = gdk_pixbuf_loader_new(); g_signal_connect(l, "size-prepared", G_CALLBACK(fit), size);
	if (gdk_pixbuf_loader_write(l, raw, n, NULL) & gdk_pixbuf_loader_close(l, NULL)) {
		GdkPixbuf *p = gdk_pixbuf_loader_get_pixbuf(l); int W = p ? gdk_pixbuf_get_width(p) : 0, H = p ? gdk_pixbuf_get_height(p) : 0;
		if (p && W == size[0] && H == size[1]) {
			const guchar *d = gdk_pixbuf_read_pixels(p); const int c = gdk_pixbuf_get_n_channels(p), line = gdk_pixbuf_get_rowstride(p); int8_t *o = patches.p;
			for (int by = 0; by < H; by += 32) for (int bx = 0; bx < W; bx += 32) for (int q = 0; q < 4; q++) for (int k = 0; k < 3; k++) for (int y = 0; y < 16; y++) for (int x = 0; x < 16; x++) {
				const guchar *a = d + (size_t)(by + q / 2 * 16 + y) * line + (bx + q % 2 * 16 + x) * c; int v = c == 4 ? (a[k] * a[3] + 255 * (255 - a[3])) / 255 : a[k]; *o++ = (int8_t)(v - 128); }
			rows_seen = W * H / 1024; ok = 1;
			for (int u_ = 0; u_ < units; u_++) { uint64_t x = 1; eyepar[u_][0] = H / 16; eyepar[u_][1] = W / 16; eyepar[u_][2] = u_; eyepar[u_][3] = units; if (write(look[u_], &x, 8) != 8) perror("eye"); }
			left = units; seeing = 1; fprintf(stderr, "a picture of %d x %d, ready after %.0f ms\n", W, H, 1e3 * (now() - began));
		}
	}
	g_object_unref(l); free(t); return ok;
}
static int put_picture(int n, int max)	/* its mark among the tokens becomes a row for each square; older ones stay empty */
{
	const int mark = tok_special(tk, "<|image|>"); int k = n - 1; if (!rows_seen) return n;
	while (k >= 0 && toks[k] != mark) k--;
	if (k < 0 || n + rows_seen > max) return n;
	memmove(toks + k + rows_seen, toks + k + 1, 4 * (n - k - 1)); for (int i = 0; i < rows_seen; i++) toks[k + i] = -1 - i;
	return n + rows_seen - 1;
}
/* the texts the program can lay down for the model to check, made for each request: behind '<tool_call>', behind a name as soon as it is
 * the only one, and behind a value */
static int nrules, lrules;
static void lay(const char *known, const char *more, const char *forced, int at, int sign)
{
	static char t[4096]; int32_t a[600], b[600], c[600]; int na, nb, k = 0, f0 = 0, f1 = 0, *z = toks + at + lrules;
	snprintf(t, sizeof t, "%s%s", known, more); na = tok_encode(tk, t, strlen(t), 1, a, 600); nb = tok_encode(tk, known, strlen(known), 1, b, 600);
	while (k < na && k < nb && a[k] == b[k]) k++;		/* signs end where the tokens of both agree */
	if (!k || k == na || lrules > 7000) return;
	if (forced) { char *p = strstr(t + strlen(known), forced); int d = p - t, e; if (p) { char x = *p; *p = 0; int n0 = tok_encode(tk, t, strlen(t), 1, c, 600); *p = x; char y = p[strlen(forced)]; p[strlen(forced)] = 0; int n1 = tok_encode(tk, t, strlen(t), 1, c, 600); p[strlen(forced)] = y; for (e = 0; e < n1 && e < na && a[e] == c[e]; e++) ; f0 = n0 - k; f1 = e - k; (void)d; } }
	int h = k < sign ? k : sign, d = na - k < 15 ? na - k : 15; z[0] = h; z[1] = d; z[2] = f0; z[3] = f1; memcpy(z + 4, a + k - h, 4 * h); memcpy(z + 4 + h, a + k, 4 * d); lrules += 4 + h + d; nrules++;
}
static void rules(int at)
{
	static char name[64][64], req[64][64]; char k[256], m[512], at_[8]; int n = 0; nrules = lrules = 0; if (!tooldefs) return;
	const char *end = "\n</parameter>\n</function>\n</tool_call><|im_end|>";
	for (const char *i = item(tooldefs); i && n < 64; i = next(i)) { const char *f = member(i, "function"), *r; if (!f) f = i; if (!everyday(f)) continue; text(member(f, "name"), name[n], 64); r = item(member(member(f, "parameters"), "required")); req[n][0] = 0; if (r) text(r, req[n], 64); n++; }
	for (int i = 0; i < n; i++) {
		int u = 1, l = strlen(name[i]); for (int j = 0; j < n; j++) if (j != i) { int c = 0; while (c < l && name[i][c] == name[j][c]) c++; if (c + 1 > u) u = c + 1; } if (u > l) u = l;
		int time_ = !strcmp(req[i], "time") && spoken_time(at_);
		if (*req[i]) snprintf(m, sizeof m, ">\n<parameter=%s>\n%s%s", req[i], time_ ? at_ : "", time_ ? end : ""); else snprintf(m, sizeof m, ">\n");
		snprintf(k, sizeof k, "<tool_call>\n<function=%s", name[i]); lay(k, m, time_ ? at_ : NULL, at, 8);
		if (u < l) { char m2[600]; snprintf(k, sizeof k, "<tool_call>\n<function=%.*s", u, name[i]); snprintf(m2, sizeof m2, "%s%s", name[i] + u, m); lay(k, m2, time_ ? at_ : NULL, at, 8); }
	}
	lay("<tool_call>", "\n<function=", NULL, at, 1);
	lay("<parameter=x>\n1\n</parameter>", "\n</function>\n</tool_call><|im_end|>", NULL, at, 2);
}
static void run(int from_state, int save, int n, int max)
{
	int32_t *o = answer.p; uint64_t x = 1; memset(o, 0xff, 4 * (max + 4 < STOP ? max + 4 : STOP)); o[STOP] = 0;
	for (int u = 0; u < units; u++) {
		uint32_t *p = sh->par[u]; p[0] = n; p[1] = max; p[2] = tok_special(tk, "<|im_end|>"); p[3] = CTX; p[4] = (save ? 2 : 0) | (from_state ? 1 : 0); p[5] = KEEP; p[6] = u; p[7] = units; p[8] = again ? 9900 : 100 * bar; p[9] = save || !tooldefs ? 0 : act; p[10] = save ? 0 : nrules; p[11] = save ? 0 : lrules; p[12] = (signs.p != NULL) + 3 * (draft.p != NULL) + (!save && rows_seen ? 17 : 0); p[13] = tok_special(tk, "<|pad|>") | (uint32_t)(getenv("NODES") ? atoi(getenv("NODES")) : 7) << 24;
		if (write(job[u], &x, 8) != 8) perror("helper");
	}
	left = units; reading = save; timerfd_settime(timer, 0, &(struct itimerspec){ { 0, save ? 0 : 20000000 }, { 0, save ? 0 : 20000000 } }, NULL);
}
static void put(struct conn *c, const char *f, ...) __attribute__((format(printf, 2, 3)));
static void put(struct conn *c, const char *f, ...) { va_list v; va_start(v, f); c->outlen += vsnprintf(c->out + c->outlen, OUT - c->outlen, f, v); va_end(v); if (c->outlen > OUT - 1) c->outlen = OUT - 1; }
static void drop(struct conn *c) { if (c == busy) { ((volatile int32_t *)answer.p)[STOP] = 1; busy = NULL; } close(c->fd); c->fd = -1; }
static void flush(struct conn *c)
{
	while (c->sent < c->outlen) { ssize_t r = send(c->fd, c->out + c->sent, c->outlen - c->sent, MSG_NOSIGNAL); if (r <= 0) { if (r < 0 && errno == EAGAIN) return; drop(c); return; } c->sent += r; }
	c->sent = c->outlen = 0; if (c->end) drop(c);
}
static void event(struct conn *c, const char *delta, const char *finish)	/* one piece of the answer */
{
	static char b[OUT]; int n = snprintf(b, sizeof b, "data: {\"id\":\"lfm\",\"object\":\"chat.completion.chunk\",\"created\":%ld,\"model\":\"lfm3-1.7b\",\"choices\":[{\"index\":0,\"delta\":{%s},\"finish_reason\":%s}]}\n\n", (long)time(NULL), delta, finish);
	put(c, "%s", b); (void)n;
}
static const char *kind(const char *tool, const char *par)	/* "type" of a tool's parameter, NULL: it has none of that name */
{
	for (const char *i = item(tooldefs); i; i = next(i)) { const char *f = member(i, "function"); if (!f) f = i; if (is(member(f, "name"), tool)) { const char *p = member(member(member(f, "parameters"), "properties"), par); return p ? member(p, "type") ?: "\"string\"" : NULL; } }
	return NULL;
}
static const char *allowed(const char *tool, const char *par)	/* the list of a parameter's values, its own or its items'; NULL: free */
{
	for (const char *i = item(tooldefs); i; i = next(i)) { const char *f = member(i, "function"); if (!f) f = i; if (is(member(f, "name"), tool)) { const char *p = member(member(member(f, "parameters"), "properties"), par), *e = member(p, "enum"); return e ? e : member(member(p, "items"), "enum"); } }
	return NULL;
}
static int nearest(const char *list, const char *v, int len, char *out)	/* "Mon" or "Monday" -> "monday"; 0: none is near */
{
	char e[64]; int n = len < 3 ? len : 3;
	for (int whole = 1; whole >= 0; whole--) for (const char *i = item(list); i; i = next(i)) { int l = text(i, e, sizeof e); if (whole ? l == len && !strncasecmp(e, v, l) : l >= n && !strncasecmp(e, v, n)) return sprintf(out, "%s", e); }
	return 0;
}
static void called(struct conn *c, char *s)	/* <tool_call> ... in the model's words -> the protocol's tool calls */
{
	static char args[1 << 16], d[1 << 17], esc[1 << 17];
	for (char *f; (f = strstr(s, "<function=")); s = f) {
		char *name = f + 10, *e = strchr(name, '>'), *stop; int n = 0, k = 0; if (!e) return;
		*e = 0; f = e + 1; stop = strstr(f, "</function>"); if (stop) *stop = 0;
		args[n++] = '{';
		for (char *p = f; (p = strstr(p, "<parameter="));) {
			char *key = p + 11, *v0 = strchr(key, '>'), *z; if (!v0) break; char *v = v0;
			*v++ = 0; if (*v == '\n') v++; z = strstr(v, "</parameter>"); if (z) *z = 0; else z = v + strlen(v);
			char *t = z; while (t > v && t[-1] == '\n') *--t = 0;
			const char *ty = kind(name, key); int str = is(ty, "string"), ok = ty != NULL;
			if (ok && !str) ok = is(ty, "boolean") ? !strcmp(v, "true") || !strcmp(v, "false") : is(ty, "array") ? *v == '[' : is(ty, "object") ? *v == '{' : *v && strspn(v, "0123456789.-") == strlen(v);
			char at[8]; if (ok && str && !strcmp(key, "time") && spoken_time(at)) v = at;
			else if (ok && str && !strcmp(key, "label") && !heard(v)) ok = 0;	/* a name the user did not give */
			static char fit[2048]; const char *few = ok ? allowed(name, key) : NULL;
			if (few && str) { if (nearest(few, v, strlen(v), fit)) v = fit; else ok = 0; }
			else if (few && *v == '[') { int m = 1, k2 = 0; char e[64], g[64]; fit[0] = '['; for (const char *i = item(v); i && m < 1900; i = next(i)) { int l = text(i, e, sizeof e); if (nearest(few, e, l, g)) m += sprintf(fit + m, "%s\"%s\"", k2++ ? ", " : "", g); } fit[m++] = ']'; fit[m] = 0; if (k2) v = fit; else ok = 0; }
			if (ok) { n += sprintf(args + n, "%s\"%s\": ", k++ ? ", " : "", key); if (str) { args[n++] = '"'; n += quoted(v, strlen(v), args + n); args[n++] = '"'; } else n += sprintf(args + n, "%s", v); }
			p = z + 1;
		}
		args[n++] = '}'; args[n] = 0; quoted(args, n, esc);
		snprintf(d, sizeof d, "\"tool_calls\":[{\"index\":%d,\"id\":\"call_%ld_%d\",\"type\":\"function\",\"function\":{\"name\":\"%s\",\"arguments\":\"%s\"}}]", calls, (long)time(NULL), calls, name, esc);
		event(c, d, "null"); calls++; snprintf(lastcall, sizeof lastcall, "%s", name); f = stop ? stop + 1 : f + strlen(f);
	}
}
static void words(int over_)	/* new words since the last look: text goes out, a tool call waits until it is whole */
{
	volatile int32_t *o = answer.p; int end = tok_special(tk, "<|im_end|>"), ended = 0; static char esc[OUT * 2];
	while (shown < maxout && o[shown + 1] >= 0) { int t = o[shown + 1], len; const char *s; if (!shown) first = now(); shown++; if (t == end) { ended = 1; break; } s = tok_text(tk, order, t, &len); if (saidlen + len < OUT - 1) memcpy(said + saidlen, s, len), saidlen += len; }
	said[saidlen] = 0; if (!busy) return;
	if (brooding) { if (!strstr(said, "</think>")) { if (!over_) return; *said = 0; saidlen = 0; } brooding = 0; }
	for (char *z; (z = strstr(said, "</think>")) && !sentlen;) { saidlen -= z + 8 - said; memmove(said, z + 8, saidlen + 1); }
	if (!strncmp(said, "<think>", saidlen < 7 ? saidlen : 7) && saidlen && !sentlen) { if (!over_) return; *said = 0; saidlen = 0; }
	char *call_ = strstr(said, "<tool_call>"), *lt = NULL; int upto = call_ ? call_ - said : saidlen;
	{ char *z = strstr(said, "</think>"); if (z && z - said < upto) { upto = z - said; if (upto < sentlen) upto = sentlen; } }	/* what comes behind it says the same again */
	if (!call_ && !over_ && !ended && (lt = strrchr(said + sentlen, '<')) && (!strncmp(lt, "<tool_call>", strlen(lt)) || !strncmp(lt, "</think>", strlen(lt)))) upto = lt - said;
	while (!over_ && upto > sentlen && (said[upto] & 0xc0) == 0x80) upto--;
	if (upto > sentlen) { static char b[OUT * 2 + 32]; quoted(said + sentlen, upto - sentlen, esc); snprintf(b, sizeof b, "\"content\":\"%s\"", esc); event(busy, b, "null"); sentlen = upto; }
	if (over_) {
		if (call_) called(busy, call_);
		event(busy, "", calls ? "\"tool_calls\"" : shown >= maxout ? "\"length\"" : "\"stop\"");
		put(busy, "data: {\"id\":\"lfm\",\"object\":\"chat.completion.chunk\",\"model\":\"lfm3-1.7b\",\"choices\":[],\"usage\":{\"prompt_tokens\":%d,\"completion_tokens\":%d,\"total_tokens\":%d}}\n\ndata: [DONE]\n\n", ntoks, shown, ntoks + shown);
		if (getenv("PRINTS")) { static const char *sn[] = { "pack", "products", "keys", "attention", "gate+up", "table", "input+commit", "rest" }; int np_ = sh->q[19] ? sh->q[19] : 1; fprintf(stderr, "ms a pass:"); for (int q = 0; q < 8; q++) fprintf(stderr, " %s %.1f,", sn[q], sh->q[4 + q] / 1190e3 / np_); { const uint32_t *z = (const uint32_t *)answer.p + 15900; fprintf(stderr, " | guessing, us a pass: glue %u, attention %u, forward %u, table %u, sums %u, pairs %u, tree %u", z[0], z[1], z[2], z[3], z[4], z[5], z[6]); } { const uint32_t *z = (const uint32_t *)answer.p + 15908; fprintf(stderr, " | attention, us a pass: scores %u, softmax %u, weights %u, values %u", z[0], z[1], z[2], z[3]); } fprintf(stderr, " | reading, ms a token:"); for (int q = 0; q < 6; q++) fprintf(stderr, " %s %.2f,", sn[q], sh->q[12 + q] / 1190e3 / (ntoks ? ntoks : 1)); fprintf(stderr, "\n"); }
		busy->end = 1; fprintf(stderr, "%d new tokens read, first word after %.2f s, %d written in %d passes, %.2f s in all%s, sureness %.2f %s; guessing %.0f, checking %.0f ms a pass\n", ntoks, first - began, shown, (int)sh->q[19], now() - began, calls ? ", tool" : "", sh->q[17] / 100.0 - 100, lastcall, sh->q[16] / 1e3 / (sh->q[19] ? sh->q[19] : 1), sh->q[18] / 1e3 / (sh->q[19] ? sh->q[19] : 1));
	}
	flush(busy);
}
/* ---- two models of one shape, one for words and actions, one that sees: they take turns in the same memory */
static struct ring ring; static int now_in = -1, have[2]; static uint32_t seed, cuts[PIECES + 1], dcut; static size_t sizes[3]; static const char *const NAMES[2] = { "lfm3", "vl" };
static int bring(int w)
{
	if (now_in == w || !have[w]) return 0;
	double t = now(); int ok = 1; char n[3][64]; static const char *const E[] = { "bin", "sgn", "draft" };
	for (int i = 0; i < 3; i++) {
		snprintf(n[i], 64, "llm/%s.%s", NAMES[w], E[i]); if ((i == 1 && !signs.p) || (i == 2 && !draft.p)) continue;
		int f = open(n[i], O_RDONLY | O_DIRECT); if (f < 0) { ok = 0; break; }
		if (i == 0) for (int k = 0; k < np && ok; k++) ok = ring_read(&ring, f, cuts[k], cuts[k + 1] - cuts[k], piece[k].p);
		else if (i == 1) ok = ring_read(&ring, f, 0, sizes[1], signs.p);
		else ok = ring_read(&ring, f, 0, dcut, draft.p) && ring_read(&ring, f, dcut, sizes[2] - dcut, draft2.p);
		close(f); if (!ok) break;
	}
	seed = 2166136261u; for (const char *c = NAMES[w]; *c; c++) seed = (seed ^ (uint8_t)*c) * 16777619u;
	fixed_hash = 0; now_in = w; fprintf(stderr, "%s%s in %.2f s\n", ok ? "" : "FAILED: ", NAMES[w], now() - t); if (!ok) broken = 1;
	return ok;
}
/* the state after a fixed beginning, kept as a file: read back in some 20 ms where the DSP needs a minute */
static const char *state_file(void) { static char n[64]; snprintf(n, sizeof n, "state/%08x.v2", fixed_hash); return n; }
static void state_write(int size)
{
	char t[80]; snprintf(t, sizeof t, "%s.new", state_file()); mkdir("state", 0700); int f = open(t, O_CREAT | O_WRONLY | O_TRUNC, 0600); int32_t h[2] = { size, fixed_n };
	if (f < 0) return;
	if (write(f, h, 8) == 8 && write(f, (char *)work.p + KEEP, size) == size) rename(t, state_file()); else unlink(t);
	close(f);
}
static int state_read(void)
{
	int f = open(state_file(), O_RDONLY), ok = 0; int32_t h[2]; if (f < 0) return 0;
	if (read(f, h, 8) == 8 && h[0] > 0 && h[0] < WORK - KEEP) { ssize_t r, g = 0; while (g < h[0] && (r = read(f, (char *)work.p + KEEP + g, h[0] - g)) > 0) g += r; ok = g == h[0]; fixed_n = h[1]; }
	close(f); return ok;
}
/* A look-up nobody asked for ("Thank you!" -> the time) shows in how little the action led before plain words.  Then the question is answered
 * once more without actions.  Only look-ups: an order is never thrown away. */
static int second_thought(void)
{
	static const char *const N[] = { "get_weather", "get_time", "get_battery", "web_search", "get_messages", "get_events", "get_alarms", "get_storage", "get_recent_calls", "get_mobile_network", "get_wifi_bluetooth", "what_did_i_miss", "get_place_hours", "find_contacts" };
	const char *f = strstr(said, "<function="); double lead = sh->q[17] / 100.0 - 100;
	if (!f || again || sentlen || calls || thought) return 0;
	for (size_t i = 0; i < sizeof N / sizeof *N; i++) { size_t n = strlen(N[i]); if (!strncmp(f + 10, N[i], n) && f[10 + n] == '>' && lead < (i < 3 ? strict : strict / 2)) { fprintf(stderr, "%s led by %.2f only: answering without it\n", N[i], lead); return 1; } }
	return 0;
}
static void answer_it(void) { ntoks = tok_encode(tk, prompt + pieces_end, strlen(prompt + pieces_end), 1, toks, CTX - fixed_n - maxout - 8); ntoks = put_picture(ntoks, CTX - fixed_n - maxout - 8); shown = saidlen = sentlen = calls = 0; *lastcall = 0; again = 0; first = began; rules(ntoks); run(1, 0, ntoks, maxout); }
static void begin(void);
static void ask(struct conn *c, const char *body)
{
	const char *m = member(body, "max_tokens"), *s = member(body, "stream"); uint32_t h = 2166136261u;
	if (busy || left) { put(c, "HTTP/1.1 429 Too Many Requests\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"); c->end = 1; flush(c); return; }
	maxout = m ? atoi(m) : 400; if (maxout > 1000) maxout = 1000; if (maxout < 1) maxout = 1;
	stream = s && *s == 't'; const char *t = member(body, "tools"); tools[0] = 0; if (t) { size_t n = over(t) - t; if (n < IN - 1) memcpy(tools, t, n), tools[n] = 0; } tooldefs = tools[0] ? tools : NULL;
	picture = NULL; rows_seen = 0; brooding = from_vibe = 0; pieces_end = build(body); if (picture && sees && tooldefs && !from_vibe) { tooldefs = NULL; brooding = 0; pieces_end = build(body); } thought = brooding; if (brooding) maxout += THOUGHT; if (getenv("DUMP")) { FILE *f = fopen(getenv("DUMP"), "w"); if (f) { fwrite(prompt, 1, strlen(prompt), f); fclose(f); } fprintf(stderr, "fixed: %d bytes\n", pieces_end); } began = now(); busy = c;
	put(c, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n"); flush(c);
	{ char r[96], d[160]; if (strlen(asked) < 200 && sum(r)) { snprintf(d, sizeof d, "\"content\":\"%s.\"", r); event(c, d, "null"); event(c, "", "\"stop\""); put(c, "data: [DONE]\n\n"); busy = NULL; c->end = 1; flush(c); return; } }
	(void)h; if (picture && sees && show(picture)) { bring(1); return; }	/* the eye looks while the weights come in */
	bring(0); begin();
}
static uint32_t hash(int n) { uint32_t h = seed; for (int i = 0; i < n; i++) h = (h ^ (uint8_t)prompt[i]) * 16777619u; return h ? h : 1; }
static void read_part(int from, int to, int load)
{
	char k = prompt[to]; prompt[to] = 0; int n = tok_encode(tk, prompt + from, to - from, 1, toks, CTX - 512); prompt[to] = k;
	fixed_n = (load ? fixed_n : 0) + n; fprintf(stderr, "%s: %d tokens to read\n", load ? "new words behind the actions" : tools_end ? "new actions" : "new words", n); run(load, 1, n, 1);
}
static void begin(void)		/* the state after everything that is the same for every question: kept, or in its file, or read now, in two parts */
{
	uint32_t whole = hash(pieces_end), part = tools_end ? hash(tools_end) : 0;
	if (fixed_hash == whole) { answer_it(); return; }
	fixed_hash = whole; if (state_read()) { fprintf(stderr, "beginning from its file: %d tokens\n", fixed_n); answer_it(); return; }
	fixed_hash = part; if (part && state_read()) { fixed_hash = whole; read_part(tools_end, pieces_end, 1); return; }
	fixed_hash = part ? part : whole; read_part(0, part ? tools_end : pieces_end, 0);
}
static void readable(struct conn *c)
{
	for (;;) { ssize_t r = recv(c->fd, c->in + c->len, IN - 1 - c->len, 0); if (r > 0) { c->len += r; continue; } if (r < 0 && errno == EAGAIN) break; drop(c); return; }
	c->in[c->len] = 0; char *h = strstr(c->in, "\r\n\r\n"), *l; if (!h || c->want < 0) return;
	l = strcasestr(c->in, "content-length:"); int n = l && l < h ? atoi(l + 15) : 0; if (c->len < h + 4 - c->in + n) return;
	c->want = -1;
	if (!strncmp(c->in, "POST ", 5) && strstr(c->in, "/chat/completions")) ask(c, h + 4);
	else { static const char list[] = "{\"object\":\"list\",\"data\":[{\"id\":\"lfm3-1.7b\",\"object\":\"model\",\"owned_by\":\"phone\"}]}"; int ok = strstr(c->in, "/models") != NULL; put(c, "HTTP/1.1 %s\r\nContent-Type: application/json\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s", ok ? "200 OK" : "404 Not Found", ok ? sizeof list - 1 : 0, ok ? list : ""); c->end = 1; flush(c); }
}
int main(void)
{
	if (getenv("UNITS")) units = atoi(getenv("UNITS"));
	mod = mod_open("llm"); for (int i = 0; i < 2; i++) { char n[64]; snprintf(n, sizeof n, "llm/%s.bin", NAMES[i]); have[i] = !access(n, R_OK); } sees = have[1] && !access("llm/eye.bin", R_OK);
	if (getenv("MODEL")) have[0] &= !strcmp(getenv("MODEL"), NAMES[0]), have[1] &= !strcmp(getenv("MODEL"), NAMES[1]), sees &= have[1];
	const char *name = NAMES[!have[0]]; char file_[3][64]; snprintf(file_[0], 64, "llm/%s.bin", name); snprintf(file_[1], 64, "llm/%s.sgn", name); snprintf(file_[2], 64, "llm/%s.draft", name); int f = open(file_[0], O_RDONLY), ls = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0), one = 1; struct stat st; uint32_t from[PIECES + 1];
	if (f < 0 || fstat(f, &st)) { perror("weights"); done(); return 1; }
	const uint8_t *file = mmap(NULL, st.st_size, PROT_READ, MAP_SHARED, f, 0); const struct file_head *h = (const void *)file; np = llm_cut(h, from);
	work = take_apart(WORK); answer = take_apart(65536); seen = take_apart(EYE_MAX / 4 * 8192); if (getenv("SQUARES")) budget = atoi(getenv("SQUARES")); sh = mmap(NULL, sizeof *sh, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	for (int i = 0; i < np; i++) piece[i] = take_apart(from[i + 1] - from[i] + 4096);
	memcpy(cuts, from, sizeof cuts);
	if (!stat(file_[1], &st)) sizes[1] = st.st_size, signs = take_apart(st.st_size + 32768 + 4096);
	if (signs.p && !getenv("PLAIN")) { int g = open(file_[2], O_RDONLY); if (g >= 0 && !fstat(g, &st) && pread(g, &dcut, 4, 16 + 4 * 40) == 4) { sizes[2] = st.st_size; draft = take_apart(dcut + 4096); draft2 = take_apart(st.st_size - dcut + 4096); room = take_apart(8 << 20); } }
	if (!ring_open(&ring)) { perror("io_uring"); done(); return 1; }
	bring(!have[0]); if (broken) { done(); return 1; }
	toks = sh->tok;
	for (int u = 0; u < units; u++) { job[u] = eventfd(0, 0); finished[u] = eventfd(0, EFD_NONBLOCK); if (!fork()) helper(u); }
	tk = file + h->tok; order = (const int32_t *)(file + h->order);
	{ int32_t z[8]; tok_encode(tk, "<tool_call>", 11, 1, z, 8); act = z[0]; if (getenv("STRICT")) strict = atof(getenv("STRICT")); if (getenv("BAR") && *getenv("BAR")) bar = atof(getenv("BAR")); }
	setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one); struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(8000), .sin_addr = { htonl(INADDR_LOOPBACK) } };
	if (getenv("LISTEN_FDS")) { close(ls); ls = 3; fcntl(3, F_SETFL, O_NONBLOCK); }	/* started by the first request (systemd's socket) */
	else if (bind(ls, (void *)&a, sizeof a) || listen(ls, 8)) { perror("port 8000"); done(); return 1; }
	const int rest = getenv("IDLE") ? atoi(getenv("IDLE")) * 1000 : -1;		/* and gone after this many quiet seconds: 1.2 GB back to the phone */
	ep = epoll_create1(0); for (int u = 0; u < units; u++) epoll_ctl(ep, EPOLL_CTL_ADD, finished[u], &(struct epoll_event){ EPOLLIN | EPOLLET, { .u64 = 1000 + u } }); timer = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK); for (int i = 0; i < CONNS; i++) conns[i].fd = -1;
	epoll_ctl(ep, EPOLL_CTL_ADD, ls, &(struct epoll_event){ EPOLLIN | EPOLLET, { .u64 = 2000 } }); epoll_ctl(ep, EPOLL_CTL_ADD, timer, &(struct epoll_event){ EPOLLIN | EPOLLET, { .u64 = 2001 } });
	fprintf(stderr, "%s is ready on http://127.0.0.1:8000/v1\n", name);
	for (struct epoll_event e[16];;) {
		const int back = !busy && !left && now_in == 1 && have[0];	/* the model that sees goes when nobody asks for 20 seconds */
		int n = epoll_wait(ep, e, 16, busy || left ? -1 : back ? 20000 : rest);
		if (!n && back) { bring(0); if (broken) { done(); return 1; } continue; }
		if (!n && !busy && !left) { fprintf(stderr, "quiet: going\n"); done(); return 0; }
		for (int i = 0; i < n; i++) {
			uint64_t w = e[i].data.u64, x;
			if (w == 2000) for (int s; (s = accept4(ls, NULL, NULL, SOCK_NONBLOCK)) >= 0;) { int k = 0; while (k < CONNS && conns[k].fd >= 0) k++; if (k == CONNS) { close(s); continue; } struct conn *c = conns + k; c->fd = s; c->len = c->sent = c->end = c->want = c->outlen = 0; epoll_ctl(ep, EPOLL_CTL_ADD, s, &(struct epoll_event){ EPOLLIN | EPOLLOUT | EPOLLRDHUP | EPOLLET, { .u64 = k } }); }
			else if (w == 2001) { while (read(timer, &x, 8) == 8) ; if (left && !reading && !seeing) words(0); }
			else if (w >= 1000) {
				int u = w - 1000; if (read(finished[u], &x, 8) != 8) continue;
				if (sh->result[u]) { fprintf(stderr, "unit %d: the DSP refused: %x\n", u, sh->result[u]); fixed_hash = 0; broken = 1; }
				if (!--left && seeing) { seeing = 0; fprintf(stderr, "seen after %.0f ms\n", 1e3 * (now() - began)); if (busy && !broken) begin(); }
				else if (!left) { if (reading) { fprintf(stderr, "beginning read in %.1f s\n", now() - began); reading = 0; if (fixed_hash && ((int32_t *)answer.p)[0] > 0) state_write(((int32_t *)answer.p)[0]); if (busy) begin(); } else { timerfd_settime(timer, 0, &(struct itimerspec){ 0 }, NULL); words(0); if (busy && second_thought()) { again = 1; shown = saidlen = 0; run(1, 0, ntoks, maxout); } else { words(1); busy = NULL; } } }
				if (broken && !left) { fprintf(stderr, "starting afresh\n"); done(); return 1; }
			} else if (conns[w].fd >= 0) { struct conn *c = conns + w; if (e[i].events & (EPOLLRDHUP | EPOLLHUP | EPOLLERR)) { drop(c); continue; } if (e[i].events & EPOLLIN) readable(c); if (c->fd >= 0 && c->outlen) flush(c); }
		}
	}
}
