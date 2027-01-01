/* SPDX-License-Identifier: GPL-3.0-or-later */
/* main.c: vibeos-npu, the language, seeing, hearing and speaking models of this phone's own chip behind a socket (../API.md).
 *
 * One process in epoll: connections, the engines' bells (eventfd) and the end of a child (pidfd).  Language and pictures are one queue, hearing and
 * speaking another where the chip can do both at once; in each, one request is worked on at a time, the others wait in the order they came.  All
 * buffers are fixed.  What the chip does happens in the engine's processes, one for each queue, see engine.h. */
#define _GNU_SOURCE
#include "engine.h"
#include "json.h"
#include "picture.h"
#include "prompt.h"
#include "../engine/tok.h"
#include <dirent.h>
#include <math.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef CONVERTER
#define CONVERTER "/usr/libexec/vibeos-npu-convert"
#endif
#ifndef TABLES
#define TABLES "/usr/share/vibeos-npu"
#endif
enum { CONNS = 8, IN = 6 << 20, OUT = 2 * sizeof(int16_t) * E_SOUND + 4096, SAID = 1 << 16, THOUGHT = 300, SWAP_BACK = 20000, STATES = 6 };
enum at { FREE, COMING, WAITING, SERVED, GOING };		/* a connection: nobody, its request comes in, waits its turn, is worked on, its answer goes out */
static struct conn { enum at at; int fd, len, sent, outlen; unsigned turn, born; char *body; int nbody; char in[IN], out[OUT]; } conns[CONNS];
static const struct engine *const engines[] = { &engine_sm7150 }, *engine_here;
static unsigned turns, births; static int ep, model_now = -1;
static struct lane { struct shared *sh; struct conn *busy; pid_t engine; int fd, go, bell; enum engine_job did; } lanes[2], *const chats = lanes, *speech = lanes + 1;	/* did: the newest job */
static struct shared *sh, *ear;		/* the first lane's and the second's */
static int doing(const struct lane *l) { return __atomic_load_n(&l->sh->job, __ATOMIC_ACQUIRE); }
static char dir[256], cache[200]; static int rest = 240;	/* and gone after so many quiet seconds */

/* what the engine has read and written last, as it stands in the chip: the next question of the same conversation goes on behind it.  As text, not as
 * tokens: the model does not always cut a word as the encoder does */
static struct { int model, len; uint64_t picture; char text[P_MAX]; } live; static uint64_t seen;	/* the picture whose rows the engine holds */
static uint64_t hash(const char *p, size_t n) { uint64_t h = 14695981039346656037u; while (n--) h = (h ^ (uint8_t)*p++) * 1099511628211u; return h; }

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static void watch(int fd, uint32_t events, uint64_t what) { epoll_ctl(ep, EPOLL_CTL_ADD, fd, &(struct epoll_event){ events, { .u64 = what } }); }
enum { BELL = 1000, ENGINE = 1010, DOOR = 1020, CONVERT, SLOTS = 1 << 16 };	/* a connection: its slot + SLOTS * its number, so that no old event reaches a new one */

/* ---- the engine's process */
void engine_ring(struct shared *s) { uint64_t x = 1; if (write((s == sh ? chats : speech)->bell, &x, 8) != 8) _exit(1); }
static void engine_live(struct lane *l)
{
	prctl(PR_SET_PDEATHSIG, SIGKILL);
	for (int i = 0; i < CONNS; i++) if (conns[i].at) close(conns[i].fd);		/* a request's connection has to end with the server's copy */
	if (!engine_here->open(dir, l->sh)) _exit(1);
	for (uint64_t x; read(l->go, &x, 8) == 8;) {
		if (!engine_here->serve(l->sh)) _exit(1);
		__atomic_store_n(&l->sh->job, JOB_NONE, __ATOMIC_RELEASE);
		engine_ring(l->sh);
	}
	_exit(0);
}
static void engine_do(struct lane *l, enum engine_job job)
{
	uint64_t x = 1; static int minds = -1; if (minds < 0) minds = getenv("VIBEOS_NPU_MIND") != NULL;
	if (!l->engine) {
		if (l->go) close(l->go);
		l->go = eventfd(0, EFD_CLOEXEC);
		if (!(l->engine = fork())) engine_live(l);
		l->fd = syscall(SYS_pidfd_open, l->engine, 0);
		watch(l->fd, EPOLLIN, ENGINE + (l - lanes));
	}
	if (job != JOB_GUESS) l->sh->guesses = 0;
	l->sh->stop = 0; l->sh->written = 0; l->did = job; if (minds) l->sh->minds = 1;
	if (job == JOB_LOOK) sh->model = MODEL_SEES;
	if (job == JOB_READ || ((job == JOB_LOAD || job == JOB_LOOK) && sh->model != model_now)) live.len = 0;
	if (job <= JOB_LOOK) model_now = sh->model;
	__atomic_store_n(&l->sh->job, job, __ATOMIC_RELEASE);
	if (write(l->go, &x, 8) != 8) perror("engine");
}

/* ---- answers */
static void put(struct conn *c, const char *f, ...) __attribute__((format(printf, 2, 3)));
static void put(struct conn *c, const char *f, ...)
{
	va_list v; const int room = OUT - c->outlen;
	va_start(v, f); const int n = vsnprintf(c->out + c->outlen, room, f, v); va_end(v);
	c->outlen += n < room ? n : room - 1;
}
static void drop(struct conn *c)
{
	for (int i = 0; i < 2; i++) if (c == lanes[i].busy) lanes[i].sh->stop = 1, lanes[i].busy = NULL;
	close(c->fd); c->at = FREE;
}
static void flush(struct conn *c)
{
	while (c->sent < c->outlen) {
		const ssize_t r = send(c->fd, c->out + c->sent, c->outlen - c->sent, MSG_NOSIGNAL);
		if (r < 0 && errno == EAGAIN) return;
		if (r <= 0) { drop(c); return; }
		c->sent += r;
	}
	c->sent = c->outlen = 0;
	if (c->at == GOING) drop(c);
}
static void end(struct conn *c) { for (int i = 0; i < 2; i++) if (c == lanes[i].busy) lanes[i].busy = NULL; c->at = GOING; flush(c); }
static void whole(struct conn *c, const char *status, const char *body)	/* a short answer, all at once */
{
	put(c, "HTTP/1.1 %s\r\nContent-Type: application/json\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s", status, strlen(body), body);
	end(c);
}
static void event(struct conn *c, const char *delta, const char *finish)	/* one piece of a chat's answer */
{
	put(c, "data: {\"id\":\"npu\",\"object\":\"chat.completion.chunk\",\"created\":%ld,\"model\":\"lfm3\",\"choices\":[{\"index\":0,\"delta\":{", (long)time(NULL));
	put(c, "%s},\"finish_reason\":%s}]}\n\n", delta, finish);
}

