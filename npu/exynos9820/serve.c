/* SPDX-License-Identifier: GPL-3.0-or-later */
/* serve.c: hearing, thinking and speaking on the Galaxy S10e's neural processor, behind the socket and the paths of ../API.md. Nothing leaves the phone.
 *
 *   POST /v1/chat/completions        LFM3-1.7B, streamed or not, with tools: the usual chat protocol
 *   POST /v1/audio/transcriptions    Parakeet 0.6B v3 (25 languages): a WAV file, a form with one, or audio/L16 at 16 kHz; {"text": ...}
 *   POST /v1/audio/speech            tiny-voca: {"voice": "ru", "speaker": 0, "tokens": [...], "stress": [...], "speed": 1}: audio/L16 at 24 kHz.
 *                                    Text becomes tokens in libvibeos-speech, which has the dictionaries
 *   GET  /v1/models                  what is there
 *
 * One process, one epoll. A chat answer is written word by word as straight code; between two words pump() looks after the connections, so the phone can hear
 * and speak while it still writes. The neural processor does every product of hearing and speaking and reads the chat's text (up to 256 words at a time);
 * single words are written by the two big processor cores, half of each matrix each: a neural processor made for blocks is slower at that. */
#define _GNU_SOURCE
#include "../engine/tok.h"
#include "fc.h"
#include "hear/engine.h"
#include "llm.h"
#include "nl.h"
#include "speak/tts.h"
#include <arpa/inet.h>
#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/epoll.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum { CTX = 8192, IN = 4 << 20, OUT = 2 << 20, CONNS = 8, SLOTS = 5, FRAMES = 1536, LFM = 1, HEAR = 2, SPEAK = 4 };
static struct conn { int fd, len, sent, end, want, waits, later, begun; const char *body; char in[IN], out[OUT]; int outlen; } conns[CONNS];
static double now(void) { return nl_now(); }
static const void *tk; static const int32_t *order; static uint32_t vocab; static llm *lfm; static int ep, listening, calls, stream, quit;
static char prompt[IN * 2], said[1 << 18], raw[1 << 18]; static int tools_end, saidlen, sentlen, rawlen; static const char *tooldefs; static char lastcall[64]; static struct conn *busy;
#define NO_CALL_ACTIONS						/* a call that rings is answered or declined by Vibe itself, without the model */
#include "chat.h"
static void put(struct conn *c, const char *f, ...) __attribute__((format(printf, 2, 3)));
static void put(struct conn *c, const char *f, ...) { va_list v; va_start(v, f); c->outlen += vsnprintf(c->out + c->outlen, (size_t)(OUT - c->outlen), f, v); va_end(v); if (c->outlen > OUT - 1) c->outlen = OUT - 1; }
static void drop(struct conn *c) { close(c->fd); c->fd = -1; c->waits = 0; }
static void flush(struct conn *c)
{
	while (c->fd >= 0 && c->sent < c->outlen) { const ssize_t r = send(c->fd, c->out + c->sent, (size_t)(c->outlen - c->sent), MSG_NOSIGNAL); if (r <= 0) { if (r < 0 && errno == EAGAIN) return; drop(c); return; } c->sent += (int)r; }
	if (c->fd < 0) return;
	c->sent = c->outlen = 0; if (c->end) drop(c);
}
static void reply(struct conn *c, const char *status, const char *type, const void *body, size_t n)
{
	put(c, "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n", status, type, n);
	if (c->outlen + (int)n < OUT) { memcpy(c->out + c->outlen, body, n); c->outlen += (int)n; }
	c->end = 1; flush(c);
}
static void refuse(struct conn *c, const char *status, const char *why) { char b[300]; const int n = snprintf(b, sizeof b, "{\"error\":{\"message\":\"%s\"}}", why); reply(c, status, "application/json", b, (size_t)n); }
static char whole_calls[1 << 17];				/* for an answer in one piece */
static void event(struct conn *c, const char *delta, const char *finish)	/* one piece of the answer */
{
	if (!stream) { const char *t = strstr(delta, "\"tool_calls\":["); if (t) { const size_t l = strlen(whole_calls), n = strlen(t + 14) - 1; if (l + n + 2 < sizeof whole_calls) { if (l) strcat(whole_calls, ","); strncat(whole_calls, t + 14, n); } } return; }
	put(c, "data: {\"id\":\"lfm\",\"object\":\"chat.completion.chunk\",\"created\":%ld,\"model\":\"lfm3-1.7b\",\"choices\":[{\"index\":0,\"delta\":{%s},\"finish_reason\":%s}]}\n\n", (long)time(NULL), delta, finish);
}
#include "calls.h"

/* ---- the text read so far. Beginnings that come back (the phone's actions, the two helpers of a Russian question) are kept whole, in memory and in a file: reading
 * a kept one takes some milliseconds instead of seconds */
static struct slot { uint32_t hash; size_t size; uint8_t *mem; long used; } slots[SLOTS]; static long uses;
static char held[IN * 2]; static int heldlen;			/* the text behind the model's present state; 0: unknown */
static void pump(int ms);
static uint32_t hash_of(const char *s, int n) { uint32_t h = 2166136261u; for (int i = 0; i < n; i++) h = (h ^ (uint8_t)s[i]) * 16777619u; return h ? h : 1; }
static const char *state_dir(void) { const char *d = getenv("STATE_DIRECTORY"); return d ? d : "state"; }	/* systemd names it */
static uint32_t made_by;					/* this program with this model, by the sizes and dates of their files: no other one's states are read */
static void who_makes(void)
{
	static const char *const F[3] = { "lfm3.bin", "lfm3.pack", "/proc/self/exe" }; int64_t v[6] = { 0 }; struct stat st;
	for (int i = 0; i < 3; i++) if (!stat(F[i], &st)) v[2 * i] = st.st_size, v[2 * i + 1] = st.st_mtime;
	made_by = hash_of((const char *)v, sizeof v);
}
static const char *state_file(uint32_t h) { static char n[300]; snprintf(n, sizeof n, "%.250s/%08x-%08x.n1", state_dir(), made_by, h); return n; }
static int row;						/* the last pass's last row */
static int read_text(const char *s, int n, int head)		/* reads n more bytes of text; the best next word, -1: no room */
{
	static int32_t t[CTX]; int c = 0; const int k = tok_encode(tk, s, (size_t)n, 1, t, CTX); if (!k || llm_pos(lfm) + k >= CTX - 8) return -1;
	for (int i = 0; i < k; i += c) { c = k - i < ROWS ? k - i : ROWS; if (!llm_forward(lfm, t + i, NULL, c, head && i + c == k)) return -1; llm_commit(lfm, NULL, c); if (busy) pump(0); }
	row = c - 1; return head ? llm_best(lfm, row) : 0;
}
static int kept(uint32_t h)
{
	struct slot *old = slots; struct stat st; int f;
	for (int i = 0; i < SLOTS; i++) { if (slots[i].hash == h) { llm_state_load(lfm, slots[i].mem); slots[i].used = ++uses; return 1; } if (slots[i].used < old->used) old = slots + i; }
	if ((f = open(state_file(h), O_RDONLY)) < 0) return 0;
	int ok = !fstat(f, &st) && (size_t)st.st_size <= llm_size(CTX); if (ok && !old->mem) ok = (old->mem = mmap(NULL, llm_size(CTX), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0)) != MAP_FAILED;
	size_t g = 0; while (ok && g < (size_t)st.st_size) { const ssize_t r = read(f, old->mem + g, (size_t)st.st_size - g); if (r <= 0) ok = 0; else g += (size_t)r; }
	close(f); if (!ok) return 0;
	old->hash = h; old->size = g; old->used = ++uses; utimensat(AT_FDCWD, state_file(h), NULL, 0); llm_state_load(lfm, old->mem); return 1;
}
static void keep(uint32_t h, int file)
{
	struct slot *o = slots; for (int i = 0; i < SLOTS; i++) if (slots[i].used < o->used) o = slots + i;
	if (!o->mem && (o->mem = mmap(NULL, llm_size(CTX), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0)) == MAP_FAILED) { o->mem = NULL; return; }
	o->hash = h; o->size = llm_state_size(lfm); o->used = ++uses; llm_state_save(lfm, o->mem); if (!file) return;
	char t[320]; snprintf(t, sizeof t, "%s.new", state_file(h)); mkdir(state_dir(), 0700); const int f = open(t, O_CREAT | O_WRONLY | O_TRUNC, 0600); if (f < 0) return;
	size_t g = 0; while (g < o->size) { const ssize_t r = write(f, o->mem + g, o->size - g); if (r <= 0) break; g += (size_t)r; }
	close(f); if (g == o->size) rename(t, state_file(h)); else unlink(t);
}
/* the state after the first at[n - 1] bytes of s; the bytes before at[0], at[1], ... change ever more seldom, and each part is read only when it has changed. The last of
 * several parts is short and changes every day: it is kept in memory alone, and so is anything Vibe knows about the user */
