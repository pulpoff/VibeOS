/* SPDX-License-Identifier: GPL-3.0-or-later */
/* engine.c: the compute DSP of the POCO X3 NFC behind the server.  The calls block, so each of the two vector units has a process that makes them:
 * started once, since the DSP keeps a thread for every process that ever called it. */
#define _GNU_SOURCE
#include "../server/engine.h"
#include "../engine/llm.h"
#include "../engine/draft.h"
#include "../engine/tok.h"
#include "../engine/eye.h"
#include "../speech/quiet.h"
#include "rpc.h"
#include "ring.h"
#include <poll.h>
#include <sys/eventfd.h>

#ifndef SHELL
#define SHELL "/usr/share/qcom/sm7150/Xiaomi/surya/dsp/cdsp/fastrpc_shell_unsigned_3"
#endif
#ifndef PROGRAMS
#define PROGRAMS "/usr/lib/vibeos-npu/dsp"
#endif
enum { UNITS = 2, KEEP = 64 << 20, WORK = (128 << 20) - 4096, STOP = 16000, PROPER = 16100 /* in a cache line of its own: the DSP writes it */, GUESSES = 7 };
_Static_assert((int)E_WORDS + 8 < (int)STOP && (int)E_ROWS * 4 == (int)EYE_MAX && (int)E_WIDTH == (int)H, "engine.h");

static const char *dir;
static struct shared *s;
static uint32_t module;

/* ---- the processes that make the calls */
struct team { int go[UNITS], done[UNITS]; };
static struct side { uint32_t par[UNITS][16]; int32_t result[UNITS]; uint64_t q[20], eye[6]; } *side;		/* between them and us */

static void team_start(struct team *t, void (*make)(int unit))
{
	const pid_t me = getpid();
	for (int u = 0; u < UNITS; u++) {
		t->go[u] = eventfd(0, EFD_CLOEXEC); t->done[u] = eventfd(0, EFD_CLOEXEC);
		if (fork()) continue;
		prctl(PR_SET_PDEATHSIG, SIGKILL);
		if (getppid() != me) _exit(1);
		for (uint64_t x; read(t->go[u], &x, 8) == 8;) { make(u); x = 1; if (write(t->done[u], &x, 8) != 8) break; }
		_exit(1);
	}
}
static void team_go(struct team *t)
{
	uint64_t x = 1;
	for (int u = 0; u < UNITS; u++) if (write(t->go[u], &x, 8) != 8) _exit(1);
}
static int team_wait(struct team *t, void (*look)(void))	/* `look` every 20 ms; 0: the DSP refused */
{
	struct pollfd p[UNITS]; uint64_t x; int left = UNITS, ok = 1;
	for (int u = 0; u < UNITS; u++) p[u] = (struct pollfd){ t->done[u], POLLIN, 0 };
	while (left) {
		int n = poll(p, UNITS, look ? 20 : -1);
		if (n < 0 && errno != EINTR) return 0;
		for (int u = 0; n > 0 && u < UNITS; u++) if (p[u].revents & POLLIN) {
			if (read(p[u].fd, &x, 8) != 8) return 0;
			p[u].fd = -1; left--;
			if (side->result[u]) { fprintf(stderr, "unit %d: the DSP refused: %x\n", u, side->result[u]); ok = 0; }
		}
		if (look) look();
	}
	return ok;
}

/* ---- the language models: two of one shape, they take turns in the same memory */
static const char *const NAMES[2] = { "lfm3/lfm3", "lfm3-vl/vl" };
static struct dma piece[PIECES], work, answer, signs, draft_, draft2, room, seen;
static int np, now_in = -1, npad; static uint32_t cuts[PIECES + 1], dcut; static size_t nsigns, ndraft;
static struct ring ring; static struct team readers; static char kept[256];