/* ---- the models on this phone: downloaded by the speech library, put into the chip's form here */
static const struct engine_pack *converting; static int convert_step, convert_fd = -1; static pid_t converter; static unsigned failed;	/* a bit for each pack */
static char *in_pack(const struct engine_pack *k, const char *file, const char *more)
{
	static char p[4][512]; static int i;
	i = (i + 1) & 3;
	snprintf(p[i], sizeof p[i], "%s/%s/%s%s", dir, k->id, file, more);
	return p[i];
}
static int there(const struct engine_pack *k, const char *file) { return !access(in_pack(k, file, ""), R_OK); }
static int ready(const struct engine_pack *k)
{
	for (int i = 0; i < 6 && k->step[i].to; i++) if (!there(k, k->step[i].to)) return 0;
	return 1;
}
static const struct engine_pack *pack(const char *id) { for (const struct engine_pack *k = engine_here->packs; k->id; k++) if (!strcmp(k->id, id)) return k; return NULL; }
static int kind_ready(const char *kind) { for (const struct engine_pack *k = engine_here->packs; k->id; k++) if (!strcmp(k->kind, kind) && ready(k)) return 1; return 0; }
static int has(const char *id) { const struct engine_pack *k = pack(id); return k && ready(k); }
static void convert(void)	/* the next step that can be done */
{
	if (converter) return;
	for (const struct engine_pack *k = engine_here->packs; k->id; k++) {
		if (failed >> (k - engine_here->packs) & 1) continue;
		if (ready(k)) {		/* the originals have done their work */
			for (int i = 0; i < 6 && k->step[i].to; i++) { int made = 0; for (int j = 0; j < i; j++) made |= !strcmp(k->step[j].to, k->step[i].from); if (!made) unlink(in_pack(k, k->step[i].from, "")); }
			continue;
		}
		for (int i = 0; i < 6 && k->step[i].to; i++) {
			if (there(k, k->step[i].to)) continue;
			if (!there(k, k->step[i].from)) break;		/* still being downloaded, or not wanted */
			char *from = in_pack(k, k->step[i].from, ""), *to = in_pack(k, k->step[i].to, ".new");
			const char *tool = getenv("VIBEOS_NPU_CONVERTER") ?: CONVERTER, *tables = getenv("VIBEOS_NPU_TABLES") ?: TABLES;
			if (!(converter = fork())) { prctl(PR_SET_PDEATHSIG, SIGKILL); if (nice(5)) { } execl(tool, tool, tables, k->step[i].what, from, to, NULL); _exit(127); }
			converting = k; convert_step = i;
			convert_fd = syscall(SYS_pidfd_open, converter, 0);
			watch(convert_fd, EPOLLIN, CONVERT);
			fprintf(stderr, "%s: making %s\n", k->id, k->step[i].to);
			return;
		}
	}
}
static void converted(void)
{
	int status = 1; const char *to = converting->step[convert_step].to;
	waitpid(converter, &status, 0); close(convert_fd); converter = 0;
	if (status || rename(in_pack(converting, to, ".new"), in_pack(converting, to, ""))) {
		fprintf(stderr, "%s: %s could not be made (%x)\n", converting->id, to, status);
		unlink(in_pack(converting, to, ".new"));
		failed |= 1u << (converting - engine_here->packs);
	}
	converting = NULL;
	convert();
}
static void models(struct conn *c, int again)	/* again: what failed is tried once more */
{
	static char b[4096]; int n = snprintf(b, sizeof b, "{\"object\":\"list\",\"chip\":\"%s\",\"data\":[", engine_here->name);
	if (again) failed = 0;
	convert();		/* whoever asks may have downloaded one a moment ago */
	for (const struct engine_pack *k = engine_here->packs; k->id; k++) {
		int steps = 0; while (steps < 6 && k->step[steps].to) steps++;
		n += snprintf(b + n, sizeof b - n, "%s{\"id\":\"%s\",\"object\":\"model\",\"owned_by\":\"phone\",\"kind\":\"%s\",\"state\":\"%s\"", k == engine_here->packs ? "" : ",", k->id, k->kind,
			      ready(k) ? "ready" : k == converting ? "preparing" : failed >> (k - engine_here->packs) & 1 ? "failed" : there(k, k->step[0].from) || there(k, k->step[0].to) ? "waiting" : "absent");
		if (k == converting) n += snprintf(b + n, sizeof b - n, ",\"step\":%d,\"steps\":%d", convert_step + 1, steps);
		n += snprintf(b + n, sizeof b - n, "}");
	}
	snprintf(b + n, sizeof b - n, "]}\n");
	whole(c, "200 OK", b);
}

/* ---- does the model know what it has just said?  Behind an answer its inside tells, behind five of its layers: a line through the 10,240 numbers, learnt from
 * questions with known answers (../test/truth/).  Before the answer it does not tell */
static float truth[E_MIND + 1]; static int truth_there;		/* the line, and where it is crossed */
static void truth_read(void)
{
	char n[512]; snprintf(n, sizeof n, "%s/truth.f32", getenv("VIBEOS_NPU_TABLES") ?: TABLES);
	const int f = open(n, O_RDONLY | O_CLOEXEC); if (f < 0) return;
	truth_there = read(f, truth, sizeof truth) == sizeof truth; close(f);
}
static float truth_of(const int32_t *m)		/* 0 to 1 */
{
	double all = truth[E_MIND];
	for (int l = 0; l < 5; l++, m += E_MIND / 5) {
		double size = 0, sum = 0; const float *t = truth + l * (E_MIND / 5);
		for (int i = 0; i < E_MIND / 5; i++) size += (double)m[i] * m[i], sum += (double)m[i] * t[i];
		if (size > 0) all += sum / sqrt(size);
	}
	return 1 / (1 + exp(-all));
}
enum { SURE = 50 };		/* of a hundred */

static int asks(const struct conn *c, const char *path) { const char *p = strstr(c->in, path); return p && (path[strlen(path) - 1] == '/' || strchr(" ?", p[strlen(path)])); }

/* ---- a chat: the picture is looked at, the beginning that every request shares is read (or comes from its file), then words are written */
static struct prompt prompt; static struct { const void *tok; const int32_t *order; } vocabulary[2];
static struct chat {
	enum { LOOKING, READING, WRITING, AGAIN, LOADING, KEEPING, ALONE, LEARNING, ASIDE, RESTING, GUESSING } doing;
	int order;		/* asked on its own, the newest question is an order, and it leans on what was said before */
	int peek;		/* only the first word is looked at, unless it begins an action */
	float lead;		/* by how much it was one */
	int hush;		/* 1: it thinks aloud without being asked to; 2: stopped once */ const char *body; uint64_t picture; int have, upto, model, max, n, shown, len, sent, calls; char said[SAID]; double began, first; } chat;