static int beginning(const char *s, const int *at, int n)
{
	const uint32_t h = hash_of(s, at[n - 1]); heldlen = 0; if (kept(h)) return 0;
	if (n > 1) { if (beginning(s, at, n - 1)) return -1; } else llm_rewind(lfm);
	const int from = n > 1 ? at[n - 2] : 0, was = llm_pos(lfm); const double t = now(); if (read_text(s + from, at[n - 1] - from, 0)) return -1;
	const char *own = strstr(s, " These are your notes about the user"); keep(h, n < 3 && (!own || own - s >= at[n - 1])); fprintf(stderr, "a new beginning: %d words in %.1f s\n", llm_pos(lfm) - was, now() - t); return 0;
}
static void tidy(void)							/* what no conversation began with for a month goes, and what another version made */
{
	DIR *d = opendir(state_dir()); struct stat st; char n[600], own[16]; if (!d) return; snprintf(own, sizeof own, "%08x-", made_by);
	for (struct dirent *e; (e = readdir(d));) { snprintf(n, sizeof n, "%.250s/%s", state_dir(), e->d_name); if (strstr(e->d_name, ".n1") && !stat(n, &st) && (strncmp(e->d_name, own, 9) || time(NULL) - st.st_mtime > 30 * 86400)) unlink(n); }
	closedir(d);
}

/* ---- a question in Russian. LFM3 knows in English much of what it gets wrong in Russian (46 against 78 of 100 questions right): so the question is translated, answered
 * in English without a Russian letter, and the answer goes back to it as a note. (Not what it is told to do: it takes "bluetooth" for a blender, and half past seven for four) */
#define SAY(q, a) "\n" q "<|im_end|>\n<|im_start|>assistant\n<think></think>" a "<|im_end|>\n<|im_start|>user"
static const char TRANSLATE[] = "<|startoftext|><|im_start|>system\nTranslate every question into English. Do not answer it.<|im_end|>\n<|im_start|>user"
	SAY("Сколько лет Петру?", "How old is Peter?") SAY("Кто написал «Остров сокровищ»?", "Who wrote \"Treasure Island\"?") SAY("Столица Сирии?", "What is the capital of Syria?");
static const char ENGLISH[] = "<|startoftext|><|im_start|>system\nAnswer in English, in one or two short sentences, without lists, headings or formulas.<|im_end|>\n<|im_start|>user";
static int act;							/* the word that begins a call */
enum { CYRILLIC = 1, CALL = 2, MARKS = 4, LATIN = 8 };
static int aside(const char *begin, const char *ask, char *out, int most, int question)	/* a short answer outside the conversation */
{
	static char t[8192]; int n = 0, y; const int end = tok_special(tk, "<|im_end|>"); *out = 0;
	const int all = (int)strlen(begin); if (beginning(begin, &all, 1)) return 0;
	const int k = snprintf(t, sizeof t, "\n%s<|im_end|>\n<|im_start|>assistant\n<think></think>", ask); if (k >= (int)sizeof t) return 0;
	llm_banning = CYRILLIC; y = read_text(t, k, 1);
	for (int j = 0; j < 60 && y >= 0 && y != end && busy; j++) {
		int len; const char *s = tok_text(tk, order, y, &len); for (int q = 0; q < len && n < most - 1; q++) out[n++] = s[q] == '\n' ? ' ' : s[q];
		out[n] = 0; char *z = strstr(out, "</think>"); if (z) { *z = 0; n = (int)(z - out); break; }
		const char e = n ? out[n - 1] : 0; if (question && e == '?') break;
		if (!question && n > 30 && (e == '.' || e == '!') && (out[n - 2] | 32) >= 'a' && (out[n - 2] | 32) <= 'z' && (out[n - 3] | 32) >= 'a' && (out[n - 3] | 32) <= 'z') break;	/* a sentence; not after an initial or a number */
		if (!llm_forward(lfm, &y, NULL, 1, 1)) break;
		llm_commit(lfm, NULL, 1); y = llm_best(lfm, 0); pump(0);
	}
	llm_banning = 0; return n;
}
static char asked_ru[1024];					/* what the user said last, without what Vibe wrote behind it */
static int russian(int *fact)					/* it is Russian; fact: a short question about something one knows or does not know */
{
	static const char *const W[] = { "кто", "кого", "кому", "кем", "где", "когда", "сколько", "как", "чей", "чья", "чьё", "что так", "столиц", "куда", "откуда", "в чём", "назов" };
	const char *u = NULL; char low[1024]; int ru = 0, words = 1, n = 0; *fact = 0;
	for (const char *p = prompt; (p = strstr(p, "<|im_start|>user\n")); p += 17) u = p + 17;
	const char *e = u ? strstr(u, "<|im_end|>") : NULL; if (!e || e - u >= (long)sizeof asked_ru) return 0;
	memcpy(asked_ru, u, (size_t)(e - u)); asked_ru[e - u] = 0; char *hint = strstr(asked_ru, "\n\n["); if (hint) *hint = 0;
	for (const unsigned char *c = (unsigned char *)asked_ru; *c && n < (int)sizeof low - 2; c++) {	/* small letters */
		ru += (*c & 0xfe) == 0xd0; words += *c == ' ';
		if (*c == 0xd0 && c[1] >= 0x90 && c[1] <= 0x9f) { low[n++] = (char)0xd0; low[n++] = (char)(*++c + 0x20); }
		else if (*c == 0xd0 && c[1] >= 0xa0 && c[1] <= 0xaf) { low[n++] = (char)0xd1; low[n++] = (char)(*++c - 0x20); }
		else low[n++] = (char)*c;
	}
	low[n] = 0; if (ru < 3) return 0;
	const int mark = strchr(low, '?') != NULL;		/* the recogniser forgets it now and then: then the first word tells */
	for (size_t i = 0; i < sizeof W / sizeof *W && words <= 16 && !*fact; i++) for (const char *p = low; (p = strstr(p, W[i])) && !*fact; p++) *fact = p == low || (mark && p[-1] == ' ');
	const size_t l = strlen(asked_ru); if (*fact && !mark && l && l < sizeof asked_ru - 2) { if (strchr(".! ", asked_ru[l - 1])) asked_ru[l - 1] = '?'; else strcpy(asked_ru + l, "?"); }
	return 1;
}