int llm_cut(const struct file_head *h, uint32_t from[PIECES + 1])
{
	int n = 0;
	for (int l = 0; l < L; l += 4) from[n++] = l ? h->layer[l].norm1 : 0;
	from[n++] = h->fnorm; from[n++] = h->head + (uint64_t)(h->panels / 2 & ~7u) * (128 * (1 + 2048 / 128 + 2048 / 8));
	from[n++] = h->lo; from[n] = h->tok;
	return n;
}
static int model_open(int m, const char *what, int flags)
{
	char p[512];
	snprintf(p, sizeof p, "%s/%s.%s", dir, NAMES[m], what);
	return open(p, O_RDONLY | O_CLOEXEC | flags);
}
static const struct file_head *model_map(int m)		/* its head, tables and words */
{
	static const struct file_head *h[2]; struct stat st; int f;
	if (h[m]) return h[m];
	if ((f = model_open(m, "bin", 0)) < 0) return NULL;
	void *p = fstat(f, &st) || st.st_size < 8192 ? MAP_FAILED : mmap(NULL, st.st_size, PROT_READ, MAP_SHARED, f, 0);
	close(f);
	return p == MAP_FAILED || memcmp(p, "LFM3Q4\0\1", 8) ? NULL : (h[m] = p);
}
static void read_words(int u)	/* a unit's call: unit 1 works with the addresses unit 0 brings */
{
	uint32_t *p = side->par[u]; struct fastrpc_invoke_args a[12 + PIECES] = { ARG(p, 64), ARG(s->tokens, 4 * (p[0] + p[11]) + p[15] / 8 + (p[14] >> 16 ? 3 * E_VOCABULARY / 8 : p[14] & 4 ? TABLES_ * E_VOCABULARY / 8 : p[14] & 8 ? 4 * (E_MIND / 5 + 1) : 0)), DMA(work, work.n) };
	int e = 3;
	if (u) { side->result[u] = rpc_call(module, SC(5, 2, 0), a); return; }
	for (int i = 0; i < np; i++) a[e++] = (struct fastrpc_invoke_args)DMA(piece[i], piece[i].n);
	a[e++] = (struct fastrpc_invoke_args)DMA(signs, signs.n);
	a[e++] = (struct fastrpc_invoke_args)DMA(draft_, draft_.n); a[e++] = (struct fastrpc_invoke_args)DMA(draft2, draft2.n); a[e++] = (struct fastrpc_invoke_args)DMA(room, room.n);
	if (p[12] >> 4) a[e++] = (struct fastrpc_invoke_args)DMA(seen, seen.n);
	a[e] = (struct fastrpc_invoke_args)DMA(answer, answer.n); a[e + 1] = (struct fastrpc_invoke_args)ARG(side->q, 160);
	side->result[u] = rpc_call(module, SC(3, e, 2), a);
}
static int ring_ready(void) { static int is; if (!is && !(is = ring_open(&ring))) perror("io_uring"); return is; }
static int words_open(void)	/* the program, and the memory, once, large enough for either model */
{
	const struct file_head *h = NULL; struct stat st; int f; size_t cut = 0;
	if (work.p) return 1;
	if (!module && !(module = rpc_module("llm"))) return 0;
	for (int m = 0; m < 2; m++) {
		const struct file_head *g = model_map(m); uint32_t c[PIECES + 1];
		if (!g) continue;
		if (h && memcmp(c, cuts, 4 * (llm_cut(g, c) + 1))) { fprintf(stderr, "the two models have different shapes\n"); return 0; }
		h = g; np = llm_cut(h, cuts); npad = tok_special((const char *)h + h->tok, "<|pad|>");
		if ((f = model_open(m, "sgn", 0)) < 0 || fstat(f, &st)) return 0;
		close(f); if (nsigns && nsigns != (size_t)st.st_size) return 0;
		nsigns = st.st_size;
		if ((f = model_open(m, "draft", 0)) < 0 || fstat(f, &st) || pread(f, &dcut, 4, 16 + 4 * 40) != 4) return 0;
		close(f); if (ndraft && (ndraft != (size_t)st.st_size || cut != dcut)) return 0;
		ndraft = st.st_size; cut = dcut;
	}
	if (!h || dcut >= ndraft) return 0;
	work = rpc_take(WORK); answer = rpc_take(65536 + 4 * E_GUESSES * E_MIND); seen = rpc_take(E_ROWS * E_WIDTH * 4);
	for (int i = 0; i < np; i++) piece[i] = rpc_take(cuts[i + 1] - cuts[i] + 4096);
	signs = rpc_take(nsigns + 32768 + 4096); draft_ = rpc_take(dcut + 4096); draft2 = rpc_take(ndraft - dcut + 4096); room = rpc_take(8 << 20);
	if (!ring_ready()) return 0;
	team_start(&readers, read_words);
	return 1;
}
static int bring(int m)
{
	double t = now(); int ok = 1, f;
	if (!words_open()) return 0;
	if (now_in == m) return 1;
	now_in = -1; *kept = 0;
	if (!model_map(m) || (f = model_open(m, "bin", O_DIRECT)) < 0) return 0;
	for (int k = 0; k < np && ok; k++) ok = ring_read(&ring, f, cuts[k], cuts[k + 1] - cuts[k], piece[k].p);
	close(f);
	if (!ok || (f = model_open(m, "sgn", O_DIRECT)) < 0) return 0;
	ok = ring_read(&ring, f, 0, nsigns, signs.p); close(f);
	if (!ok || (f = model_open(m, "draft", O_DIRECT)) < 0) return 0;
	ok = ring_read(&ring, f, 0, dcut, draft_.p) && ring_read(&ring, f, dcut, ndraft - dcut, draft2.p); close(f);
	if (ok) now_in = m;
	fprintf(stderr, "%s in %.2f s\n", NAMES[m], now() - t);
	return ok;
}
/* the text read so far: behind the work memory, and in a file */
static int state_read(const char *name)
{
	int32_t h[2]; int f, ok = 0;
	if (!strcmp(kept, name)) return 1;
	if ((f = open(name, O_RDONLY | O_CLOEXEC)) < 0) return 0;
	*kept = 0;
	if (read(f, h, 8) == 8 && h[0] > 0 && h[0] < WORK - KEEP) {
		ssize_t r, g = 0;
		while (g < h[0] && (r = read(f, (char *)work.p + KEEP + g, h[0] - g)) > 0) g += r;
		ok = g == h[0];
	}
	close(f);
	if (ok) snprintf(kept, sizeof kept, "%s", name);
	return ok;
}
static void state_write(const char *name, int size)
{
	char t[300]; int32_t h[2] = { size, 0 };
	snprintf(kept, sizeof kept, "%s", name); snprintf(t, sizeof t, "%s.new", name);
	int f = open(t, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0600);
	if (f < 0) return;
	const int ok = write(f, h, 8) == 8 && write(f, (char *)work.p + KEEP, size) == size;
	if (close(f) || !ok || rename(t, name)) unlink(t);
}
static void pass_words(void)	/* from the DSP's memory to the server, and its stop sign the other way */
{
	volatile int32_t *o = answer.p; int n = s->written;
	if (s->stop) o[STOP] = 1;
	while (n < s->max && o[n + 1] >= 0) s->words[n] = o[n + 1], n++;
	if (n == s->written) return;
	__atomic_store_n(&s->written, n, __ATOMIC_RELEASE);
	engine_ring(s);
}
static int words(int writes)
{
	volatile int32_t *o; const int on = s->on, load = !on && *s->from;
	if (!bring(s->model) || (load && !state_read(s->from))) return 0;
	o = answer.p; memset(answer.p, 0xff, 4 * (s->max + 4)); o[STOP] = o[PROPER] = 0;
	for (int u = 0; u < UNITS; u++) {
		uint32_t *p = side->par[u];
		p[0] = s->n; p[1] = writes ? s->max : 1; p[2] = s->end; p[3] = E_CTX; p[4] = on << 2 | !writes << 1 | load; p[5] = KEEP; p[6] = u; p[7] = UNITS;
		p[8] = (int)(100 * s->bar); p[9] = writes ? s->act : 0; p[10] = writes ? s->nrules : 0; p[11] = writes ? s->lrules : 0;
		p[14] = writes ? s->judge << 3 | (s->minds != 0) << 1 | (s->stops != 0) << 2 : 0; if (s->guesses) p[14] = s->guesses << 16; p[15] = writes && s->without ? E_VOCABULARY : 0;
		p[12] = 4 + (writes && s->rows ? 17 : 0); p[13] = npad | GUESSES << 24;
	}
	team_go(&readers);
	if (!team_wait(&readers, writes && !s->guesses ? pass_words : NULL)) return 0;
	s->read_ms = (side->q[2] - side->q[0]) / 1e3f;
	if (!writes && getenv("STAGES")) { fprintf(stderr, "STAGES %d tokens %.0f ms:", s->n, s->read_ms); for (int i = 0; i < 8; i++) fprintf(stderr, " %.1f", side->q[12 + i] / 1e6); fprintf(stderr, " M cycles\n"); }		/* EXPERIMENT */
	if (!writes) { if (o[0] <= 0) return 0; state_write(s->keep, o[0]); return 1; }
	if (s->guesses) {
		for (int k = 0; k < s->guesses; k++) { const volatile int32_t *g = o + 1 + k * 20; s->guess[k].lead = g[0] / 1000.f; s->guess[k].n = g[1]; s->guess[k].end = g[2]; for (int i = 0; i < E_GUESS; i++) s->guess[k].token[i] = g[3 + i]; }
		memcpy(s->inside, (char *)answer.p + 65536, sizeof s->inside);
		s->write_ms = (side->q[3] - side->q[2]) / 1e3f; s->passes = side->q[19];
		return 1;
	}
	if (s->minds) memcpy(s->mind, (char *)answer.p + 65536, sizeof s->mind), s->proper = o[PROPER] == 1;
	s->write_ms = (side->q[3] - side->q[2]) / 1e3f; s->passes = side->q[19]; s->lead = side->q[17] / 100.f - 100;
	return 1;
}