static const char *state_of(const char *text, int n)		/* the file that keeps what the engine knows after this text */
{
	static char p[2][256]; static int i; const uint64_t h = hash(text, n);
	i ^= 1;
	snprintf(p[i], sizeof p[i], "%s/%016llx.%d.%s", cache, (unsigned long long)h, chat.model, engine_here->state);
	return p[i];
}
static const char *state_name(int upto) { return state_of(prompt.text, upto); }
static char place[200];		/* what the engine knows before the newest question, while that is looked at on its own: in memory, gone when we are */
static struct { int len, model; uint64_t text; } placed;	/* after which text */
static void states_clean(void)		/* they are large, and yesterday's date is never asked for again: the newest few stay */
{
	struct { char n[64]; time_t t; } f[STATES]; int k = 0; char p[512]; DIR *d = opendir(cache); struct stat st;
	if (!d) return;
	for (struct dirent *e; (e = readdir(d));) {
		if (*e->d_name == '.' || strlen(e->d_name) >= sizeof f[0].n || (snprintf(p, sizeof p, "%s/%s", cache, e->d_name), stat(p, &st))) continue;
		int old = k; if (k < STATES) k++; else { old = 0; for (int i = 1; i < STATES; i++) if (f[i].t < f[old].t) old = i; if (st.st_mtime <= f[old].t) { unlink(p); continue; } char q[512]; snprintf(q, sizeof q, "%s/%s", cache, f[old].n); unlink(q); }
		strcpy(f[old].n, e->d_name); f[old].t = st.st_mtime;
	}
	closedir(d);
}
static int encode_text(const char *t, int n, int max) { return tok_encode(vocabulary[chat.model].tok, t, n, 1, sh->tokens, max); }
static int encode(int from, int to, int max)
{
	const char k = prompt.text[to]; prompt.text[to] = 0;
	const int n = encode_text(prompt.text + from, to - from, max);
	prompt.text[to] = k;
	return n;
}
static void chat_read(int from, int to)		/* text[from..to) after the kept text[0..from) */
{
	chat.doing = READING; chat.upto = to; sh->model = chat.model; sh->on = 0;
	snprintf(sh->from, sizeof sh->from, "%s", from ? state_name(from) : "");
	snprintf(sh->keep, sizeof sh->keep, "%s", state_name(to));
	sh->n = encode(from, to, E_CTX - 1024);
	fprintf(stderr, "a new beginning: %d tokens to read\n", sh->n);
	engine_do(chats, JOB_READ);
}
static int no_latin(int32_t *to, int act)	/* for an answer in Russian: names in it are written in Russian letters, or the voice stumbles over them.  And no action */
{
	static uint32_t bits[E_VOCABULARY / 32]; static int made; int n;
	_Static_assert(E_VOCABULARY / 32 <= E_RULES, "it takes the rules' place");
	if (!made) for (int t = !(made = 1); t < E_VOCABULARY; t++) {
		const char *w = tok_text(vocabulary[MODEL_WORDS].tok, vocabulary[MODEL_WORDS].order, t, &n);
		if (!n) bits[t >> 5] |= 1u << (t & 31);		/* there is no such word */
		for (int i = 0; i < n && *w != '<'; i++) if ((w[i] | 32) >= 'a' && (w[i] | 32) <= 'z') { bits[t >> 5] |= 1u << (t & 31); break; }
	}
	bits[act >> 5] |= 1u << (act & 31);
	memcpy(to, bits, sizeof bits);
	return 1;
}
static int capital(const char *w, int n) { return (*w >= 'A' && *w <= 'Z') || (n > 1 && (w[0] & 0xff) == 0xd0 && (w[1] & 0xff) >= 0x90 && (w[1] & 0xff) <= 0xaf) || (n > 1 && (w[0] & 0xff) == 0xc3 && (w[1] & 0xff) <= 0x9e); }
static void guess_tables(int32_t *to)		/* which words may begin an answer (a space, then a capital letter or a figure), end one, and are a single letter */
{
	enum { W = E_VOCABULARY / 32 }; static uint32_t t[3][W]; static int made; int n;
	_Static_assert(3 * W <= E_CTX + E_RULES - 2048, "they stand behind the question");
	if (!made) for (int k = !(made = 1); k < E_VOCABULARY; k++) {
		const char *w = tok_text(vocabulary[MODEL_WORDS].tok, vocabulary[MODEL_WORDS].order, k, &n); int end = 0;
		for (int i = 0; i < n; i++) end |= strchr(".?!\n(;", w[i]) && w[i];
		if (n > 1 && *w == ' ' && !end && (capital(w + 1, n - 1) || (w[1] >= '0' && w[1] <= '9'))) t[0][k >> 5] |= 1u << (k & 31);
		if (end || (n && *w == '<')) t[1][k >> 5] |= 1u << (k & 31);
		if (n && n < 3 && (w[n - 1] >= 'A' && w[n - 1] <= 'Z') && (n == 1 || *w == ' ')) t[2][k >> 5] |= 1u << (k & 31);
	}
	memcpy(to, t, sizeof t);
}
static int goes_on(int upto)	/* does text[0..upto) begin with what stands in the chip? */
{
	return live.len && live.len < upto && live.model == chat.model && live.picture == chat.picture && !memcmp(live.text, prompt.text, live.len);
}
static void now_live(int upto) { live.model = chat.model; live.picture = chat.picture; live.len = upto; memcpy(live.text, prompt.text, upto); }
static int placed_in(int upto) { return placed.len && placed.len < upto && placed.model == chat.model && !chat.picture && placed.text == hash(prompt.text, placed.len) ? placed.len : 0; }
static int room(void) { return E_CTX - chat.max - 1200; }
static void chat_write(int doing)
{
	const void *tok = vocabulary[chat.model].tok; int32_t *t = sh->tokens, act[4] = { 0 };
	const int start = placed_in(prompt.len); const char *from = start ? place : state_name(prompt.fixed);
	snprintf(sh->from, sizeof sh->from, "%s", from); utimensat(AT_FDCWD, from, NULL, 0);
	int n = chat.n = encode(prompt.fixed, prompt.len, room());
	sh->on = goes_on(prompt.len);
	if (sh->on || start) n = encode(sh->on ? live.len : start, prompt.len, room());
	now_live(prompt.len);
	sh->rows = 0;
	if (prompt.picture && !sh->on) {		/* the newest picture's mark becomes a row for each square */
		const int mark = tok_special(tok, "<|image|>"), rows = sh->down * sh->across / 4; int k = n - 1;
		while (k >= 0 && t[k] != mark) k--;
		if (k >= 0 && n + rows < room()) {
			memmove(t + k + rows, t + k + 1, 4 * (n - k - 1));
			for (int i = 0; i < rows; i++) t[k + i] = -1 - i;
			n += rows - 1; sh->rows = rows;
		}
	}
	tok_encode(tok, "<tool_call>", 11, 1, act, 4);
	chat.doing = doing; chat.shown = chat.len = chat.sent = chat.calls = 0; chat.first = 0; *chat.said = 0;
	sh->model = chat.model; sh->n = n; sh->max = chat.max + (prompt.thinks ? THOUGHT : 0); sh->end = tok_special(tok, "<|im_end|>");
	sh->act = prompt.tools ? act[0] : 0; sh->bar = doing == AGAIN || prompt.known ? 99 : chat.order ? E_ALWAYS : 1; sh->peek = chat.peek;
	sh->nrules = sh->lrules = sh->without = sh->minds = sh->stops = 0;
	if (prompt.known == 1) sh->without = no_latin(t + n, act[0]), sh->act = 0;
	else if (!prompt.known) sh->nrules = prompt_rules(&prompt, tok, t + n, E_RULES, &sh->lrules);
	const char *g = js_member(chat.body, "guesses");		/* EXPERIMENT */
	if (g) { chat.doing = GUESSING; sh->guesses = atoi(g); sh->max = 180; sh->act = sh->without = sh->nrules = sh->lrules = 0; guess_tables(t + n); engine_do(chats, JOB_GUESS); return; }
	engine_do(chats, JOB_WRITE);
}
static void short_job(int doing, const char *from, int n, int max)	/* a few words outside the conversation */
{
	chat.doing = doing; chat.shown = chat.len = 0; *chat.said = 0; live.len = 0;
	snprintf(sh->from, sizeof sh->from, "%s", from); utimensat(AT_FDCWD, from, NULL, 0);
	sh->model = chat.model; sh->n = n; sh->max = max; sh->end = tok_special(vocabulary[chat.model].tok, "<|im_end|>");
	sh->on = sh->act = sh->rows = sh->nrules = sh->lrules = sh->peek = sh->without = 0; sh->minds = sh->stops = doing == ASIDE;
	if (sh->stops) {		/* a line, or the end of a thought it never had, behind which it says the same again */
		uint32_t *bits = (uint32_t *)(sh->tokens + n); memset(bits, 0, E_VOCABULARY / 8);
		static int32_t line[64]; static int lines; int len;
		if (!lines) for (int k = 0; k < E_VOCABULARY && lines < 64; k++) { const char *w = tok_text(vocabulary[MODEL_WORDS].tok, vocabulary[MODEL_WORDS].order, k, &len); if (len && (memchr(w, '\n', len) || (len == 8 && !memcmp(w, "</think>", 8)))) line[lines++] = k; }
		for (int k = 0; k < lines; k++) bits[line[k] >> 5] |= 1u << (line[k] & 31);
	}
}
/* After a few questions the model forgets that it can act: an order that leads plain words by ten when asked alone is then answered with "done", or with
 * the action's name as text.  So what was said before is kept in memory, and the newest question stands on its own
 * first: when it is an order, it is carried out like that, unless it leans on what was said before ("call him") */