/* what Vibe knows about the user stands in the middle of its instructions and changes every few questions: it goes to their end, so that only it is read again */
static int move_notes(int fixed)
{
	static char part[1 << 14]; char *a = strstr(prompt, " These are your notes about the user from earlier"), *e = a ? strstr(a, "\n The user speaks to you") : NULL, *z = e ? strstr(e, "\n\nThe tools are only for") : NULL;
	if (!z || z > prompt + fixed || (size_t)(++e - a) >= sizeof part) return 0;
	const size_t n = (size_t)(e - a); memcpy(part, a, n); memmove(a, e, (size_t)(z - e)); memcpy(a + (z - e), part, n); return 1;
}
/* what so small a model does not work out by itself: whom "him" means, and which date the day after tomorrow has. The first goes behind the actions, the second behind the date */
static void put_in(int at, const char *text) { const size_t l = strlen(text), n = strlen(prompt); if (n + l < sizeof prompt) { memmove(prompt + at + l, prompt + at, n - (size_t)at + 1); memcpy(prompt + at, text, l); } }
static int dress(int fixed)
{
	static const char RULES[] = "When the user says \"him\", \"her\", \"them\" or \"back\" about someone just named, that person is meant. Example: \"Who called last?\" - Tom Berger. - \"Call him back.\" - you call propose_call with to \"Tom Berger\" at once.\n\"Undo\" - you call undo_last_action.\n\n";
	static const char *const D[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" }; static const char LAST[] = "\n\nThe tools are only for this phone";
	/* everyday words it knows badly. (Whole example conversations in Russian made it worse: it said "done" and did nothing) */
	static const char RUSSIAN[] = "In Russian: «Который час?» - you call get_time. «Перезвони ему.» - you call propose_call with to the person just named. «Набери Олю.» - you call propose_call with to «Оля». «Потише.» - you call set_volume with change down. «Выключи блютус.» - you call set_wifi_bluetooth with radio bluetooth and on false. «Напиши Оле, что я еду.» - you call propose_message with to «Оля» and text «Я еду».\n\n";
	if (!tools_end) return fixed;
	const int ru = strstr(prompt, "Always answer in Russian") != NULL;
	put_in(tools_end, RULES); tools_end += (int)sizeof RULES - 1; fixed += (int)sizeof RULES - 1;
	if (ru) { put_in(tools_end, RUSSIAN); tools_end += (int)sizeof RUSSIAN - 1; fixed += (int)sizeof RUSSIAN - 1; }
	char days[400]; int n = sprintf(days, "\nDates:"); time_t t = time(NULL); struct tm d; localtime_r(&t, &d); d.tm_hour = 12;
	for (int i = 0; i < 8; i++) { struct tm x = d; x.tm_mday += i; mktime(&x); n += sprintf(days + n, "%s %s%s %04d-%02d-%02d", i ? "," : "", i == 0 ? "today " : i == 1 ? "tomorrow " : i == 2 ? "the day after tomorrow " : "", D[x.tm_wday], x.tm_year + 1900, x.tm_mon + 1, x.tm_mday); }
	n += sprintf(days + n, "."); char *z = strstr(prompt + tools_end, LAST); if (z && z < prompt + fixed) { put_in((int)(z - prompt), days); fixed += n; }
	return fixed;
}
/* the notes stay behind their questions: Vibe does not know them, so they are put back into every later request of the conversation. What was read stays read */
static struct { uint32_t hash; char say[700]; } notes[16]; static int nnotes;
static void put_notes(int fixed)				/* and the language to answer in, which Vibe writes behind each question, stands behind each result of an action too: behind an English one it is forgotten */
{
	static char with[sizeof prompt]; int n = fixed; char *p = prompt + fixed; char hint[96] = ""; memcpy(with, prompt, (size_t)fixed);
	for (char *u; (u = strstr(p, "<|im_start|>")); ) {
		u += 12; const int user = !strncmp(u, "user\n", 5), tool = !strncmp(u, "tool\n", 5); char *e = strstr(u, "<|im_end|>"); if (!e) break;
		memcpy(with + n, p, (size_t)(e - p)); n += (int)(e - p); p = e;
		if (user) {
			const uint32_t h = hash_of(u + 5, (int)(e - u) - 5); for (int i = 0; i < 16; i++) if (notes[i].hash == h && n + sizeof notes[i].say < sizeof with) { n += sprintf(with + n, "%s", notes[i].say); break; }
			const char *a = NULL; for (const char *x = u; (x = strstr(x, "\n\n[Answer in ")) && x < e; x++) a = x + 1;
			if (a && e - a < (long)sizeof hint && strncmp(a, "\n[Answer in English", 19)) { memcpy(hint, a, (size_t)(e - a)); hint[e - a] = 0; } else *hint = 0;
		} else if (tool && *hint && n + sizeof hint < sizeof with) n += sprintf(with + n, "%s", hint);
	}
	const size_t l = strlen(p); if (n + l < sizeof with) { memcpy(with + n, p, l + 1); memcpy(prompt, with, n + l + 1); }
}

/* ---- what must come next in a call, from the tools' own descriptions: it is read in one pass instead of being chosen word by word */
static int keys(const char *o, int i, char *out)		/* the i-th name in an object; 0: there is none */
{
	if (!o || *o != '{') return 0;
	for (const char *a = ws(o + 1); *a == '"'; i--) { if (!i) { out[text(a, out, 64)] = 0; return 1; } a = ws(over(ws(ws(over(a)) + 1))); if (*a != ',') break; a = ws(a + 1); }
	return 0;
}
static const char *tool_named(const char *name) { for (const char *i = item(tooldefs); i; i = next(i)) { const char *f = member(i, "function"); if (!f) f = i; if (is(member(f, "name"), name)) return f; } return NULL; }
static int needed(const char *f, const char *key) { char k[64]; for (const char *i = item(member(member(f, "parameters"), "required")); i; i = next(i)) { k[text(i, k, sizeof k)] = 0; if (!strcmp(k, key)) return 1; } return 0; }
static int ends_in(const char *s, int n, const char *e) { const int l = (int)strlen(e); return n >= l && !memcmp(s + n - l, e, (size_t)l); }
static int must(const char *call, char *out)			/* call: the text from <tool_call> to now */
{
	const char *f = strstr(call, "<function="), *open = NULL; const int n = (int)strlen(call); *out = 0; char k[64], name[64], one[64] = "";
	if (!f) return !strcmp(call, "<tool_call>") ? sprintf(out, "\n<function=") : 0;
	f += 10; const char *z = strchr(f, '>');
	if (!z) {						/* the only action whose name begins like this */
		const size_t l = strlen(f); int many = 0; if (!l) return 0;
		for (const char *i = item(tooldefs); i; i = next(i)) { const char *t = member(i, "function"); if (!t) t = i; if (!everyday(t)) continue; k[text(member(t, "name"), k, sizeof k)] = 0; if (!strncmp(k, f, l) && ++many) strcpy(one, k); }
		return many == 1 ? sprintf(out, "%s>\n", one + l) : 0;
	}
	if (z - f >= (long)sizeof name) return 0;
	memcpy(name, f, (size_t)(z - f)); name[z - f] = 0; const char *tool = tool_named(name), *props = member(member(tool, "parameters"), "properties"); if (!tool) return 0;
	for (const char *p = z; (p = strstr(p, "<parameter=")); p += 11) open = p + 11;
	if (open && !strstr(open, "</parameter>")) {
		const char *v = strchr(open, '>');
		if (!v) {					/* a parameter's name */
			const size_t l = strlen(open); int many = 0; char had[80]; if (!l) return 0;
			for (int i = 0; keys(props, i, k); i++) { snprintf(had, sizeof had, "<parameter=%s>", k); if (!strstr(call, had) && !strncmp(k, open, l) && ++many) strcpy(one, k); }
			return many == 1 ? sprintf(out, "%s>\n", one + l) : 0;
		}
		if (v[1] == '\n' && v[2]) {			/* its value: one of a list, or over with the line where it is no free text */
			char key[64]; if (v - open >= (long)sizeof key) return 0;
			memcpy(key, open, (size_t)(v - open)); key[v - open] = 0; v += 2; const char *few = member(member(props, key), "enum"); const size_t l = strlen(v); int many = 0;
			for (const char *i = item(few); i; i = next(i)) { k[text(i, k, sizeof k)] = 0; if (!strncmp(k, v, l) && ++many) strcpy(one, k); }
			if (many == 1) return sprintf(out, "%s\n</parameter>\n", one + l);
			if (l > 1 && v[l - 1] == '\n' && strcmp(key, "text") && strcmp(key, "content")) return sprintf(out, "</parameter>\n");
		}
		return ends_in(call, n, "\n</") ? sprintf(out, "parameter>\n") : 0;
	}
	if (call[n - 1] != '\n') return ends_in(call, n, "</parameter>") || call[n - 1] == '>' ? sprintf(out, "\n") : 0;
	int left = 0, want = 0;					/* the next parameter, or the end */
	for (int i = 0; keys(props, i, k); i++) { char had[80]; snprintf(had, sizeof had, "<parameter=%s>", k); if (strstr(call, had)) continue; left++; if (needed(tool, k) && ++want) strcpy(one, k); }
	return !left ? sprintf(out, "</function>") : want == 1 && left == 1 ? sprintf(out, "<parameter=%s>\n", one) : want ? sprintf(out, "<parameter=") : 0;
}

/* ---- an answer */
static void tell(int over_)					/* what is new goes out; a call waits until it is whole */
{
	static char esc[sizeof said * 2]; char *call_ = strstr(said, "<tool_call>"), *lt; int upto = call_ ? (int)(call_ - said) : saidlen;
	for (char *z; (z = strstr(said, "</think>")) && !sentlen;) { saidlen -= (int)(z + 8 - said); memmove(said, z + 8, (size_t)saidlen + 1); call_ = strstr(said, "<tool_call>"); upto = call_ ? (int)(call_ - said) : saidlen; }
	if (saidlen && !sentlen && !strncmp(said, "<think>", (size_t)(saidlen < 7 ? saidlen : 7))) { if (!over_) return; *said = 0; saidlen = upto = 0; }
	{ char *z = strstr(said, "</think>"); if (z && z - said < upto) { upto = (int)(z - said); if (upto < sentlen) upto = sentlen; } }	/* what comes behind it says the same again */
	if (!call_ && !over_ && (lt = strrchr(said + sentlen, '<')) && (!strncmp(lt, "<tool_call>", strlen(lt)) || !strncmp(lt, "</think>", strlen(lt)))) upto = (int)(lt - said);
	while (!over_ && upto > sentlen && (said[upto] & 0xc0) == 0x80) upto--;
	if (upto > sentlen && stream) { quoted(said + sentlen, upto - sentlen, esc); put(busy, "data: {\"id\":\"lfm\",\"object\":\"chat.completion.chunk\",\"model\":\"lfm3-1.7b\",\"choices\":[{\"index\":0,\"delta\":{\"content\":\"%s\"},\"finish_reason\":null}]}\n\n", esc); }
	sentlen = upto > sentlen ? upto : sentlen;
	if (over_ && call_) called(busy, call_);
	flush(busy);
}
static int wrong_call(void)					/* an action there is not, one that nobody asked for, or the same again in one turn: it has what it asked for */
{
	char *f = strstr(said, "<function="), *z = f ? strstr(f, "</function>") : NULL; if (!z) return 0;
	char name[64]; const char *e = strchr(f, '>'); if (e - f - 10 >= (long)sizeof name) return 1;
	memcpy(name, f + 10, (size_t)(e - f - 10)); name[e - f - 10] = 0; if (!tool_named(name)) return 1;
	const char *u = prompt; for (const char *p = prompt; (p = strstr(p, "<|im_start|>user\n")); p += 17) u = p;
	const char *w = u + 17; const int how = !strncmp(w, "Как ", 7) || !strncmp(w, "как ", 7) || !strncasecmp(w, "how ", 4) || !strncasecmp(w, "wie ", 4) || !strncasecmp(w, "cómo ", 6);
	if (how && (!strncmp(name, "set_", 4) || !strncmp(name, "propose_", 8))) return 1;	/* "How do I fall asleep faster?" asks for advice: nothing is changed */
	const char keep = z[11]; z[11] = 0; const int had = strstr(u, f) != NULL; z[11] = keep; return had;
}
static int only_looks(void)					/* a look-up nobody asked for ("Thank you!" -> the time)? An order is never thrown away */
{
	static const char *const N[] = { "get_weather", "get_time", "get_battery", "web_search", "get_messages", "get_events", "get_alarms", "get_storage", "get_recent_calls", "get_mobile_network", "get_wifi_bluetooth", "what_did_i_miss", "get_place_hours", "find_contacts" };
	const char *f = strstr(said, "<function="); if (!f) return 0;
	for (size_t i = 0; i < sizeof N / sizeof *N; i++) { const size_t n = strlen(N[i]); if (!strncmp(f + 10, N[i], n) && f[10 + n] == '>') return i < 3 ? 2 : 1; }
	return 0;
}
/* `note` behind the user's last words, which end at `at`, in this request and in all that follow; the text's new length */
static int stand(int at, const char *note)
{
	const char *u = NULL; for (const char *p = prompt; p < prompt + at && (p = strstr(p, "<|im_start|>user\n")); p += 17) u = p + 17;
	static char tail[256]; snprintf(tail, sizeof tail, "%s", strstr(prompt + at, "<|im_end|>")); const uint32_t h = hash_of(u, at - (int)(u - prompt)); int o = 0;
	while (o < 16 && notes[o].hash != h) o++;
	if (o == 16) o = nnotes++ % 16;
	notes[o].hash = h; snprintf(notes[o].say, sizeof notes[o].say, "%s", note); return at + sprintf(prompt + at, "%s%s", notes[o].say, tail);
}
static float order_line[MIND_SIZE + 1]; static int order_there;		/* learnt for LFM3-1.7B on 230 requests (the branch npu-known-in-english, npu/test/inside) */
static sigset_t open_;						/* the signals as they were at the start */
static char home_[300];					/* where this program lies, with a stroke at the end */
static int can_draw(void) { return !access("draw.bin", R_OK) && !access("draw.bin.chip", R_OK); }
/* A picture needs the whole processor and much memory: this program becomes the one that draws (draw/draw.c), which answers on the same connection and ends. The next request starts
 * this one again. The sentence goes through a pipe: a command line can be read by everybody */
static void paint(struct conn *c)
{
	static char what[1024], en[2048], seed[24], path[320]; const char *m = member(c->body, "seed"); text(member(c->body, "prompt"), what, 600); const long long s = m ? atoll(m) : 1; c->waits = 0; busy = c;
	int foreign = 0; for (const char *p = what; *p; p++) foreign |= *p & 0x80; if (foreign && lfm) { int ok = aside(TRANSLATE, what, en, sizeof en, 1); heldlen = 0; if (ok && *en) snprintf(what, sizeof what, "%.1000s", en); }
	/* not drawn: nakedness and sex, and real cruelty. The model has no filter of its own */
	static const char NOT[] = "nude naked nsfw porn porno pornographic erotic erotica sex sexual sexy hentai topless lingerie genitals penis vagina breasts nipples gore beheading rape corpse";
	char low[1024]; int n = 0; for (const char *p = what;; p++) { const char l = (char)(*p | 32); if (l >= 'a' && l <= 'z' && n < 60) { low[n++] = l; continue; } low[n] = 0; if (n && among(low, NOT)) { refuse(c, "422 Unprocessable Entity", "not drawn"); busy = NULL; return; } n = 0; if (!*p) break; }
	int p[2]; if (!*what || pipe(p)) { refuse(c, "400 Bad Request", "prompt is missing"); busy = NULL; return; }
	if (write(p[1], what, strlen(what)) < 0) {} close(p[1]); snprintf(seed, sizeof seed, "%lld", s); fprintf(stderr, "draws\n"); nl_stop(); fcntl(c->fd, F_SETFL, 0); dup2(p[0], 0); dup2(c->fd, 1);
	sigprocmask(SIG_SETMASK, &open_, NULL); snprintf(path, sizeof path, "%sdraw", home_); execl(path, "draw", "draw.bin", "-", "-http", seed, (char *)NULL); perror(path); exit(1);
}
static int others(const struct conn *c) { for (int i = 0; i < CONNS; i++) if (conns + i != c && conns[i].fd >= 0 && conns[i].waits) return 1; return 0; }
static void answer(struct conn *c)
{
	const char *body = c->body, *m = member(body, "max_tokens"), *s = member(body, "stream"); static char tools[IN], fact[2048]; const int end = tok_special(tk, "<|im_end|>"); int written = 0, most = m ? atoi(m) : 400, read_ = 0, noted = 0; const double t0 = now(); double first = 0;
	c->waits = 0; busy = c; most = most > 1000 ? 1000 : most < 0 ? 0 : most;	/* 0: only read, for the question to come */ stream = s && *s == 't'; tools[0] = 0; *whole_calls = 0; calls = 0; *lastcall = 0;
	const char *t = member(body, "tools"); if (t) { const size_t n = (size_t)(over(t) - t); if (n < sizeof tools - 1) memcpy(tools, t, n), tools[n] = 0; }
	tooldefs = tools[0] ? tools : NULL; picture = NULL; from_vibe = 0;
	int fixed = build(body); const int leans = leaning(); move_notes(fixed); fixed = dress(fixed); put_notes(fixed); int len = (int)strlen(prompt), y; float lead = 1e9f; static uint8_t *here;
	int parts[3], nparts = 0; const char *day = strstr(prompt, "Today is "); if (tools_end) parts[nparts++] = tools_end; if (tools_end && day && day - prompt > tools_end && day - prompt < fixed) parts[nparts++] = (int)(day - prompt); parts[nparts++] = fixed;
	const int aloud = strstr(prompt, "no lists, no headings, no markdown") != NULL, brief_ = aloud && strstr(prompt, "one to three short sentences"), mine = most > 1 && !getenv("NO_NOTE"); int ends = 0, before = 0, look_up = 0; if (mine) russian(&look_up); static char en[2048]; const int in_ru = strstr(prompt, "Always answer in Russian") != NULL; int order_ = 0;
	int turn = 0; for (const char *p = prompt + fixed; (p = strstr(p, "<|im_start|>")); p++) if (strncmp(p + 12, "assistant", 9) || strstr(p + 12, "<|im_start|>")) turn = (int)(p - prompt); const int theirs = turn && !strncmp(prompt + turn + 12, "user", 4);	/* the last message is the user's, not an action's result */
	if (getenv("DUMP")) { FILE *f = fopen(getenv("DUMP"), "a"); if (f) { fprintf(f, "%s\n=====\n", prompt); fclose(f); } }
	const int aside_ = !tooldefs && strstr(prompt, "You keep short notes about a person") != NULL;	/* Vibe's own work, which nobody waits for: it gives way to a question, and starts again after it */
	if (stream && !c->begun++) { put(c, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n"); flush(c); }
	saidlen = sentlen = rawlen = 0; *said = 0;
	static char *was; static int waslen; if (!was) was = malloc(sizeof prompt);	/* the text behind `here` */
	{ char r[96]; if (strlen(asked) < 200 && sum(r)) { saidlen = snprintf(said, sizeof said, "%s.", r); goto told; } }		/* sums are worked out, not guessed */
	for (int again = 0;;) {
		int from = heldlen && heldlen < len && !memcmp(prompt, held, (size_t)heldlen) ? heldlen : 0;	/* the conversation goes on where it stopped */
		if (!from && heldlen && getenv("DUMP")) { int d = 0; while (d < heldlen && prompt[d] == held[d]) d++; fprintf(stderr, "differs at %d of %d: [%.200s] had [%.200s]\n", d, heldlen, prompt + d, held + d); }
		if (!from && here && waslen && waslen < len && !memcmp(prompt, was, (size_t)waslen)) { llm_state_load(lfm, here); from = waslen; memcpy(held, prompt, (size_t)waslen); }
		if (!from) { if (beginning(prompt, parts, nparts)) { heldlen = 0; break; } from = fixed; }
		if (!again && !noted) before = 0;			/* the place behind the question, before the answer: here a note goes, and an answer can start anew */
		if (!again && !noted) {
			for (const char *p = prompt + fixed; (p = strstr(p, "<|im_end|>\n<|im_start|>assistant\n")); p++) before = (int)(p - prompt);
			if (before < from) before = 0;
			if (before && !here && (here = mmap(NULL, llm_size(CTX), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0)) == MAP_FAILED) here = NULL, before = 0;
			if (before) { const int p1 = llm_pos(lfm); if (before > from && read_text(prompt + from, before - from, 0) < 0) { heldlen = 0; break; } read_ += llm_pos(lfm) - p1; from = before; llm_state_save(lfm, here); memcpy(was, prompt, (size_t)before); waslen = before; }
		}
		llm_banning = (again || !tooldefs ? CALL : 0) | (aloud ? MARKS : 0) | (in_ru && tooldefs && !getenv("NOLATIN") ? LATIN : 0);	/* an answer in Russian begins with a Russian word, or it goes on in English */
		const int p0 = llm_pos(lfm); y = read_text(prompt + from, len - from, 1); llm_banning = 0; read_ += llm_pos(lfm) - p0; if (y < 0) { heldlen = 0; break; }
		memcpy(held, prompt, (size_t)len); heldlen = len; lead = y == act ? llm_lead(lfm, row, act) : 1e9f;
		/* after a few questions the model forgets that it can act, and answers an order with "done". Inside it still knows: a line through what it holds behind layer 18 tells
		 * an order from a question. Which action is meant it knows best without the conversation, so the order is carried out behind the instructions alone, unless it leans on what was said */
		if (tooldefs && theirs && mine && !again && !noted && order_there && !order_) {
			const float side = llm_mind(lfm, order_line); fprintf(stderr, "%s order (%.1f), led by %.1f%s\n", side > 0 ? "an" : "no", side, y == act ? lead : 0, leans ? ", leans" : "");
			if (side > 0) {
				order_ = 1; if (turn > fixed && !leans) { memmove(prompt + fixed, prompt + turn, (size_t)(len - turn) + 1); len -= turn - fixed; before = 0; if (beginning(prompt, parts, nparts) || (y = read_text(prompt + fixed, len - fixed, 1)) < 0) { heldlen = 0; break; } memcpy(held, prompt, (size_t)len); heldlen = len; }
				lead = y == act ? llm_lead(lfm, row, act) : 0; if (lead < 1) lead = 1; y = act;
			}
			else if (y == act) { fprintf(stderr, "a question: answering without an action\n"); again = 1; if (before) { llm_state_load(lfm, here); heldlen = before; } else heldlen = 0; continue; }
		}
		if (y != act && !order_ && look_up && before && !noted && busy) {	/* the note stands behind the question, and only it and the start of the answer are read again */
			noted = 1; const double t = now(); static char know[1024]; const int ok = aside(TRANSLATE, asked_ru, en, sizeof en, 1) && strchr(en, '?') && aside(ENGLISH, en, know, sizeof know, 0); if (!busy) { heldlen = 0; break; }
			llm_state_load(lfm, here); heldlen = before; memcpy(held, prompt, (size_t)before);
			if (ok) { fprintf(stderr, "asked itself in English, %.2f s\n", now() - t); snprintf(fact, sizeof fact, "\n(A correct note: %.560s Say it in Russian, names in Russian too.)", know); len = stand(before, fact); }
			continue;
		}
		if (y != act) llm_banning = (aloud ? MARKS : 0) | (again || !tooldefs ? CALL : 0);
		first = now(); saidlen = sentlen = rawlen = written = 0; *said = 0; int unread = 0;
		for (; written < most && y != end && busy; written++) {
			int l; const char *w = tok_text(tk, order, y, &l); if (saidlen + l < (int)sizeof said - 1) { memcpy(said + saidlen, w, (size_t)l); saidlen += l; said[saidlen] = 0; memcpy(raw + rawlen, w, (size_t)l); rawlen += l; }
			if (aside_ && others(c)) { c->waits = c->later = 1; busy = NULL; heldlen = 0; llm_banning = 0; fprintf(stderr, "the notes wait\n"); return; }
			if (!aside_) tell(0); if (brief_ && saidlen > 24 && strchr(".!?", said[saidlen - 1]) && (said[saidlen - 2] & 0x80 || (said[saidlen - 2] | 32) >= 'a') && !strchr(" .", said[saidlen - 3]) && !strstr(said, "<tool_call>")) ends++;
			char *call = strstr(said, "<tool_call>"); static char sure[256]; int32_t t[64]; int k = 1; t[0] = y;
			if (call && strstr(call, "</function>")) { written++; unread = l; break; }	/* the rest of a call says nothing; one call at a time, as its result may change the next */
			if (call) llm_banning = 0;
			if (call) for (int m; (m = must(call, sure)) > 0;) {
				const int more = tok_encode(tk, sure, (size_t)m, 1, t + k, 64 - k); if (more <= 0 || k + more >= 60 || saidlen + m >= (int)sizeof said - 1) break;
				k += more; memcpy(said + saidlen, sure, (size_t)m + 1); saidlen += m; memcpy(raw + rawlen, sure, (size_t)m); rawlen += m; if (strstr(sure, "</function>")) { unread = -1; break; }
			}
			if (unread) { unread = 0; written++; for (int i = 1; i < k; i++) { int n; tok_text(tk, order, t[i], &n); unread += n; } unread += l; break; }
			if (!llm_forward(lfm, t, NULL, k, 1)) break;
			llm_commit(lfm, NULL, k); y = llm_best(lfm, k - 1); pump(0); if (ends == 3) y = end;	/* Vibe reads answers aloud: three sentences, as it asked for */
		}
		llm_banning = 0; if (heldlen + rawlen < (int)sizeof held) { memcpy(held + heldlen, raw, (size_t)rawlen); heldlen += rawlen - unread; } else heldlen = 0;
		const int wrong = wrong_call(), look = only_looks(); if (wrong) lead = -1; if (busy && wrong && sentlen) { char *z = strstr(said, "<tool_call>"); if (z) { *z = 0; saidlen = (int)(z - said); } heldlen = 0; break; }	/* words of this answer are out already: they stay, the action goes */
		if (busy && !again && !sentlen && (wrong || (look && lead < 1))) { fprintf(stderr, "%s led by %.2f: answering without it\n", wrong ? "a wrong action" : "a look-up", lead); again = 1; ends = 0; if (before && !noted) { llm_state_load(lfm, here); heldlen = before; } else heldlen = 0; continue; }
		break;
	}
told:	if (busy) {
		tell(1); const char *why = calls ? "tool_calls" : written >= most ? "length" : "stop"; static char esc[sizeof said * 2]; char q[16]; snprintf(q, sizeof q, "\"%s\"", why);
		if (stream) { event(c, "", q); put(c, "data: {\"id\":\"lfm\",\"object\":\"chat.completion.chunk\",\"model\":\"lfm3-1.7b\",\"choices\":[],\"usage\":{\"prompt_tokens\":%d,\"completion_tokens\":%d,\"total_tokens\":%d}}\n\ndata: [DONE]\n\n", read_, written, read_ + written); c->end = 1; flush(c); }
		else { static char b[sizeof said * 2 + sizeof whole_calls + 1024]; said[sentlen] = 0; quoted(said, sentlen, esc); const int n = snprintf(b, sizeof b, "{\"id\":\"lfm\",\"object\":\"chat.completion\",\"created\":%ld,\"model\":\"lfm3-1.7b\",\"choices\":[{\"index\":0,\"message\":{\"role\":\"assistant\",\"content\":\"%s\"%s%s%s},\"finish_reason\":%s}],\"usage\":{\"prompt_tokens\":%d,\"completion_tokens\":%d,\"total_tokens\":%d}}", (long)time(NULL), esc, *whole_calls ? ",\"tool_calls\":[" : "", whole_calls, *whole_calls ? "]" : "", q, read_, written, read_ + written); reply(c, "200 OK", "application/json", b, (size_t)n); }
	}
	fprintf(stderr, "%d words read, first after %.2f s, %d written at %.1f a second%s%s\n", read_, first ? first - t0 : 0, written, first && now() > first ? written / (now() - first) : 0, calls ? ", " : "", lastcall); busy = NULL;
}

/* ---- hearing and speaking */
static stt ear; static struct tts *mouth[2]; static const char *const VOICES[2] = { "ru", "en" };
u64 stt_clock(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (u64)t.tv_sec * 1000000000ull + (u64)t.tv_nsec; }
static void hear(struct conn *c, const char *body, int n)
{
	static char text[1 << 16]; static char esc[sizeof text * 2 + 64]; const char *w = memmem(body, (size_t)(n < 8192 ? n : 8192), "RIFF", 4), *pcm = body; int bytes = n, len = 0; const double t = now();
	if (w) { pcm = NULL; for (const char *p = w + 12; p + 8 <= body + n;) { uint32_t l; memcpy(&l, p + 4, 4); if (!memcmp(p, "data", 4)) { pcm = p + 8; bytes = (int)((long)l < body + n - pcm ? (long)l : body + n - pcm); break; } p += 8 + ((l + 1) & ~1u); } }
	if (!pcm || bytes < 800) { refuse(c, "400 Bad Request", "no sound: 16 kHz, 16 bit, one channel"); return; }
	static int16_t x[IN / 2]; const int all = bytes / 2; memcpy(x, pcm, (size_t)all * 2); *text = 0;
	for (int a = 0; a < all;) {				/* longer than half a minute: cut at the quietest tenth of a second of the last third */
		const int most = (int)ear.h->tmax * 1280; int m = all - a;
		if (m > most) { long long best = -1; m = most; for (int q = most * 2 / 3; q + 1600 <= most; q += 400) { long long e = 0; for (int i = 0; i < 1600; i++) e += abs(x[a + q + i]); if (best < 0 || e < best) best = e, m = q + 800; } }
		if (len && len < (int)sizeof text - 2) text[len++] = ' ';
		len += stt_run(&ear, x + a, m, 0, text + len, (int)sizeof text - len); a += m;
	}
	int k = sprintf(esc, "{\"text\":\""); k += quoted(text, len, esc + k); k += sprintf(esc + k, "\"}"); reply(c, "200 OK", "application/json", esc, (size_t)k);
	fprintf(stderr, "heard %.1f s in %.0f ms\n", all / 16000.0, 1e3 * (now() - t));
}
static int numbers(const char *a, int *out, int most) { int n = 0; for (const char *i = item(a); i && n < most; i = next(i)) out[n++] = atoi(i); return n; }
static void speak(struct conn *c, const char *body)
{
	int ids[TTS_TOKENS], st[TTS_TOKENS] = { 0 }, v = -1; char name[16]; text(member(body, "voice"), name, sizeof name); for (int i = 0; i < 2; i++) if (mouth[i] && !strcmp(name, VOICES[i])) v = i;
	const int n = numbers(member(body, "tokens"), ids, TTS_TOKENS); numbers(member(body, "stress"), st, TTS_TOKENS); const char *s = member(body, "speed"), *w = member(body, "speaker"), *g = member(body, "gain"); const double t = now();
	if (v < 0) { refuse(c, "404 Not Found", "no such voice"); return; }
	int16_t id[TTS_TOKENS]; uint8_t sb[TTS_TOKENS]; for (int i = 0; i < n; i++) id[i] = (int16_t)ids[i], sb[i] = (uint8_t)st[i];
	if (!n) { refuse(c, "400 Bad Request", "no tokens it can speak"); return; }
	if (!tts_start(mouth[v], id, sb, n, w ? atoi(w) : 0, s ? strtof(s, NULL) : 1, 0)) { refuse(c, "413 Payload Too Large", "too long for one utterance"); return; }
	while (tts_step(mouth[v])) ;
	/* it stops at its last frame, however much there is left to say */
	if (tts_frames(mouth[v]) >= FRAMES) { refuse(c, "413 Payload Too Large", "too long for one utterance"); return; }
	const int frames = tts_frames(mouth[v]); const float loud = g ? strtof(g, NULL) : .85f; put(c, "HTTP/1.1 200 OK\r\nContent-Type: audio/L16;rate=%d\r\nContent-Length: %d\r\nConnection: close\r\n\r\n", TTS_RATE, frames * TTS_FRAME * 2);
	for (int16_t pcm[TTS_FRAME]; c->outlen + (int)sizeof pcm < OUT && tts_pull(mouth[v], pcm, loud);) { memcpy(c->out + c->outlen, pcm, sizeof pcm); c->outlen += (int)sizeof pcm; if (c->outlen > 16384) flush(c); }
	c->end = 1; flush(c); fprintf(stderr, "spoke %.1f s in %.0f ms\n", frames * TTS_FRAME / (double)TTS_RATE, 1e3 * (now() - t));
}

/* ---- connections */
static void readable(struct conn *c)
{
	while (c->fd >= 0) { const ssize_t r = recv(c->fd, c->in + c->len, (size_t)(IN - 1 - c->len), 0); if (r > 0) { c->len += (int)r; if (c->len >= IN - 1) { refuse(c, "413 Payload Too Large", "too long"); return; } continue; } if (r < 0 && errno == EAGAIN) break; drop(c); return; }
	c->in[c->len] = 0; char *h = c->fd < 0 || c->want < 0 ? NULL : strstr(c->in, "\r\n\r\n"); if (!h) return;
	*h = 0; const char *l = strcasestr(c->in, "content-length:"); const int n = l ? atoi(l + 15) : 0; const int go_on = strcasestr(c->in, "expect: 100-continue") != NULL; *h = '\r';
	if (n < 0 || n >= IN - 4096) { refuse(c, "413 Payload Too Large", "too long"); return; }
	if (c->len < h + 4 - c->in + n) { if (go_on && !c->want) { c->want = 1; put(c, "HTTP/1.1 100 Continue\r\n\r\n"); flush(c); } return; }
	c->want = -1; c->body = h + 4; const int post = !strncmp(c->in, "POST ", 5); *h = 0; const int chat = strstr(c->in, "/chat/completions") != NULL, sound = strstr(c->in, "/audio/transcriptions") != NULL, voice = strstr(c->in, "/audio/speech") != NULL, models = strstr(c->in, "/models") != NULL;
	if (post && strstr(c->in, "/images/generations") && can_draw()) c->waits = 2;	/* pictures: draw.c */
	else if (post && chat && lfm) c->waits = 1;			/* its turn comes when the answer before is written */
	else if (post && sound && ear.h) hear(c, c->body, n);
	else if (post && voice && (mouth[0] || mouth[1])) speak(c, c->body);
	else if (models) {						/* as ../API.md has it: all are there and in the chip's form, or this would not run. Names of their own: none of them is the POCO's model, which Vibe downloads under its name */
		static const char *const V[2] = { "voice-ru", "voice-en" }; char b[700]; int k = sprintf(b, "{\"chip\": \"NPU\", \"data\": ["), n = 0;
		#define HAS(id, kind) k += sprintf(b + k, "%s{\"id\": \"%s\", \"kind\": \"%s\", \"state\": \"ready\"}", n++ ? ", " : "", id, kind)
		if (lfm) HAS("lfm3", "chat"); if (ear.h) HAS("parakeet", "hearing"); for (int i = 0; i < 2; i++) if (mouth[i]) HAS(V[i], "voice"); if (can_draw()) HAS("sdxs", "drawing");
		#undef HAS
		k += sprintf(b + k, "]}"); reply(c, "200 OK", "application/json", b, (size_t)k);
	}
	else refuse(c, "404 Not Found", "not here");
}
static int served;						/* requests since the last look */
static void pump(int ms)
{
	struct epoll_event e[16]; const int n = epoll_pwait(ep, e, 16, ms, &open_);	/* only here a signal gets through, so none is missed between a look and a wait */
	for (int i = 0; i < n; i++) {
		const uint64_t w = e[i].data.u64;
		if (w == 2000) { for (int s; (s = accept4(listening, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC)) >= 0;) { int k = 0; while (k < CONNS && conns[k].fd >= 0) k++; if (k == CONNS) { close(s); continue; } struct conn *c = conns + k; c->fd = s; c->len = c->sent = c->end = c->want = c->outlen = c->waits = c->later = c->begun = 0; epoll_ctl(ep, EPOLL_CTL_ADD, s, &(struct epoll_event){ EPOLLIN | EPOLLOUT | EPOLLRDHUP | EPOLLET, { .u64 = (uint64_t)k } }); } continue; }
		struct conn *c = conns + w; if (c->fd < 0) continue;
		served++; if (e[i].events & (EPOLLHUP | EPOLLERR)) drop(c); else if (e[i].events & EPOLLIN) readable(c);
		if (c->fd >= 0 && (e[i].events & EPOLLRDHUP) && (c == busy || c->waits || c->want >= 0)) drop(c);	/* the other side has gone: an answer nobody reads is not written */
		if (c->fd >= 0 && c->outlen) flush(c);
		if (busy == c && c->fd < 0) busy = NULL;
	}
	if (quit && busy) { drop(busy); busy = NULL; }
}
static void stop(int s) { (void)s; quit = 1; }

/* ---- the start */
static void own_core(int core) { cpu_set_t c; CPU_ZERO(&c); CPU_SET(core, &c); sched_setaffinity(0, sizeof c, &c); }
static void *anon(size_t n, int shared) { void *p = mmap(NULL, n, PROT_READ | PROT_WRITE, (shared ? MAP_SHARED : MAP_PRIVATE | MAP_NORESERVE) | MAP_ANON, -1, 0); if (p == MAP_FAILED) { perror("memory"); exit(1); } return p; }
static void copy_in(int fd, uint8_t *o, uint64_t at, uint64_t len) { for (ssize_t g; len && (g = pread(fd, o + at, len < 1 << 22 ? len : 1 << 22, (off_t)at)) > 0; at += (uint64_t)g, len -= (uint64_t)g) posix_fadvise(fd, (off_t)at, g, POSIX_FADV_DONTNEED); }
static const void *file(const char *name, size_t *n, int *fd) { struct stat st; const int f = open(name, O_RDONLY | O_CLOEXEC); void *p; if (f < 0 || fstat(f, &st) || (p = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_SHARED, f, 0)) == MAP_FAILED) { if (f >= 0) close(f); return NULL; } *n = (size_t)st.st_size; if (fd) *fd = f; else close(f); return p; }
static int by_place(const void *a, const void *b) { const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b; return x < y ? -1 : x > y; }
/* Parakeet's file without the matrices the neural processor keeps, in memory of its own, which is read two to three times as fast as a mapped file */
struct rest { char id[8]; uint64_t size; uint32_t n, none; struct { uint64_t at, len; } part[400]; };	/* a file without them: what is left, one piece after the other behind this head */
#define REST_ID "RESTOF01"
static int without(const char *name, const char *to, int (*each)(const void *file, uint32_t *at))
{
	static uint32_t at[400], cut[400][2]; static struct rest r = { REST_ID }; size_t size, from = 0; const uint8_t *b = file(name, &size, NULL); if (!b || memcmp(b, "STT2", 4)) { fprintf(stderr, "no whole %s here\n", name); return 1; }
	const int n = each(b, at); for (int i = 0; i < n; i++) { const struct matrix *m = (const struct matrix *)(b + at[i]); cut[i][0] = m->w; cut[i][1] = m->k * m->n; } qsort(cut, (size_t)n, 8, by_place);
	r.size = size; for (int i = 0; i <= n; i++) { const size_t end = i < n ? cut[i][0] : size; if (end > from && r.n < 400) { r.part[r.n].at = from; r.part[r.n++].len = end - from; } if (i < n) from = (size_t)cut[i][0] + cut[i][1]; }
	FILE *g = fopen(to, "wb"); int ok = g && fwrite(&r, sizeof r, 1, g) == 1; for (uint32_t i = 0; ok && i < r.n; i++) ok = fwrite(b + r.part[i].at, 1, r.part[i].len, g) == r.part[i].len;
	if ((g && fclose(g)) || !ok) { perror(to); return 1; }
	return 0;
}
static const uint8_t *rest_of(const char *name, size_t *size)	/* each piece at its old place, nothing where the matrices were; NULL: no such file, or not whole */
{
	static struct rest r; const int f = open(name, O_RDONLY | O_CLOEXEC); if (f < 0) return NULL;
	int ok = read(f, &r, sizeof r) == sizeof r && !memcmp(r.id, REST_ID, 8) && r.n <= 400 && r.size < 1u << 30; uint8_t *o = ok ? anon(r.size, 0) : NULL; off_t at = sizeof r;
	for (uint32_t i = 0; ok && i < r.n; i++) { ok = r.part[i].at <= r.size && r.part[i].len <= r.size - r.part[i].at; for (uint64_t k = 0; ok && k < r.part[i].len;) { const ssize_t g = pread(f, o + r.part[i].at + k, r.part[i].len - k, at); ok = g > 0; if (ok) k += (uint64_t)g, at += g; } }
	close(f); if (!ok || memcmp(o, "STT2", 4)) { fprintf(stderr, "%s: damaged, or not a recogniser's file\n", name); return NULL; }
	*size = r.size; return o;
}
static int ears(const void *f, uint32_t *at)
{
	const hdr *h = f; const uint8_t *b = f; int n = 0; at[n++] = (uint32_t)((const uint8_t *)&h->so - b);
	for (uint32_t l = 0; l < h->L; l++) { const layer *y = h->l + l; const fc *m[] = { &y->f1a, &y->f1b, &y->q, &y->k, &y->v, &y->o, &y->c1, &y->c2, &y->f2a, &y->f2b }; for (int i = 0; i < 10; i++) at[n++] = (uint32_t)((const uint8_t *)m[i] - b); }
	return n;
}
extern int tts_matrices(const void *file, uint32_t *at);
static const char *const PACKS[3] = { "lfm3.pack", "hear.pack", "voice.pack" };
static int make_pack(int which)					/* once, from whole numbers made on a computer: levels.lv for LFM3, hear.bin, the voices */
{
	size_t n; const uint8_t *b = which ? NULL : file("levels.lv", &n, NULL); struct stat st; const int f = open("lfm3.bin", O_RDONLY); struct file_head h; const double t = now();
	if (b && !fstat(f, &st) && pread(f, &h, sizeof h, 0) == sizeof h && !memcmp(b, "LEVELS01", 8)) {
		const struct { uint64_t key; uint32_t K, N; uint64_t w, u; } *e = (const void *)(b + 16); const uint32_t c = *(const uint32_t *)(b + 8);
		for (int l = 0; l < L; l++) { const struct layer_file *y = h.layer + l; const struct { uint64_t at; int s; } want[4] = { { y->m1, y->type == 'c' ? NL_CONV : NL_QKVG }, { y->m2, NL_OUT }, { y->w13, NL_GATE }, { y->w2, NL_DOWN } };
			for (int i = 0; i < 4; i++) { uint32_t k = 0; while (k < c && e[k].key != want[i].at) k++; if (k == c || nl_add(want[i].at, want[i].s, (const int8_t *)b + e[k].w, (const float *)(b + e[k].u))) { fprintf(stderr, "levels.lv does not fit lfm3.bin\n"); return -1; } } }
	}
	else if (!which) { fprintf(stderr, "levels.lv and lfm3.bin are needed for this\n"); return -1; }
	if (f >= 0) close(f);
	static uint32_t at[400]; const char *const names[3] = { "hear.bin", "voice-ru.tvq", "voice-en.tvq" };
	for (int i = which == 2 ? 1 : 0; i < (which ? 2 * which - 1 : 0); i++) { const void *v = file(names[i], &n, NULL); if (!v) continue; if (!i && memcmp(v, "STT2", 4)) { fprintf(stderr, "hear.bin: not whole\n"); return -1; } const int k = i ? tts_matrices(v, at) : ears(v, at); for (int j = 0; j < k; j++) if (fc_keep(v, at[j], (uint64_t)(2 + i), 1)) return -1; munmap((void *)v, n); }
	if (nl_pack(PACKS[which])) { perror(PACKS[which]); return -1; }
	fprintf(stderr, "%s: packed for the neural processor in %.0f s\n", PACKS[which], now() - t); return 0;
}
int main(int argc, char **argv)
{
	const char *dir = getenv("MODELS") ? getenv("MODELS") : "/usr/share/vibeos-npu-s10e"; char runtime[300]; static uint32_t at[400]; size_t n; const double t0 = now(); const pid_t me = getpid();
	{ char self[256]; const ssize_t l = readlink("/proc/self/exe", self, sizeof self - 1); self[l > 0 ? l : 0] = 0; char *z = strrchr(self, '/'); if (z) *z = 0; snprintf(runtime, sizeof runtime, "%s/runtime.ncp", self); }
	{ char p[320]; snprintf(p, sizeof p, "%.*sorder.f32", (int)(strlen(runtime) - strlen("runtime.ncp")), runtime); FILE *g = fopen(p, "rb"); order_there = g && fread(order_line, 4, MIND_SIZE + 1, g) == MIND_SIZE + 1; if (g) fclose(g); if (!order_there) fprintf(stderr, "%s is missing: orders in the middle of a conversation may be missed\n", p); }
	snprintf(home_, sizeof home_, "%.*s", (int)(strlen(runtime) - strlen("runtime.ncp")), runtime);
	if (chdir(dir)) { perror(dir); return 1; }
	if (argc > 2 && !strcmp(argv[1], "--pack")) for (int i = 0; i < 3; i++) if (!strncmp(PACKS[i], argv[2], strlen(argv[2]))) return nl_start(runtime, 0) || make_pack(i) ? 1 : (nl_stop(), 0);
	if (argc > 2 && !strcmp(argv[1], "--rest")) return without("hear.bin", argv[2], ears);
	if (argc > 1) { fprintf(stderr, "serve, serve --pack lfm3|hear|voice, serve --rest FILE\n"); return 2; }
	{ sigset_t held_; sigemptyset(&held_); sigaddset(&held_, SIGTERM); sigaddset(&held_, SIGINT); sigprocmask(SIG_BLOCK, &held_, &open_); }
	signal(SIGTERM, stop); signal(SIGINT, stop); signal(SIGPIPE, SIG_IGN); own_core(6); for (int i = 0; i < CONNS; i++) conns[i].fd = -1;

	/* the second processes are born before any weight is loaded: a fork breaks large pages */
	int fd = -1; const uint8_t *f = file("lfm3.bin", &n, &fd); const size_t fsize = f ? n : 0; void *work = NULL, *team = NULL; static uint64_t cut[100][2], all[100][2]; const int share[3] = { 0, 500, 1000 };
	if (f && memcmp(f, "LFM3Q4\0\1", 8)) { fprintf(stderr, "lfm3.bin: not LFM3's file\n"); return 1; }
	if (f) {
		who_makes(); work = anon(llm_size(CTX), 1); team = anon(llm_team_size(), 1); llm_team(team, 2, share);
		if (!fork()) {
			prctl(PR_SET_PDEATHSIG, SIGKILL); if (getppid() != me) _exit(0); own_core(7); signal(SIGTERM, SIG_IGN); const struct file_head *h = (const void *)f; uint8_t *o = anon(fsize, 0);
			copy_in(fd, o, 0, h->layer[0].norm1); const int k = llm_parts(h, team, 1, cut); for (int i = 0; i < k; i++) copy_in(fd, o, cut[i][0], cut[i][1]);
			const uint64_t panel = (h->lo - h->head) / h->panels, a = panel * ((500 * h->panels + 500) / 1000); copy_in(fd, o, h->head + a, h->lo - h->head - a); llm_member(work, o, team, 1); _exit(0);
		}
	}
	size_t hn = 0; const uint8_t *hf = rest_of("hear.bin", &hn); stt plan_; void *room = NULL, *jobs = NULL;
	if (hf) {
		const u32 need = stt_plan(&plan_, hf, 0); room = anon(need, 1); jobs = anon(4096, 1); stt_plan(&ear, hf, room);
		if (!fork()) { prctl(PR_SET_PDEATHSIG, SIGKILL); if (getppid() != me) _exit(0); own_core(7); signal(SIGTERM, SIG_IGN); static stt mine; const uint8_t *o = rest_of("hear.bin", &hn); if (!o) _exit(1); stt_plan(&mine, o, anon(need, 0)); stt_helper(&mine, &ear, jobs); _exit(0); }
	}

	unsigned long weights = 0; int packs = 0; struct stat pk; for (int i = 0; i < 3; i++) if (!stat(PACKS[i], &pk)) weights += (unsigned long)pk.st_size, packs |= 1 << i;
	if (!packs) { fprintf(stderr, "no models in %s\n", dir); return 1; }
	if (!f != !(packs & 1) || !hf != !(packs & 2)) { fprintf(stderr, "a model's file and its .pack belong together: one is missing or damaged\n"); return 1; }
	if (nl_start(runtime, weights)) return 1;
	for (int i = 0; i < 3; i++) if (packs >> i & 1 && nl_load(PACKS[i]) < 0) { fprintf(stderr, "%s: damaged, or another version's%s%s\n", PACKS[i], *nl_why() ? ": " : "", nl_why()); nl_stop(); return 1; }
	if (hf) { munmap((void *)hf, hn); const uint8_t *o = rest_of("hear.bin", &hn); if (!o) { nl_stop(); return 1; } stt_plan(&ear, o, room); stt_share(jobs); const int k = ears(o, at); for (int i = 0; i < k; i++) if (fc_keep(o, at[i], HEAR, 0)) return 1; }
	for (int i = 0; i < 2; i++) { char v[32]; snprintf(v, sizeof v, "voice-%s.tvq", VOICES[i]); const void *b = file(v, &n, NULL); if (!b) continue; void *o = anon(n, 0); memcpy(o, b, n); munmap((void *)b, n); const int k = tts_matrices(o, at); for (int j = 0; j < k; j++) if (fc_keep(o, at[j], (uint64_t)(3 + i), 0)) return 1; mouth[i] = tts_open(o, n, anon(tts_size(FRAMES), 0), FRAMES); }
	if (f) {
		const struct file_head *h = (const void *)f; uint8_t *o = anon(fsize, 0); void *one = aligned_alloc(128, (llm_team_size() + 127) & ~(size_t)127); llm_whole(one); llm_parts(h, one, 0, all); const int k = llm_parts(h, team, 0, cut); uint64_t from = 0;
		for (int i = 0; i <= k; i++) { const uint64_t to = i < k ? cut[i][0] + cut[i][1] : fsize; if (to > from) copy_in(fd, o, from, to - from); if (i < k) from = all[i][0] + all[i][1]; }	/* without the other process's halves */
		munmap((void *)f, fsize); close(fd); h = (const void *)o; tk = o + h->tok; order = (const int32_t *)(o + h->order); vocab = h->vocab; lfm = llm_init(work, o, CTX);
		for (uint32_t i = 0; i < vocab; i++) { int l, a = 0, c = 0; const uint8_t *w = (const uint8_t *)tok_text(tk, order, (int)i, &l); for (int q = 0; q < l; q++) a |= (w[q] | 32) >= 'a' && (w[q] | 32) <= 'z', c |= w[q] >= 0xd0 && w[q] <= 0xd3; if (a && !c) llm_ban[i] |= LATIN; for (int q = 0; q < l; q++) if (w[q] >= 0xd0 && w[q] <= 0xd3) llm_ban[i] |= CYRILLIC; else if (w[q] == '*' || w[q] == '#' || w[q] == '`' || w[q] == '\n') llm_ban[i] |= MARKS; }	/* lists need lines */
		int32_t z[8]; tok_encode(tk, "<tool_call>", 11, 1, z, 8); act = z[0]; llm_ban[act] = CALL;
	}
	if (nl_ready()) return 1;

	struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(atoi(getenv("PORT") ?: "0")), .sin_addr = { htonl(INADDR_LOOPBACK) } }; int one = 1;
	if (getenv("LISTEN_FDS")) { listening = 3; fcntl(3, F_SETFL, O_NONBLOCK); }		/* started by the first request: systemd's socket, which no web page can reach */
	else if (!getenv("PORT")) { fprintf(stderr, "started by vibeos-npu-s10e.socket, or by hand with PORT=\n"); nl_stop(); return 1; }
	else { listening = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0); setsockopt(listening, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one); if (bind(listening, (void *)&a, sizeof a) || listen(listening, 8)) { perror("port"); nl_stop(); return 1; } }
	ep = epoll_create1(EPOLL_CLOEXEC); epoll_ctl(ep, EPOLL_CTL_ADD, listening, &(struct epoll_event){ EPOLLIN | EPOLLET, { .u64 = 2000 } });
	tidy(); fprintf(stderr, "ready after %.1f s:%s%s%s\n", now() - t0, lfm ? " LFM3" : "", ear.h ? " Parakeet" : "", mouth[0] || mouth[1] ? " tiny-voca" : "");
	const double rest = getenv("IDLE") ? atoi(getenv("IDLE")) : 0;		/* and gone after so many quiet seconds: its memory goes back to the phone */
	for (double last = now(); !quit;) {
		struct conn *c = NULL; for (int i = 0; i < CONNS; i++) if (conns[i].fd >= 0 && conns[i].waits && (!c || (c->later && !conns[i].later))) c = conns + i;
		if (c) { if (c->waits == 2) paint(c); else answer(c); last = now(); continue; }
		const double calm = now() - last; if (calm >= 2) nl_rest();
		if (rest > 0 && calm >= rest) { fprintf(stderr, "quiet: going\n"); break; }
		served = 0; pump(calm < 2 ? (int)((2 - calm) * 1000) + 1 : rest > 0 ? (int)((rest - calm) * 1000) + 1 : -1); if (served) last = now();
	}
	nl_stop(); return 0;
}