/* ---- the eye */
static struct dma eyes[2], eyeroom, pixels; static struct team lookers; static uint32_t eyepar[4];
static void look_at(int u)
{
	uint32_t p[14] = { eyepar[0], eyepar[1], u, UNITS };
	struct fastrpc_invoke_args a[] = { ARG(p, 56), DMA(pixels, pixels.n), DMA(eyes[0], eyes[0].n), DMA(eyes[1], eyes[1].n), DMA(eyeroom, eyeroom.n), DMA(seen, seen.n), ARG(side->eye, 48) };
	p[0] = s->down; p[1] = s->across;
	side->result[u] = u ? rpc_call(module, SC(9, 1, 0), a) : rpc_call(module, SC(6, 5, 2), a);
}
static int look(void)	/* it looks while the words' weights come in */
{
	double t = now();
	if (!words_open()) return 0;
	if (!eyeroom.p) {
		char p[512]; struct eye_head h; struct stat st;
		snprintf(p, sizeof p, "%s/lfm3-vl/eye.bin", dir);
		int f = open(p, O_RDONLY | O_CLOEXEC);
		if (f < 0 || fstat(f, &st) || pread(f, &h, sizeof h, 0) != sizeof h || h.at[EYE_CUT] >= st.st_size) return 0;
		const size_t cut = h.at[EYE_CUT], n[2] = { cut, st.st_size - cut };
		for (int i = 0; i < 2; i++) {
			eyes[i] = rpc_take(n[i] + 4096);
			for (size_t g = 0; g < n[i];) { ssize_t r = pread(f, (char *)eyes[i].p + g, n[i] - g, (i ? cut : 0) + g); if (r <= 0) return 0; g += r; }
		}
		close(f);
		pixels = rpc_take(sizeof s->patches); eyeroom = rpc_take(32 << 20);
		team_start(&lookers, look_at);
	}
	memcpy(pixels.p, s->patches, (size_t)s->down * s->across * 768);
	team_go(&lookers);
	const int in = bring(MODEL_SEES);
	if (!team_wait(&lookers, NULL) || !in) return 0;
	fprintf(stderr, "seen in %.2f s\n", now() - t);
	return 1;
}