static void chat_alone(void)
{
	int32_t act[4] = { 0 }; const void *tok = vocabulary[chat.model].tok; tok_encode(tok, "<tool_call>", 11, 1, act, 4);
	chat.sent = chat.calls = 0; chat.first = 0;
	short_job(ALONE, state_name(prompt.fixed), encode(prompt.turn, prompt.len, room()), chat.max);
	sh->act = act[0]; sh->bar = 3; sh->peek = 1;		/* of Vibe's 91 test orders 90 lead by more, of 35 other questions 12, most of them orders with something missing */
	sh->nrules = prompt_rules(&prompt, tok, sh->tokens + sh->n, E_RULES, &sh->lrules);
	engine_do(chats, JOB_WRITE);
}
static void chat_keep(void)
{
	const int start = placed_in(prompt.turn + 1);
	if (start == prompt.turn) { chat_alone(); return; }		/* the same question once more */
	chat.doing = KEEPING;
	sh->model = chat.model; sh->on = goes_on(prompt.turn);
	snprintf(sh->from, sizeof sh->from, "%s", start ? place : state_name(prompt.fixed)); snprintf(sh->keep, sizeof sh->keep, "%s.new", place);
	sh->n = encode(sh->on ? live.len : start ? start : prompt.fixed, prompt.turn, room());
	engine_do(chats, JOB_READ);
}
/* the same right after an answer, while nobody waits: the next question begins a fifth of a second sooner */
static const char OVER[] = "<|im_end|>\n";
static void chat_rest(void)
{
	if (!live.len || !prompt.tools || !*place || live.picture || live.model != MODEL_WORDS || sh->written < 1 || sh->words[sh->written - 1] != sh->end || live.len + sizeof OVER > P_MAX) return;
	for (int i = 0; i < CONNS; i++) if (conns[i].at == WAITING && !asks(conns + i, "/v1/audio/")) return;
	chat.doing = RESTING; sh->model = live.model; sh->on = 1; snprintf(sh->keep, sizeof sh->keep, "%s.new", place);
	sh->n = encode_text(OVER, sizeof OVER - 1, 16);
	const int len = live.len; engine_do(chats, JOB_READ); live.len = len;		/* it reads on behind it */
}
static void chat_rested(void)	/* the engine is done and nobody waits for it */
{
	if (chat.doing != RESTING || !live.len) { live.len = 0; return; }
	chat.doing = LOOKING; memcpy(live.text + live.len, OVER, sizeof OVER - 1); live.len += sizeof OVER - 1; placed.len = 0;
	if (!rename(sh->keep, place)) placed.len = live.len, placed.model = live.model, placed.text = hash(live.text, live.len);
}
static void chat_aside(void)	/* the question in English and its answer, a few words */
{
	static char t[1024]; const int all = strlen(prompt_aside); const char *from = state_of(prompt_aside, all);
	if (access(from, R_OK) && chat.doing != LEARNING) {
		chat.doing = LEARNING; sh->model = chat.model; sh->on = 0; *sh->from = 0; snprintf(sh->keep, sizeof sh->keep, "%s", from); sh->n = encode_text(prompt_aside, all, E_CTX - 1024);
		engine_do(chats, JOB_READ); return;
	}
	short_job(ASIDE, from, encode_text(t, prompt_aside_ask(&prompt, t, sizeof t), 512), 60);
	engine_do(chats, JOB_WRITE);
}
static void chat_talk(void) { chat.peek = 0; if (prompt.ask) chat_aside(); else chat_write(WRITING); }		/* it is no order */
static void chat_turn(void)	/* everything before the questions is read: how is the newest one gone about? */
{
	/* a long conversation loses its oldest questions, eight messages at a time: so it stays the same for the next few */
	for (int skip = 8; encode(prompt.fixed, prompt.len, room()) >= room() && skip < 400; skip += 8) prompt_build(&prompt, chat.body, has("lfm3-vl"), skip);
	if (js_member(chat.body, "aside")) { chat_aside(); return; }		/* EXPERIMENT */
	if (getenv("NOALONE")) { if (prompt.turn > prompt.fixed && placed_in(prompt.turn + 1) != prompt.turn) chat_keep(); else chat_write(WRITING); return; }		/* EXPERIMENT */
	if (!prompt.asked || prompt.looked || chat.model != MODEL_WORDS || prompt.known || !(prompt.tools || prompt.ask)) chat_write(WRITING);
	else if (prompt.turn > prompt.fixed && *place) chat_keep();
	else if (!prompt.tools) chat_talk();
	else chat.peek = prompt.ask > 0, chat_write(WRITING);
}
static int have(int upto) { return chat.have == upto || !access(state_name(upto), R_OK); }	/* read just now, the engine has it even where the disk is full */
static void chat_go(void)	/* the state after everything that is the same for every question: kept in its file, or read now, in two parts */
{
	if (have(prompt.fixed)) {
		if (chat.max) { chat_turn(); return; }
		if (chat.doing != LEARNING && chat.model == MODEL_WORDS && prompt.russian && access(state_of(prompt_aside, strlen(prompt_aside)), R_OK)) { chat_aside(); return; }	/* while nobody waits */
		chat.doing = LOADING; sh->model = chat.model; snprintf(sh->from, sizeof sh->from, "%s", state_name(prompt.fixed));
		engine_do(chats, JOB_LOAD);
	}
	else if (prompt.tools_end && !have(prompt.tools_end)) chat_read(0, prompt.tools_end);
	else chat_read(prompt.tools_end, prompt.fixed);
}
static void chat_begin(struct conn *c)
{
	const char *m = js_member(c->body, "max_tokens"); char sum[96], d[160]; const int words = has("lfm3"), sees = engine_here->can >> JOB_LOOK & 1 && has("lfm3-vl");
	if (!words && !sees) { whole(c, "503 Service Unavailable", "{\"error\":{\"message\":\"The model is not on this phone yet.\",\"code\":\"absent\"}}\n"); return; }
	chat.began = now(); chat.hush = chat.order = chat.peek = 0; chat.doing = LOOKING; chat.body = c->body; chat.have = -1; chat.max = m ? atoi(m) : 400; if (chat.max < 0) chat.max = 0; if (chat.max > 1000) chat.max = 1000;	/* 0: only get ready for the question that comes next */
	prompt_build(&prompt, c->body, sees, 0);
	chat.model = prompt.picture || !words ? MODEL_SEES : MODEL_WORDS;
	if (!vocabulary[chat.model].tok && !engine_here->vocabulary(dir, chat.model, &vocabulary[chat.model].tok, &vocabulary[chat.model].order)) { whole(c, "500 Internal Server Error", "{\"error\":{\"message\":\"The model's file cannot be read.\"}}\n"); return; }
	put(c, "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n");
	if (prompt.asked && !prompt.picture && prompt_sum(sum)) { snprintf(d, sizeof d, "\"content\":\"%s\"", sum); event(c, d, "null"); event(c, "", "\"stop\""); put(c, "data: [DONE]\n\n"); end(c); return; }
	flush(c);
	chat.picture = prompt.picture ? hash(prompt.picture, js_over(prompt.picture) - prompt.picture) : 0;
	if (prompt.picture && chats->engine && seen == chat.picture) chat_go();		/* another question about it */
	else if (prompt.picture && picture_patches(prompt.picture, sh)) seen = chat.picture, chat.doing = LOOKING, engine_do(chats, JOB_LOOK);
	else chat.picture = 0, prompt.picture = NULL, chat_go();
}
static void chat_call(void *to, int i, const char *name, const char *args)
{
	static char d[1 << 18];
	snprintf(d, sizeof d, "\"tool_calls\":[{\"index\":%d,\"id\":\"call_%ld_%d\",\"type\":\"function\",\"function\":{\"name\":\"%s\",\"arguments\":\"%s\"}}]", i, (long)time(NULL), i, name, args);
	event(to, d, "null");
}
static void chat_words(int done)	/* new words since the last look: text goes out, an action waits until it is whole */
{
	static char esc[2 * SAID], d[2 * SAID + 32]; char *s = chat.said; int ended = 0, upto; const int new = __atomic_load_n(&sh->written, __ATOMIC_ACQUIRE);
	while (chat.shown < new) {
		int n; const char *w; const int t = sh->words[chat.shown++];
		if (!chat.first) chat.first = now();
		if (t == sh->end) { ended = 1; break; }
		w = tok_text(vocabulary[chat.model].tok, vocabulary[chat.model].order, t, &n);
		if (chat.len + n < SAID - 1) memcpy(s + chat.len, w, n), chat.len += n;
	}
	s[chat.len] = 0;
	if (chat.doing == ASIDE) return;
	if ((chat.doing == ALONE || chat.peek) && !done) return;
	if (prompt.thinks && !strstr(s, "</think>")) { if (!done) return; *s = chat.len = 0; }
	if (!chat.sent) for (char *z; (z = strstr(s, "</think>"));) chat.len -= z + 8 - s, memmove(s, z + 8, chat.len + 1);
	if (!chat.hush && !prompt.thinks && !strncmp(s, "<think>", 7)) chat.hush = 1, chats->sh->stop = 1;
	if (!chat.sent && chat.len && !strncmp(s, "<think>", chat.len < 7 ? chat.len : 7)) { if (!done) return; *s = chat.len = 0; }
	char *action = strstr(s, "<tool_call>"), *more = strstr(s, "</think>"), *open;
	upto = action ? action - s : chat.len;
	if (more && more - s < upto) upto = more - s > chat.sent ? more - s : chat.sent;		/* what comes behind it says the same again */
	if (!action && !done && !ended && (open = strrchr(s + chat.sent, '<')) && (!strncmp(open, "<tool_call>", strlen(open)) || !strncmp(open, "</think>", strlen(open)))) upto = open - s;
	while (!done && upto > chat.sent && (s[upto] & 0xc0) == 0x80) upto--;
	if (upto > chat.sent) { js_quoted(s + chat.sent, upto - chat.sent, esc, sizeof esc); snprintf(d, sizeof d, "\"content\":\"%s\"", esc); event(chats->busy, d, "null"); chat.sent = upto; }
	if (!done) { flush(chats->busy); return; }
	if (action) chat.calls = prompt_called(&prompt, action, chat_call, chats->busy);
	event(chats->busy, "", chat.calls ? "\"tool_calls\"" : chat.shown >= sh->max ? "\"length\"" : "\"stop\"");
	put(chats->busy, "data: {\"id\":\"npu\",\"object\":\"chat.completion.chunk\",\"model\":\"lfm3\",\"choices\":[],\"usage\":{\"prompt_tokens\":%d,\"completion_tokens\":%d,\"total_tokens\":%d}}\n\ndata: [DONE]\n\n", chat.n, chat.shown, chat.n + chat.shown);
	fprintf(stderr, "%d of %d tokens read, first word after %.2f s, %d written in %d passes, %.2f s in all%s, lead %.2f\n", sh->n, chat.n, chat.first - chat.began, chat.shown, sh->passes, now() - chat.began, chat.calls ? ", an action" : "", sh->lead);
	end(chats->busy);
}
static void aside_done(void)	/* the short answer in English is there: is it true? */
{
	char *z = strstr(chat.said, "</think>"); if (z) *z = 0, chat.len = z - chat.said;
	const int whole_ = sh->written > 1 && sh->written < sh->max; const float p = truth_there && whole_ ? truth_of(sh->mind[1]) : 1;
	fprintf(stderr, "it is %.0f %% sure\n", 100 * p);
	if (js_member(chat.body, "aside")) {		/* EXPERIMENT */
		char esc[4096], d[4200]; js_quoted(chat.said, chat.len, esc, sizeof esc); snprintf(d, sizeof d, "\"content\":\"%.0f %s\"", 100 * p, esc);
		event(chats->busy, d, "null"); put(chats->busy, "data: [DONE]\n\n"); end(chats->busy); return;
	}
	if (100 * p >= SURE) prompt_note(&prompt, chat.said);
	else if (prompt_looks(&prompt)) {		/* what it does not know it looks up */
		char q[2 * sizeof prompt.question], args[sizeof q + 32], esc[2 * sizeof args];
		js_quoted(prompt.question, strlen(prompt.question), q, sizeof q); snprintf(args, sizeof args, "{\"query\": \"%s\"}", q); js_quoted(args, strlen(args), esc, sizeof esc);
		prompt_doubt(&prompt, 1); chat_call(chats->busy, 0, "web_search", esc); event(chats->busy, "", "\"tool_calls\""); put(chats->busy, "data: [DONE]\n\n"); end(chats->busy);
		return;
	}
	else prompt_doubt(&prompt, 0);
	chat_write(AGAIN);
}
static void mind_out(void)	/* VIBEOS_NPU_MIND=file: for whoever wants to learn what the model's inside says (../test/mind.py) */
{
	static int f = -2; const int32_t head[8] = { 0x646e696d, chat.doing, sh->written, (int32_t)(1000 * sh->lead), prompt.turn > prompt.fixed };
	if (f == -2) f = getenv("VIBEOS_NPU_MIND") ? open(getenv("VIBEOS_NPU_MIND"), O_CREAT | O_WRONLY | O_APPEND | O_CLOEXEC, 0600) : -1;
	if (f >= 0 && chats->did == JOB_WRITE && (write(f, head, sizeof head) != sizeof head || write(f, sh->mind, sizeof sh->mind) != sizeof sh->mind)) perror("mind");
}
static void guessed(void)
{
	static int f = -2; static char d[8192], esc[4096]; char t[1024]; int n;
	if (f == -2) f = getenv("VIBEOS_NPU_MIND") ? open(getenv("VIBEOS_NPU_MIND"), O_CREAT | O_WRONLY | O_APPEND | O_CLOEXEC, 0600) : -1;
	if (f >= 0 && write(f, sh->inside, sizeof sh->inside) != sizeof sh->inside) perror("mind");
	for (int k = 0; k < sh->guesses; k++) {
		int len = snprintf(t, sizeof t, "%.3f\t", sh->guess[k].lead);
		for (int i = 0; i < sh->guess[k].n; i++) { const char *w = tok_text(vocabulary[0].tok, vocabulary[0].order, sh->guess[k].token[i], &n); memcpy(t + len, w, n); len += n; }
		if (sh->guess[k].end >= 0) { const char *w = tok_text(vocabulary[0].tok, vocabulary[0].order, sh->guess[k].end, &n); t[len++] = '\t'; memcpy(t + len, w, n); len += n; }
		t[len++] = '\v'; js_quoted(t, len, esc, sizeof esc); snprintf(d, sizeof d, "\"content\":\"%s\"", esc); event(chats->busy, d, "null");
	}
	fprintf(stderr, "%d read, %d answers in %d passes, reading %.0f ms, writing %.0f ms\n", sh->n, sh->guesses, sh->passes, sh->read_ms, sh->write_ms);
	put(chats->busy, "data: [DONE]\n\n"); end(chats->busy);
}
static void chat_done(void)		/* the engine has done its part */
{
	if (chat.doing == GUESSING) { if (chats->busy) guessed(); return; }
	mind_out();
	if (chat.doing == WRITING || chat.doing == AGAIN) for (int i = 0, l; i + 1 < sh->written; i++) {	/* the newest word was never read */
		const char *w = tok_text(vocabulary[chat.model].tok, vocabulary[chat.model].order, sh->words[i], &l);
		if (live.len + l < P_MAX) memcpy(live.text + live.len, w, l), live.len += l;
	}
	if (chats->busy && (chat.doing == WRITING || chat.doing == AGAIN)) {
		chat_words(0);
		if (chats->busy && chat.peek && (sh->written < 1 || sh->words[0] != sh->act || prompt_doubtful(&prompt, chat.said, sh->lead))) { chat_talk(); return; }
		if (chats->busy && chat.hush == 1 && live.len + 16 < P_MAX) {		/* a thought can take up the whole answer: closed at once, and on from there */
			chat.hush = 2; memcpy(prompt.text, live.text, live.len); prompt.text[live.len] = 0; prompt.len = live.len; prompt.len += sprintf(prompt.text + prompt.len, "</think>");
			chat_write(chat.doing); return;
		}
	}
	switch (chat.doing) {
	case LOOKING: chat_go(); break;
	case READING: states_clean(); chat.have = chat.upto; chat_go(); break;
	case WRITING: if (chats->busy && !chat.sent && !prompt.thinks && prompt_doubtful(&prompt, chat.said, chat.order ? chat.lead : sh->lead)) { chat.order = 0; chat_write(AGAIN); break; }	/* fall through */
	case AGAIN: if (chats->busy) chat_words(1); if (!chats->busy) chat_rest(); break;
	case KEEPING:
		placed.len = 0; now_live(prompt.turn);
		if (rename(sh->keep, place)) { chat_write(WRITING); break; }		/* no room for it */
		placed.len = prompt.turn; placed.model = chat.model; placed.text = hash(prompt.text, prompt.turn);
		if (getenv("NOALONE")) { live.len = 0; chat_write(WRITING); }		/* EXPERIMENT */
		else if (prompt.tools) chat_alone(); else chat_talk();
		break;
	case ALONE: {
		chat_words(0);
		const int act = sh->written > 0 && sh->words[0] == sh->act && !prompt_doubtful(&prompt, chat.said, sh->lead);
		fprintf(stderr, "on its own %s, lead %.2f, after %.2f s\n", act ? "an order" : "no order", sh->lead, now() - chat.began);
		chat.lead = sh->lead;
		if (act && !prompt.leans) { chat_words(1); break; }
		chat.order = act;
		if (act) chat_write(WRITING); else chat_talk();
		break; }
	case LEARNING: states_clean(); if (chat.max) chat_aside(); else chat_go(); break;
	case ASIDE:
		chat_words(0); fprintf(stderr, "by way of English after %.2f s, %d tokens read, %d written in %d passes\n", now() - chat.began, sh->n, sh->written, sh->passes);
		aside_done();
		break;
	case RESTING: case GUESSING: break;		/* chat_rested(), guessed() */
	case LOADING: event(chats->busy, "", "\"stop\""); put(chats->busy, "data: [DONE]\n\n"); end(chats->busy); break;
	}
}

/* ---- hearing */
static void hear_begin(struct conn *c)		/* the body: 16-bit samples, the low byte first, one channel, 16 kHz */
{
	if (!(engine_here->can >> JOB_HEAR & 1) || !kind_ready("hearing")) { whole(c, "503 Service Unavailable", "{\"error\":{\"message\":\"The model is not on this phone yet.\",\"code\":\"absent\"}}\n"); return; }
	ear->n = c->nbody / 2;
	if (ear->n > E_SOUND) { whole(c, "413 Content Too Large", "{\"error\":{\"message\":\"One minute at most.\"}}\n"); return; }
	memcpy(ear->sound, c->body, 2 * ear->n);
	const char *l = strstr(c->in, "language="); *ear->language = 0;
	if (l) sscanf(l + 9, "%7[a-z]", ear->language);
	ear->quick = strstr(c->in, "&quick") || strstr(c->in, "?quick");
	engine_do(speech, JOB_HEAR);
}
static void hear_done(void)
{
	static char said[2 * E_TEXT + 32]; const int n = snprintf(said, sizeof said, "{\"text\":\"");
	const int m = js_quoted(ear->text, strlen(ear->text), said + n, sizeof said - n - 8);
	(void)m; strcat(said, "\"}\n");
	whole(speech->busy, "200 OK", said);
}