/* ---- hearing: one vector unit is a dozen times faster than anyone speaks.  What the model makes of a sound depends on how it falls into steps of 80 ms:
 * "se an alarm", and half a step later "Set an alarm".  So the other unit hears the same half a step later, and the surer of the two counts */
enum { FRAME = 1280, LATER = FRAME / 2 };		/* samples */
static struct dma ear[1 + 3 * UNITS]; static uint32_t hears; static struct team hearers;	/* weights; for each unit work, sound, words */
static struct heard { uint32_t ask[3], got[3]; } *heard;
static void hear_piece(int u)
{
	struct heard *h = heard + u; const struct dma *m = ear + 1 + 3 * u;
	struct fastrpc_invoke_args a[] = { ARG(h->ask, 12), DMA(ear[0], ear[0].n), DMA(m[0], m[0].n), DMA(m[1], m[1].n), DMA(m[2], m[2].n), ARG(h->got, 12) };
	side->result[u] = h->ask[0] ? rpc_call(hears, SC(2, 4, 2), a) : 0;
}
static int hear(void)
{
	static int most; const double t = now(); int len = 0;
	if (!most) {
		char p[512]; uint32_t none = 0, need = 0, h[9];		/* speech/hearfile.h: magic, size, ..., the longest piece in 80 ms */
		snprintf(p, sizeof p, "%s/fastconformer/hear.bin", dir);
		int f = open(p, O_RDONLY | O_CLOEXEC | O_DIRECT), g = open(p, O_RDONLY | O_CLOEXEC);
		if (f < 0 || g < 0 || pread(g, h, sizeof h, 0) != sizeof h || h[0] != 0x32545453) return 0;
		if (!ring_ready()) return 0;
		ear[0] = rpc_take(h[1] + 4096); const int ok = ring_read(&ring, f, 0, h[1], ear[0].p); close(f); close(g);
		if (!ok || (!hears && !(hears = rpc_module("hear")))) return 0;
		struct fastrpc_invoke_args a[] = { ARG(&none, 4), DMA(ear[0], ear[0].n), ARG(&need, 4) };
		if (rpc_call(hears, SC(1, 2, 1), a) || !need) return 0;
		for (int u = 0; u < UNITS; u++) { struct dma *m = ear + 1 + 3 * u; m[0] = rpc_take(need); m[1] = rpc_take(2 * h[8] * FRAME); m[2] = rpc_take(E_TEXT); }
		heard = mmap(NULL, sizeof *heard * UNITS, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0); if (heard == MAP_FAILED) return 0;
		team_start(&hearers, hear_piece); most = h[8] * FRAME - LATER;
	}
	*s->text = 0;
	for (int at = 0; at < s->n && !s->stop;) {
		const int n = s->n - at > most ? quiet_place(s->sound + at, most) : s->n - at;
		for (int u = 0; u < UNITS; u++) {
			int16_t *x = ear[2 + 3 * u].p; const int later = u ? LATER : 0; struct heard *h = heard + u;
			memset(h, 0, sizeof *h); if (u && s->quick) continue;
			memset(x, 0, 2 * later); memcpy(x + later, s->sound + at, 2 * n);
			h->ask[0] = n + later; if (strlen(s->language) == 2) memcpy(h->ask + 1, s->language, 2); h->ask[2] = u;
		}
		team_go(&hearers);
		if (!team_wait(&hearers, NULL)) return 0;
		float sure[UNITS]; for (int u = 0; u < UNITS; u++) memcpy(sure + u, heard[u].got + 2, 4);
		const int u = !s->quick && sure[1] > sure[0]; const int k = heard[u].got[0];
		if (k && len + k + 2 < E_TEXT) { if (len) s->text[len++] = ' '; memcpy(s->text + len, ear[3 + 3 * u].p, k); s->text[len += k] = 0; }
		at += n;
	}
	fprintf(stderr, "%.1f s heard in %.2f s%s\n", s->n / 16000., now() - t, s->quick ? ", a first look" : "");
	return 1;
}