/* ---- speaking: {"voice": "ru", "speaker": 0, "speed": 1, "pitch": 0, "tokens": [...], "stress": [...]} -> 16-bit samples as they are made, until the end */
static int said_;		/* samples passed on */
static int numbers(const char *list, int max, void (*set)(int i, int v)) { int n = 0; for (const char *v = js_item(list); v; v = js_next(v)) { if (n == max) return -1; set(n++, atoi(v)); } return n; }
static void set_token(int i, int v) { ear->tokens[i] = v; }
static void set_stress(int i, int v) { ear->stress[i] = v < 0 || v > 2 ? 255 : v; }
static float number(const char *o, const char *key, float or) { const char *v = js_member(o, key); return v ? strtof(v, NULL) : or; }
static void say_begin(struct conn *c)
{
	char voice[16], id[40]; js_text(js_member(c->body, "voice"), voice, sizeof voice); snprintf(id, sizeof id, "tiny-voca-%s", voice);
	if (!(engine_here->can >> JOB_SAY & 1) || !has(id)) { whole(c, "503 Service Unavailable", "{\"error\":{\"message\":\"The voice is not on this phone yet.\",\"code\":\"absent\"}}\n"); return; }
	const int n = numbers(js_member(c->body, "tokens"), E_SAY, set_token), m = numbers(js_member(c->body, "stress"), E_SAY, set_stress);
	if (n < 0 || m < 0) { whole(c, "413 Content Too Large", "{\"error\":{\"message\":\"Too much for one breath.\"}}\n"); return; }
	if (!n || n != m) { whole(c, "400 Bad Request", "{\"error\":{\"message\":\"Every token needs its stress.\"}}\n"); return; }
	snprintf(ear->voice, sizeof ear->voice, "%s", id); ear->n = n; ear->speaker = number(c->body, "speaker", 0); ear->pitch = number(c->body, "pitch", 0);
	ear->speed = number(c->body, "speed", 1); if (!(ear->speed >= .25f)) ear->speed = .25f; if (ear->speed > 4) ear->speed = 4;
	said_ = 0;
	engine_do(speech, JOB_SAY);
}
static void say_sound(int done)
{
	struct conn *c = speech->busy;
	const int n = __atomic_load_n(&ear->written, __ATOMIC_ACQUIRE);
	if (done && !n) { whole(c, ear->rate ? "400 Bad Request" : "413 Content Too Large", ear->rate ? "{\"error\":{\"message\":\"Not this voice's tokens.\"}}\n" : "{\"error\":{\"message\":\"Too much for one breath.\"}}\n"); return; }
	if (n > said_) {
		if (!said_) put(c, "HTTP/1.1 200 OK\r\nContent-Type: audio/L16;rate=%d;channels=1\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n", ear->rate);
		if (c->sent == c->outlen) c->sent = c->outlen = 0;
		memcpy(c->out + c->outlen, ear->sound + said_, 2 * (n - said_)); c->outlen += 2 * (n - said_); said_ = n;
	}
	if (done) end(c); else flush(c);
}

/* ---- requests */
static struct lane *lane_of(const struct conn *c) { return asks(c, "/v1/audio/") ? speech : chats; }
static void begin(struct conn *c)
{
	lane_of(c)->busy = c; c->at = SERVED;
	if (!strncmp(c->in, "POST ", 5) && asks(c, "/v1/chat/completions")) chat_begin(c);
	else if (!strncmp(c->in, "POST ", 5) && asks(c, "/v1/audio/transcriptions")) hear_begin(c);
	else if (!strncmp(c->in, "POST ", 5) && asks(c, "/v1/audio/speech")) say_begin(c);
	else whole(c, "404 Not Found", "{\"error\":{\"message\":\"There is nothing here.\"}}\n");
}
static void next_one(void)	/* in each lane the one that waits longest */
{
	for (struct lane *l = lanes; l < lanes + 2; l++) while (!l->busy && !(l->sh && doing(l))) {
		struct conn *c = NULL;
		for (int i = 0; i < CONNS; i++) if (conns[i].at == WAITING && lane_of(conns + i) == l && (!c || (int)(conns[i].turn - c->turn) < 0)) c = conns + i;
		if (!c) break;
		begin(c);
	}
}
static void readable(struct conn *c)
{
	for (;;) {
		const ssize_t r = recv(c->fd, c->in + c->len, IN - 1 - c->len, 0);
		if (r > 0) { c->len += r; continue; }
		if (r < 0 && errno == EAGAIN) break;
		drop(c); return;
	}
	if (c->at != COMING) return;
	c->in[c->len] = 0;
	char *h = memmem(c->in, c->len, "\r\n\r\n", 4), *l = strcasestr(c->in, "\r\ncontent-length:"); const int n = h && l && l < h ? atoi(l + 17) : 0;
	if (!h) return;
	if (n < 0 || n > IN - 1 - (h + 4 - c->in)) { whole(c, "413 Content Too Large", ""); return; }
	if (c->len < h + 4 - c->in + n) return;
	*strchrnul(c->in, '\r') = 0;		/* the request's line alone */
	if (!strncmp(c->in, "GET ", 4) && strstr(c->in, "/v1/models")) { models(c, strstr(c->in, "?again") != NULL); return; }	/* needs no engine and never waits */
	c->body = h + 4; c->nbody = n; c->at = WAITING; c->turn = turns++;
	next_one();
}
static void accept_all(int door)
{
	for (int s; (s = accept4(door, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC)) >= 0;) {
		int k = 0; while (k < CONNS && conns[k].at) k++;
		if (k == CONNS) { close(s); continue; }
		struct conn *c = conns + k;
		c->at = COMING; c->fd = s; c->len = c->sent = c->outlen = 0; c->born = ++births ? births : ++births;
		watch(s, EPOLLIN | EPOLLOUT | EPOLLRDHUP | EPOLLET, k + (uint64_t)SLOTS * c->born);
	}
}
static void engine_ended(struct lane *l)
{
	int status; struct conn *c = l->busy;
	waitpid(l->engine, &status, 0); close(l->fd);
	fprintf(stderr, "the engine has ended (%x)\n", status);
	l->engine = 0; l->sh->job = JOB_NONE; if (l == chats) model_now = -1, live.len = 0, seen = 0;
	if (!c) return;
	if (l->did <= JOB_LOOK) put(c, "data: {\"error\":{\"message\":\"The phone's %s gave up.\",\"code\":\"engine\"}}\n\n", engine_here->name), end(c);
	else if (l->sh->written) drop(c);		/* in the middle of a sentence: a broken connection says so */
	else whole(c, "500 Internal Server Error", "{\"error\":{\"message\":\"The phone's chip gave up.\",\"code\":\"engine\"}}\n");
}
static int door_open(void)	/* systemd's, or our own when started by hand */
{
	struct sockaddr_un a = { .sun_family = AF_UNIX }; int s;
	if (getenv("LISTEN_FDS")) { fcntl(3, F_SETFL, O_NONBLOCK); fcntl(3, F_SETFD, FD_CLOEXEC); return 3; }
	snprintf(a.sun_path, sizeof a.sun_path, "%s/vibeos-npu", getenv("XDG_RUNTIME_DIR") ?: "/tmp"); mkdir(a.sun_path, 0700);
	strncat(a.sun_path, "/api", sizeof a.sun_path - strlen(a.sun_path) - 1); unlink(a.sun_path);
	s = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (bind(s, (void *)&a, sizeof a) || listen(s, 8)) { perror(a.sun_path); exit(1); }
	return s;
}