/* ---- speaking: a voice for each language, both may lie in memory */
enum { SPOKEN = 3008, PIECE = 256, VOICES = 4 };		/* frames of 256 samples: 32 seconds at most */
static int say(void)
{
	static struct voice { char name[64]; struct dma file, work; } voices[VOICES]; static uint32_t says; static struct dma pcm;
	const double t = now(); double first = 0; struct voice *v = voices; uint32_t most = SPOKEN, need = 0, ok = 0, o[5] = { 0 }; int r;
	while (v < voices + VOICES && strcmp(v->name, s->voice)) v++;
	if (!says && !(says = rpc_module("say"))) return 0;
	if (!pcm.p) pcm = rpc_take(2 * 48 * PIECE);
	if (v == voices + VOICES) {
		char p[512]; struct stat st;
		snprintf(p, sizeof p, "%s/%s/voice.bin", dir, s->voice);
		const int f = open(p, O_RDONLY | O_CLOEXEC); if (f < 0 || fstat(f, &st)) return 0;
		v = voices; while (v < voices + VOICES && *v->name) v++;
		if (v == voices + VOICES) return 0;		/* more voices than there are: this process ends, the next one begins afresh */
		v->file = rpc_take(st.st_size); size_t g = 0; ssize_t k; while (g < (size_t)st.st_size && (k = read(f, (char *)v->file.p + g, st.st_size - g)) > 0) g += k;
		close(f);
		struct fastrpc_invoke_args a[] = { ARG(&most, 4), ARG(&need, 4) };
		if (g < (size_t)st.st_size || rpc_call(says, SC(0, 1, 1), a) || !need) return 0;
		v->work = rpc_take(need);
		struct fastrpc_invoke_args b[] = { ARG(&most, 4), DMA(v->file, v->file.n), DMA(v->work, v->work.n), ARG(&ok, 4) };
		if (rpc_call(says, SC(1, 3, 1), b) || !ok) { fprintf(stderr, "%s: not a voice\n", p); return 0; }
		snprintf(v->name, sizeof v->name, "%s", s->voice);
	}
	static int16_t ids[512]; for (int i = 0; i < s->n; i++) ids[i] = s->tokens[i] < 0 || s->tokens[i] > 32767 ? -1 : s->tokens[i];
	struct { uint32_t n, who; float speed, shift; } q = { s->n, s->speaker, s->speed, s->pitch };
	struct { uint32_t n; float gain; } g = { 8 * PIECE, .85f };		/* 8 frames at once, so that it begins soon, then half a second at a time */
	struct fastrpc_invoke_args a[] = { ARG(&q, 16), ARG(ids, 2 * s->n), ARG(s->stress, s->n), DMA(v->file, v->file.n), DMA(v->work, v->work.n), ARG(&g, 8), ARG(o, 20), DMA(pcm, pcm.n) };
	if ((r = rpc_call(says, SC(2, 6, 2), a))) { fprintf(stderr, "the DSP refused to speak: %x\n", r); return 0; }
	s->rate = o[2] >= most ? 0 : 24000;		/* no frames: not this voice's tokens */
	for (int at = 0, all = o[2] * PIECE; s->rate && at < all && !s->stop;) {
		uint32_t z[3] = { 0, 0, o[4] }; g.n = 48 * PIECE;
		struct fastrpc_invoke_args b[] = { ARG(&g, 8), DMA(v->file, v->file.n), DMA(v->work, v->work.n), ARG(z, 12), DMA(pcm, pcm.n) };
		if ((at && rpc_call(says, SC(3, 3, 2), b)) || !z[2]) return 0;
		memcpy(s->sound + at, pcm.p, 2 * z[2]); at += z[2]; if (!first) first = now();
		__atomic_store_n(&s->written, at, __ATOMIC_RELEASE); engine_ring(s);
	}
	fprintf(stderr, "%d sounds, %.1f s of speech, the first after %.0f ms, all after %.0f ms\n", s->n, s->written / 24000., 1e3 * (first - t), 1e3 * (now() - t));
	return 1;
}