int main(void)
{
	const char *home = getenv("HOME") ?: "/", *data = getenv("XDG_DATA_HOME"), *c_ = getenv("XDG_CACHE_HOME");
	if (getenv("VIBEOS_NPU_MODELS")) snprintf(dir, sizeof dir, "%s", getenv("VIBEOS_NPU_MODELS"));
	else snprintf(dir, sizeof dir, "%s%s/vibeos-dictate/npu", data && *data ? data : home, data && *data ? "" : "/.local/share");
	snprintf(cache, sizeof cache, "%s%s/vibeos-npu", c_ && *c_ ? c_ : home, c_ && *c_ ? "" : "/.cache");
	mkdir(cache, 0700);
	if (getenv("XDG_RUNTIME_DIR")) snprintf(place, sizeof place, "%s/vibeos-npu/place", getenv("XDG_RUNTIME_DIR")), unlink(place);
	if (getenv("VIBEOS_NPU_REST")) rest = atoi(getenv("VIBEOS_NPU_REST"));
	signal(SIGPIPE, SIG_IGN); truth_read();
	for (size_t i = 0; i < sizeof engines / sizeof *engines && !engine_here; i++) if (engines[i]->here()) engine_here = engines[i];
	if (!engine_here) {		/* someone asks nevertheless: an answer, so that nobody waits */
		static const struct engine_pack none[] = { { 0 } }; static const struct engine nothing = { .name = "", .packs = none };
		engine_here = &nothing;
	}
	if (engine_here->lanes < 2) speech = chats;
	const int door = door_open();
	ep = epoll_create1(EPOLL_CLOEXEC);
	for (int i = 0; i < 2 && (!i || speech != chats); i++) {
		lanes[i].sh = mmap(NULL, sizeof *sh, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0); if (lanes[i].sh == MAP_FAILED) { perror("memory"); return 1; }
		lanes[i].bell = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC); watch(lanes[i].bell, EPOLLIN | EPOLLET, BELL + i);
	}
	sh = chats->sh; ear = speech->sh;
	watch(door, EPOLLIN, DOOR);
	convert();
	for (struct epoll_event e[16];;) {
		const int quiet = !chats->busy && !doing(chats) && !speech->busy && !doing(speech), back = quiet && model_now == MODEL_SEES && has("lfm3");	/* the model that sees goes when nobody asks for 20 seconds */
		const int n = epoll_wait(ep, e, 16, !quiet || converter ? -1 : back ? SWAP_BACK : rest * 1000);
		if (!n && back) { sh->model = MODEL_WORDS; *sh->from = 0; engine_do(chats, JOB_LOAD); continue; }
		if (!n) { unlink(place); return 0; }		/* systemd keeps the door */
		for (int i = 0; i < n; i++) {
			const uint64_t w = e[i].data.u64; uint64_t x;
			if (w == BELL || w == BELL + 1) {
				struct lane *l = lanes + (w - BELL);
				if (read(l->bell, &x, 8) != 8) continue;
				const int job = doing(l);
				if (l->busy && job == JOB_WRITE) chat_words(0);
				else if (l->busy && job == JOB_SAY) say_sound(0);
				else if (!job) {
					if (!l->busy) { if (l->did <= JOB_LOOK) chat_rested(); }
					else if (l->did == JOB_HEAR) hear_done(); else if (l->did == JOB_SAY) say_sound(1); else chat_done();
					next_one();
				}
			} else if (w == DOOR) accept_all(door);
			else if (w == ENGINE || w == ENGINE + 1) engine_ended(lanes + (w - ENGINE)), next_one();
			else if (w == CONVERT) converted();
			else if (w >= SLOTS && conns[w % SLOTS].at && conns[w % SLOTS].born == w / SLOTS) {
				struct conn *c = conns + w % SLOTS;
				if (e[i].events & (EPOLLRDHUP | EPOLLHUP | EPOLLERR)) { drop(c); continue; }
				if (e[i].events & EPOLLIN) readable(c);
				if (c->at && c->outlen) flush(c);
			}
		}
	}
}