/* ---- */
#define DEVICE "/dev/fastrpc-cdsp"
static int dsp_here(void)	/* the DSP's version, its two vector units and the shell are this chip's */
{
	char b[512] = ""; int f = open("/proc/device-tree/compatible", O_RDONLY | O_CLOEXEC), n = f < 0 ? 0 : read(f, b, sizeof b - 1), ok = 0;
	if (f >= 0) close(f);
	for (int i = 0; i < n; i += strlen(b + i) + 1) ok |= !strcmp(b + i, "qcom,sm7150");
	return ok && !access(DEVICE, R_OK | W_OK) && !access(SHELL, R_OK);
}
static int dsp_open(const char *d, struct shared *shared)
{
	static const char *dirs[] = { PROGRAMS, NULL };
	dir = d; s = shared;
	if (getenv("VIBEOS_NPU_PROGRAMS")) dirs[0] = getenv("VIBEOS_NPU_PROGRAMS");
	side = mmap(NULL, sizeof *side, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	return side != MAP_FAILED && rpc_open(DEVICE, SHELL, dirs);
}
static int dsp_serve(struct shared *shared)
{
	switch (shared->job) {
	case JOB_LOAD: return bring(shared->model) && (!*shared->from || state_read(shared->from));
	case JOB_READ: return words(0);
	case JOB_WRITE: case JOB_GUESS: return words(1);
	case JOB_LOOK: return look();
	case JOB_HEAR: return hear();
	case JOB_SAY: return say();
	}
	return 0;
}
static int dsp_vocabulary(const char *d, int m, const void **tok, const int32_t **order)
{
	dir = d;
	const struct file_head *h = model_map(m);
	if (!h) return 0;
	*tok = (const char *)h + h->tok; *order = (const void *)((const char *)h + h->order);
	return 1;
}
static const struct engine_pack packs[] = {
	{ "lfm3", "chat", {
		{ "model", "LFM3-1.7B-QAD-Q4_0.gguf", "lfm3.bin" }, { "signs", "lfm3.bin", "lfm3.sgn" }, { "draft", "LFM3-1.7B-DFlash2-Q4_0.gguf", "lfm3.draft" } } },
	{ "lfm3-vl", "eyes", {
		{ "model", "LFM3-VL-2B-QAD-Q4_0.gguf", "vl.bin" }, { "signs", "vl.bin", "vl.sgn" }, { "draft", "LFM3-VL-2B-DFlash2-Q4_0.gguf", "vl.draft" },
		{ "eye", "mmproj-LFM3-VL-2B-F16.gguf", "eye.bin" } } },
	{ "fastconformer", "hearing", { { "hear", "model.onnx", "hear.bin" } } },
	{ "tiny-voca-ru", "voice", { { "say-ru", "model.onnx", "voice.bin" } } },
	{ "tiny-voca-en", "voice", { { "say-en", "model.onnx", "voice.bin" } } },
	{ 0 }
};
const struct engine engine_sm7150 = {
	.name = "DSP", .lanes = 2, .here = dsp_here, .can = 1 << JOB_LOAD | 1 << JOB_READ | 1 << JOB_WRITE | 1 << JOB_LOOK | 1 << JOB_HEAR | 1 << JOB_SAY,
	.packs = packs, .state = "dsp2", .vocabulary = dsp_vocabulary, .open = dsp_open, .serve = dsp_serve,
};
