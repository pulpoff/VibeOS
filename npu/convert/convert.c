/* SPDX-License-Identifier: GPL-3.0-or-later */
/* convert.c: LiquidAI's model files (GGUF) in the form the DSP reads, made once, on the phone:
 *   vibeos-npu-convert TABLES model MODEL.gguf OUT.bin      the language model and its words
 *   vibeos-npu-convert TABLES signs OUT.bin OUT.sgn         the one-bit first look at its output table
 *   vibeos-npu-convert TABLES draft DRAFT.gguf OUT.draft    the small model that guesses ahead
 *   vibeos-npu-convert TABLES eye MMPROJ.gguf OUT.bin       the model's eye
 *   vibeos-npu-convert TABLES hear model.onnx OUT.bin       NVIDIA's FastConformer (hear.c), tokens.txt beside it
 *   vibeos-npu-convert TABLES say-ru model.onnx OUT.bin     a tiny-voca voice (say.c), Russian or English (say-en)
 * TABLES: the directory with order.i32 (output column -> token, frequent ones first), classes.u32 (kinds of letters) and ranges.f64.
 * The files are mapped and written front to back; own memory: a few megabytes.  The same numbers, bit for bit, as ../export/ *.py make. */
#include "../engine/llm.h"
#include "../engine/ops.h"
#include "../engine/draft.h"
#include "../engine/eye.h"
#include "convert.h"
#include <fcntl.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static void die(const char *f, ...) { va_list v; va_start(v, f); vfprintf(stderr, f, v); va_end(v); fputc('\n', stderr); exit(1); }
static const void *map(const char *name, size_t *n)
{
	struct stat st; int f = open(name, O_RDONLY); if (f < 0 || fstat(f, &st) || !st.st_size) die("%s: cannot be read", name);
	void *p = mmap(NULL, st.st_size, PROT_READ, MAP_SHARED, f, 0); if (p == MAP_FAILED) die("%s: cannot be mapped", name);
	close(f); if (n) *n = st.st_size; return p;
}
static char tables[512];
static const void *table(const char *name, size_t bytes) { char p[600]; size_t n; snprintf(p, sizeof p, "%s/%s", tables, name); const void *q = map(p, &n); if (bytes && n != bytes) die("%s: wrong size", p); return q; }

/* ---- GGUF: names, shapes and places of the tensors; the list of tokens */
enum { F32 = 0, F16 = 1, Q4_0 = 2, Q8_0 = 8, Q6_K = 14, BF16 = 30 };
struct tensor { char name[64]; int type, dims; uint64_t n[4]; const uint8_t *p; };	/* n[0] innermost */
static struct tensor T[512]; static int nT; static const uint8_t *tokens; static uint64_t ntokens;
static const uint8_t *g0, *g, *gend;
static uint64_t u64(void) { uint64_t v; if (gend - g < 8) die("the file ends early"); memcpy(&v, g, 8); g += 8; return v; }
static uint32_t u32(void) { uint32_t v; if (gend - g < 4) die("the file ends early"); memcpy(&v, g, 4); g += 4; return v; }
static const char *str(uint64_t *n) { *n = u64(); const char *s = (const char *)g; if ((uint64_t)(gend - g) < *n) die("the file ends early"); g += *n; return s; }
static void skip(uint32_t t)
{
	static const uint8_t size[] = { 1, 1, 2, 2, 4, 4, 4, 1, 0, 0, 8, 8, 8 }; uint64_t n;
	if (t == 8) str(&n);
	else if (t == 9) { uint32_t e = u32(); n = u64(); while (n--) skip(e); }
	else if (t < 13) { if ((uint64_t)(gend - g) < size[t]) die("the file ends early"); g += size[t]; } else die("a value of an unknown kind");
}
static void gguf(const char *name)
{
	size_t bytes; g = g0 = map(name, &bytes); gend = g + bytes;
	if (u32() != 0x46554747) die("%s is no GGUF file", name);
	u32(); uint64_t nt = u64(), nk = u64(), al = 32; if (nt > 512) die("%s: too many tensors", name);
	while (nk--) {
		uint64_t n; const char *k = str(&n); uint32_t t = u32();
		if (n == 17 && !memcmp(k, "general.alignment", 17)) al = u32();
		else if (n == 21 && !memcmp(k, "tokenizer.ggml.tokens", 21)) { uint32_t e = u32(); ntokens = u64(); tokens = g; for (uint64_t i = 0; i < ntokens; i++) skip(e); }
		else skip(t);
	}
	for (nT = 0; nT < (int)nt; nT++) {
		struct tensor *x = T + nT; uint64_t n; const char *s = str(&n); if (n > 63) die("%s: a name too long", name);
		memcpy(x->name, s, n); x->name[n] = 0; x->dims = u32(); if (x->dims > 4) die("%s: a tensor of %d dimensions", name, x->dims);
		for (int i = 0; i < 4; i++) x->n[i] = i < x->dims ? u64() : 1;
		x->type = u32(); x->p = (const uint8_t *)u64();
	}
	const uint8_t *base = g0 + ((size_t)(g - g0) + al - 1) / al * al;
	for (int i = 0; i < nT; i++) {
		struct tensor *x = T + i; uint64_t n = x->n[0] * x->n[1] * x->n[2] * x->n[3];
		n = x->type == F32 ? n * 4 : x->type == F16 || x->type == BF16 ? n * 2 : x->type == Q4_0 ? n / 32 * 18 : x->type == Q8_0 ? n / 32 * 34 : x->type == Q6_K ? n / 256 * 210 : (die("%s: numbers of kind %d", x->name, x->type), 0);
		x->p = base + (uint64_t)x->p; if (x->p + n > gend) die("%s: the file ends early", name);
	}
}
static const struct tensor *find(const char *f, ...) __attribute__((format(printf, 1, 2)));
static const struct tensor *find(const char *f, ...)
{
	char n[80]; va_list v; va_start(v, f); vsnprintf(n, sizeof n, f, v); va_end(v);
	for (int i = 0; i < nT; i++) if (!strcmp(T[i].name, n)) return T + i;
	die("the file has no %s", n); return NULL;
}
static float half(const uint8_t *p) { __fp16 h; memcpy(&h, p, 2); return h; }
/* n numbers from place `at` on (a multiple of the format's block) */
static void dense(const struct tensor *t, uint64_t at, uint64_t n, float *o)
{
	const uint8_t *p = t->p;
	if (t->type == F32) memcpy(o, p + at * 4, n * 4);
	else if (t->type == F16) for (uint64_t i = 0; i < n; i++) o[i] = half(p + (at + i) * 2);
	else if (t->type == BF16) for (uint64_t i = 0; i < n; i++) { uint16_t h; memcpy(&h, p + (at + i) * 2, 2); uint32_t u = (uint32_t)h << 16; memcpy(o + i, &u, 4); }
	else if (t->type == Q4_0) for (uint64_t i = 0; i < n; i++) { const uint8_t *b = p + (at + i) / 32 * 18; int k = (at + i) % 32; o[i] = (float)((k < 16 ? b[2 + k] & 15 : b[k - 14] >> 4) - 8) * half(b); }
	else if (t->type == Q8_0) for (uint64_t i = 0; i < n; i++) { const uint8_t *b = p + (at + i) / 32 * 34; o[i] = (float)(int8_t)b[2 + (at + i) % 32] * half(b); }
	else for (uint64_t i = 0; i < n; i++) {		/* Q6_K: 128 low nibbles, 64 bytes of upper bits, 16 scales, one factor */
		const uint8_t *b = p + (at + i) / 256 * 210; const int k = (at + i) % 256, j = k / 128, q = k % 128 / 32, c = k % 32;
		int v = b[64 * j + (q & 1) * 32 + c] >> (q > 1 ? 4 : 0) & 15; v |= (b[128 + 32 * j + c] >> 2 * q & 3) << 4;
		o[i] = (float)(v - 32) * (float)(int8_t)b[192 + k / 16] * half(b + 208);
	}
}

/* ---- the output: front to back, parts at multiples of 128 */
static FILE *out; static uint64_t at;
static void w(const void *p, size_t n) { if (n && fwrite(p, n, 1, out) != 1) die("cannot write: is the phone full?"); at += n; }
static uint64_t align(int to) { static const char z[4096]; w(z, -at & (to - 1)); return at; }
static uint64_t put(const void *p, size_t n) { uint64_t o = align(128); w(p, n); return o; }
static void finish(const void *head, size_t n) { if (fflush(out) || fseeko(out, 0, SEEK_SET) || fwrite(head, n, 1, out) != 1 || fclose(out)) die("cannot write: is the phone full?"); }
static void start(const char *name, int room) { static const char z[8192]; if (!(out = fopen(name, "wb"))) die("%s: cannot be written", name); at = 0; w(z, room); }
/* a vector of floats as 16-bit numbers: returns what one of them is worth */
static double s16(const float *x, int n, uint64_t *o) { static int16_t a[1 << 14]; float top = 0; for (int i = 0; i < n; i++) if (fabsf(x[i]) > top) top = fabsf(x[i]); const double u = (double)top / 32767; const float f = (float)u; for (int i = 0; i < n; i++) a[i] = (int16_t)nearbyintf(x[i] / f); if (o) *o = put(a, 2 * n); else w(a, 2 * n); return u; }

/* ---- 4-bit matrices.  A row's 4-bit weights and its scales for every 32 inputs come as they are; the scales become 8 bits and one factor a row */
struct rows { const struct tensor *t[16]; int n, K, N; int woven; };	/* tensors one below the other; woven: 32 rows of the first, 32 of the second, in turn */
static const uint8_t *row(const struct rows *r, int i)
{
	int k = 0; if (r->woven) { k = i / 32 % 2; i = i / 64 * 32 + i % 32; } else while (i >= (int)r->t[k]->n[1]) i -= r->t[k++]->n[1];
	return r->t[k]->p + (size_t)i * (r->K / 32) * 18;
}
static struct rows rows_of(int K, const struct tensor *a, const struct tensor *b, int woven)
{
	struct rows r = { .t = { a, b }, .n = b ? 2 : 1, .K = K, .woven = woven }; for (int i = 0; i < r.n; i++) { if (r.t[i]->type != Q4_0 || (int)r.t[i]->n[0] != K) die("%s: not the expected matrix", r.t[i]->name); r.N += r.t[i]->n[1]; } return r;
}
enum { MAXN = 20480 + 32 };
static double fac[MAXN]; static uint32_t mult[MAXN]; static int8_t *scales; static size_t scales_n;
static void panel_scales(const int8_t *s, int G, int from, int n, uint8_t *o)	/* groups from..from+n of 32 rows */
{
	for (int g = 0; g < n; g++) for (int c = 0; c < 32; c++) o[g / 4 * 128 + g % 4 / 2 * 64 + 2 * c + g % 2] = (uint8_t)s[c * G + from + g];
}
static void panel_weights(const uint8_t *const r[32], int from, int n, uint8_t *o)	/* inputs from..from+n, multiples of 32 */
{
	for (int c = 0; c < 32; c++) for (int b = 0; b < n / 32; b++) {
		const uint8_t *q = r[c] + (size_t)(from / 32 + b) * 18 + 2; uint8_t v[32];
		if (r[c]) for (int i = 0; i < 16; i++) v[i] = q[i] & 15, v[i + 16] = q[i] >> 4; else memset(v, 8, 32);
		for (int k = 0; k < 4; k++) for (int i = 0; i < 4; i++) o[(size_t)(b * 4 + k) * 128 + c * 4 + i] = v[8 * k + i] | v[8 * k + 4 + i] << 4;
	}
}
/* in: factors of the groups of inputs, out: of the outputs (NULL: 1).  Returns the worth of one unit of the products */
static float matrix(const struct rows *r, const double *in, const double *outs, int swept, uint64_t *where)
{
	const int G = r->K / 32, N = (r->N + 31) & ~31; double top = 0;
	if (scales_n < (size_t)N * G) { free(scales); if (!(scales = malloc(scales_n = (size_t)N * G))) die("out of memory"); }
	if (N > MAXN) die("a matrix too large");
	for (int i = 0; i < N; i++) {
		double d[320], m = 0;
		for (int g = 0; g < G; g++) { d[g] = i < r->N ? (double)half(row(r, i) + g * 18) * (in ? in[g] : 1) : 0; if (fabs(d[g]) > m) m = fabs(d[g]); }
		const double u = m > 0 ? m / 127 : 1;
		for (int g = 0; g < G; g++) scales[(size_t)i * G + g] = (int8_t)nearbyint(d[g] / u);
		fac[i] = (m > 0 ? u : 0) * (outs && i < r->N ? outs[i] : 1); if (fac[i] > top) top = fac[i];
	}
	const double F = top / 65535; for (int i = 0; i < N; i++) mult[i] = (uint32_t)nearbyint(fac[i] / F);
	*where = align(128); static uint8_t b[128 * (1 + 320 / 4 + 10240 / 8)];
	if (swept) w(mult, 4 * N);
	for (int from = 0, part = swept ? 1920 : r->K; from < r->K; from += part)
		for (int p = 0; p < N / 32; p++) {
			const uint8_t *q[32]; for (int c = 0; c < 32; c++) q[c] = p * 32 + c < r->N ? row(r, p * 32 + c) : NULL;
			if (!swept) w(mult + p * 32, 128);
			panel_scales(scales + (size_t)p * 32 * G, G, from / 32, part / 32, b); w(b, part); panel_weights(q, from, part, b); w(b, (size_t)part * 16);
		}
	return (float)(65536 * F);
}

/* ---- the words: strings, a hash of them, the kinds of characters */
static uint32_t hash(const uint8_t *s, int n) { uint32_t x = 2166136261u; while (n--) x = (x ^ *s++) * 16777619u; return x ^ x >> 15; }
enum { VOCAB = 125033, WORDS = 124893, BITS = 18 };
static void words(const int32_t *order)
{
	static uint32_t off[VOCAB + 1]; static int32_t tab[1 << BITS], col[VOCAB]; static uint8_t text[4 << 20]; size_t nc; const uint32_t *cls = table("classes.u32", 0); char p[600]; struct stat st;
	snprintf(p, sizeof p, "%s/classes.u32", tables); stat(p, &st); nc = st.st_size / 4;
	if (ntokens < VOCAB) die("the file has too few words");
	int32_t back[324]; for (int i = 0; i < 324; i++) back[i] = -1;	/* GPT-2's letters for bytes */
	for (int b = 0, n = 0; b < 256; b++) if ((b > 32 && b < 127) || (b > 160 && b < 173) || (b > 173)) back[b] = b; else back[256 + n++] = b;
	const uint8_t *q = tokens; size_t o = 0; memset(tab, 0xff, sizeof tab);
	for (int i = 0; i < VOCAB; i++) {
		uint64_t n; memcpy(&n, q, 8); q += 8; off[i] = o; if (o + n > sizeof text) die("the words are too long");
		if (i >= WORDS) { memcpy(text + o, q, n); o += n; }
		else for (uint64_t k = 0; k < n;) { int c = q[k]; if (c < 128) k++; else { c = (c & 31) << 6 | (q[k + 1] & 63); k += 2; } if (c >= 324 || back[c] < 0) die("word %d: a letter that stands for no byte", i); text[o++] = back[c]; }
		q += n;
		if (i < WORDS) { uint32_t k = hash(text + off[i], o - off[i]) & ((1 << BITS) - 1); while (tab[k] >= 0) k = (k + 1) & ((1 << BITS) - 1); tab[k] = i; }
	}
	off[VOCAB] = o; if (o - off[WORDS] < 7 || memcmp(text + off[WORDS], "<|pad|>", 7)) die("these are not LFM3's words");
	for (int i = 0; i < VOCAB; i++) col[order[i]] = i;
	const uint32_t h[8] = { 0x314b4f54, VOCAB, WORDS, BITS, (uint32_t)nc, (uint32_t)o }; w(h, 32); w(off, sizeof off); w(tab, sizeof tab); w(col, sizeof col); w(cls, 4 * nc); w(text, o);
}

/* ---- the language model */
static void curve(double (*f)(double), int n, int step, uint64_t *o) { int16_t v[512]; double a[257]; for (int i = 0; i < 257; i++) a[i] = nearbyint(32767 * f(i)); for (int i = 0; i < 256; i++) v[i] = (int16_t)a[i], v[256 + i] = (int16_t)(a[i + 1] - a[i]); (void)step; *o = put(v, 2 * n); }
static double sigmoid_(double i) { return 1 / (1 + exp(-(i - 128) / 8)); }
static double phi_(double i) { return .5 * (1 + erf((i - 128) / 8 / 1.4142135623730951)); }
static void decay(uint64_t *o) { int16_t v[257]; for (int i = 0; i < 257; i++) v[i] = (int16_t)nearbyint(32767 * exp(-i / 16.)); *o = put(v, sizeof v); }
static void turns(double theta, int only, int far)	/* tables of angles: `far` rows for steps of 64, then 64 for the rest */
{
	for (int r = 0; r < far + 64; r++) { int16_t v[128]; const int p = r < far ? 64 * r : r - far; for (int i = 0; i < 64; i++) { double f = i < only ? pow(theta, -(2 * i) / 128.) : 0; v[i] = (int16_t)nearbyint(32767 * cos(p * f)); v[i + 64] = (int16_t)nearbyint(32767 * sin(p * f)); } w(v, 256); }
}
static double norm(const struct tensor *t, const double *by, uint64_t *o)
{
	static float x[1 << 14]; const int n = t->n[0] * t->n[1] * t->n[2]; if (n > 1 << 14) die("%s: too long", t->name); dense(t, 0, n, x); if (by) for (int i = 0; i < n; i++) x[i] = (float)((double)x[i] / by[i / 32]); return s16(x, n, o);
}
/* ranges.f64: v[24], u[24], then for every layer in, out / q, w1, w2: a flag and its factors (64, 64, 64, 240) */
struct range { double v[24], u[24]; struct { double has[4], in[64], out[64], w1[64], w2[240]; } l[24]; };
static void model(const char *from, const char *to)
{
	static struct file_head h; const struct range *c = table("ranges.f64", sizeof *c); const int32_t *order = table("order.i32", 4 * VOCAB); static double outs[MAXN]; static float x[H * 8];
	gguf(from); start(to, 8192); memcpy(h.magic, "LFM3Q4\0\1", 8);
	curve(sigmoid_, 512, 0, &h.sigm); decay(&h.expo); h.rope = align(128); turns(1e6, 32, 128); turns(1e4, 64, 128);
	for (int l = 0; l < L; l++) {
		struct layer_file *f = h.layer + l; f->type = "ccfcscfcscfcscfcscfcscfc"[l];
#define T_(n) find("blk.%d." n ".weight", l)
#define C_(k, a) (c->l[l].has[k] ? c->l[l].a : NULL)
		struct rows r; f->fnorm1 = norm(T_("attn_norm"), C_(0, in), &f->norm1);
		if (f->type == 'c') {
			const double *co = C_(1, out); r = rows_of(H, T_("shortconv.in_proj"), NULL, 0); for (int i = 0; i < 3 * H; i++) outs[i] = co && i >= H && i < 2 * H ? 1 / co[(i - H) / 32] : 1;
			f->fm1 = matrix(&r, C_(0, in), co ? outs : NULL, 0, &f->m1);
			static float k[H * 7]; static int16_t q[7 * H]; dense(T_("shortconv.conv"), 0, H * 7, k); float top = 0;
			for (int i = 0; i < H; i++) { float s = 0; for (int j = 0; j < 7; j++) s += fabsf(k[i * 7 + j]); if (s > top) top = s; }
			const double u = (double)top / 32700; for (int j = 0; j < 7; j++) for (int i = 0; i < H; i++) q[j * H + i] = (int16_t)nearbyintf(k[i * 7 + j] / (float)u);
			f->aux = put(q, sizeof q); f->ffir = u; r = rows_of(H, T_("shortconv.out_proj"), NULL, 0); f->fm2 = matrix(&r, co, NULL, 0, &f->m2);
		} else {
			r = (struct rows){ .t = { T_("attn_q"), T_("attn_k"), T_("attn_v"), T_("attn_gate") }, .n = 4, .K = H }; for (int i = 0; i < 4; i++) r.N += r.t[i]->n[1];
			f->fm1 = matrix(&r, C_(0, in), NULL, 0, &f->m1); f->fq = norm(T_("attn_q_norm"), NULL, &f->aux); dense(T_("attn_k_norm"), 0, HD, x); f->fk = s16(x, HD, NULL);
			r = rows_of(H, T_("attn_output"), NULL, 0); f->fm2 = matrix(&r, NULL, NULL, 0, &f->m2); f->vunit = c->v[l] * 2 / 127 / 65535;
		}
		f->fnorm2 = norm(T_("post_attention_norm"), NULL, &f->norm2); f->fnorm3 = norm(T_("ffn_norm"), C_(2, w1), &f->norm3); const double *c2 = C_(3, w2);
		r = rows_of(H, T_("ffn_gate"), T_("ffn_up"), 1); for (int i = 0; i < 2 * I; i++) outs[i] = c2 && i / 32 % 2 ? 1 / c2[i / 64] : 1;
		f->fw13 = matrix(&r, C_(2, w1), c2 ? outs : NULL, 0, &f->w13); r = rows_of(I, T_("ffn_down"), NULL, 0); f->fw2 = matrix(&r, c2, NULL, 1, &f->w2);
		f->fnorm4 = norm(T_("post_ffw_norm"), NULL, &f->norm4); f->uunit = c->u[l] * 2 / 32767; printf("%d\n", l * 100 / 26); fflush(stdout);
	}
	h.ffnorm = norm(find("output_norm.weight"), NULL, &h.fnorm);
	/* the output table: 8 bits a weight as two nibbles, 16 * (high - 8) + (low - 8); the low ones lie apart, behind it */
	const struct tensor *t = find("token_embd.weight"); const int N = (VOCAB + 31) & ~31; h.head = align(128); float *U = calloc(N, 4); uint8_t *low = malloc((size_t)N * (H / 2)), *b = malloc(PANEL_BYTES(H)); if (!U || !low || !b) die("out of memory");
	for (int p = 0; p < N / 32; p++) {
		static uint8_t hi[32][H / 32 * 18]; static int8_t s[32 * 64]; const uint8_t *q[32]; memset(b, 0, 128);
		for (int c_ = 0; c_ < 32; c_++) {
			const int k = p * 32 + c_; uint8_t *lo = low + (size_t)k * (H / 2); float e[H], d[64], top = 0; q[c_] = hi[c_]; memset(e, 0, sizeof e); if (k < VOCAB) dense(t, (uint64_t)order[k] * H, H, e);
			for (int g_ = 0; g_ < 64; g_++) { float a = -INFINITY, z = INFINITY; for (int i = 0; i < 32; i++) { a = fmaxf(a, e[g_ * 32 + i]); z = fminf(z, e[g_ * 32 + i]); } float d1 = fmaxf(a / 119, -z / 136), d2 = fmaxf(-z / 119, a / 136); d[g_] = d1 <= d2 ? d1 : -d2; if (fabsf(d[g_]) > top) top = fabsf(d[g_]); }
			float u = top / 126; if (u == 0) u = 1; int any = 0;
			for (int g_ = 0; g_ < 64; g_++) {
				float v = d[g_] / u, z = d[g_] > 0 ? ceilf(v - 1e-9f) : floorf(v + 1e-9f); if (z == 0) z = 1; s[c_ * 64 + g_] = (int8_t)z; const float unit = z * u;
				for (int i = 0; i < 32; i++) {
					float x_ = nearbyintf(e[g_ * 32 + i] / unit); int v_ = x_ < -136 ? -136 : x_ > 119 ? 119 : (int)x_, h_ = (v_ + 8) >> 4, l_ = v_ - 16 * h_ + 8; any |= e[g_ * 32 + i] != 0;
					uint8_t *y = hi[c_] + g_ * 18 + 2 + i % 16, *m = lo + (g_ * 32 + i) / 8 * 4 + i % 4; h_ += 8; if (i < 16) *y = h_; else *y |= h_ << 4; if (i % 8 < 4) *m = l_; else *m |= l_ << 4;
				}
			}
			U[k] = any ? u : 0;
		}
		w(b, 128); panel_scales(s, 64, 0, 64, b); w(b, H); panel_weights(q, 0, H, b); w(b, H * 16);
	}
	double top = 0; for (int i = 0; i < N; i++) if (U[i] > top) top = U[i];
	const double F = top / 65535; const uint64_t z = at;
	for (int p = 0; p < N / 32; p++) { uint32_t m[32]; for (int i = 0; i < 32; i++) m[i] = (uint32_t)nearbyint(U[p * 32 + i] / F); if (fseeko(out, h.head + (uint64_t)p * PANEL_BYTES(H), SEEK_SET) || fwrite(m, 128, 1, out) != 1) die("cannot write: is the phone full?"); }
	fseeko(out, z, SEEK_SET); h.lo = put(low, (size_t)N * (H / 2)); h.order = put(order, 4 * VOCAB); h.tok = align(128); words(order); h.bytes = align(4096);
	h.vocab = VOCAB; h.panels = N / 32; h.fhead = (float)(65536 * F); h.eps = 1e-5f; finish(&h, sizeof h); printf("100\n");
}
static void signs(const char *from, const char *to)
{
	const uint8_t *b = map(from, NULL); const struct file_head *h = (const void *)b; if (memcmp(b, "LFM3Q4", 6)) die("%s: not a converted model", from);
	const int N = h->panels * 32, B = (N + 127) / 128; float *m = calloc(B * 128, 4), top = 0; uint16_t *u = calloc(B * 128, 2); static uint8_t o[32768]; if (!m || !u) die("out of memory"); start(to, 0);
	for (int t = 0; t < B * 128; t++) {
		if (t % 128 == 0) { if (t) w(o, sizeof o); memset(o, 0, sizeof o); } if (t >= N) continue;
		const uint8_t *p = b + h->head + (uint64_t)(t / 32) * PANEL_BYTES(H), *q = p + 128 + H, *lo = b + h->lo + (uint64_t)t * (H / 2); const int n = t % 32; double s = 0;
		for (int i = 0; i < H; i++) {
			int a = q[i / 8 * 128 + n * 4 + i % 4], w_ = lo[i / 8 * 4 + i % 4], k = ((const int8_t *)p)[128 + 128 * (i / 32 / 4) + 64 * (i / 32 % 4 / 2) + 2 * n + i / 32 % 2];
			a = (i % 8 < 4 ? (a & 15) * 16 + (w_ & 15) : (a >> 4) * 16 + (w_ >> 4)) - 136; a *= k; s += abs(a); if (a > 0) o[i / 8 * 128 + t % 128] |= 1 << i % 8;
		}
		m[t] = (float)(s * ((const uint32_t *)p)[n]); if (t < (int)h->vocab && m[t] > top) top = m[t];
	}
	w(o, sizeof o); for (int t = 0; t < N; t++) { float x = m[t] / top * 65535; u[t] = t >= (int)h->vocab ? 0 : x > 65535 ? 65535 : (uint16_t)x; }
	w(u, 2 * B * 128); if (fclose(out)) die("cannot write: is the phone full?");
}

/* ---- the drafter */
static int larger(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return (x > y) - (x < y); }
static void drafter(const char *from, const char *to)
{
	static struct draft_head h; static const double tap[5] = { 0.03, 0.047, 0.064, 0.167, 0.3 }; double in[320]; const int32_t *order = table("order.i32", 4 * VOCAB); int k = 0; uint64_t o; struct rows r;
	gguf(from); start(to, 4096); memcpy(h.magic, "DFL2Q4\0\1", 8);
#define V_(t) { h.f[k] = (float)norm(t, NULL, &o); h.at[k++] = o; }
#define M_(...) { r = rows_of(__VA_ARGS__); h.f[k] = matrix(&r, NULL, NULL, 0, &o); h.at[k++] = o; }
	h.at[k] = align(128); h.f[k++] = (float)(1 / 32767.); turns(1e6, 64, 192);
	for (int i = 0; i < 320; i++) in[i] = tap[i / 64];
	r = rows_of(5 * H, find("fc.weight"), NULL, 0); h.f[k] = matrix(&r, in, NULL, 0, &o); h.at[k++] = o; V_(find("enc.output_norm.weight"))
	r = (struct rows){ .n = 10, .K = H }; for (int i = 0; i < 10; i++) r.t[i] = find("blk.%d.attn_%c.weight", i / 2, "kv"[i % 2]), r.N += r.t[i]->n[1];
	h.f[k] = matrix(&r, NULL, NULL, 0, &o); h.at[k++] = o;
	for (int l = 0; l < DL; l++) {
		V_(T_("attn_norm")) M_(H, T_("attn_conv_proj"), NULL, 0) V_(find("blk.%d.attn_conv_base", l))
		r = (struct rows){ .t = { T_("attn_q"), T_("attn_k"), T_("attn_v") }, .n = 3, .K = H }; for (int i = 0; i < 3; i++) r.N += r.t[i]->n[1];
		h.f[k] = matrix(&r, NULL, NULL, 0, &o); h.at[k++] = o; V_(T_("attn_q_norm")) V_(T_("attn_k_norm")) M_(H, T_("attn_output"), NULL, 0)
		V_(T_("ffn_norm")) M_(H, T_("ffn_conv_proj"), NULL, 0) V_(find("blk.%d.ffn_conv_base", l)) M_(H, T_("ffn_gate"), T_("ffn_up"), 1) M_(DI, T_("ffn_down"), NULL, 0)
	}
	V_(find("output_norm.weight")) M_(H, find("selector_hidden.weight"), NULL, 0)
	for (int s = 0; s < 2; s++) {	/* 256 numbers a word, one unit for all: the size that 99.995 % stay below */
		const struct tensor *t = find("%s.weight", s ? "selector_successor" : "selector_predecessor"); const size_t n = (size_t)VOCAB * 256; float *x = malloc(4 * n), *y = malloc(4 * n); int8_t row_[256]; if (!x || !y) die("out of memory");
		for (int i = 0; i < VOCAB; i++) dense(t, (uint64_t)order[i] * 256, 256, x + (size_t)i * 256);
		for (size_t i = 0; i < n; i++) y[i] = fabsf(x[i]);
		qsort(y, n, 4, larger); const double q = .99995 * (n - 1); const size_t j = (size_t)q; const float a = y[j], b = y[j + 1], v = a + (b - a) * (float)(q - j); const double u = (double)v / 127; free(y);
		h.at[k] = align(128); h.f[k++] = (float)u; for (int i = 0; i < VOCAB; i++) { for (int c = 0; c < 256; c++) { float z = nearbyintf(x[(size_t)i * 256 + c] / (float)u); row_[c] = (int8_t)(z > 127 ? 127 : z < -127 ? -127 : z); } w(row_, 256); } free(x);
	}
	if (k != DPARTS) die("the drafter has %d parts", k);
	h.parts = k; h.end = align(4096); finish(&h, sizeof h);
}

/* ---- the eye: 8-bit weights */
static struct eye_head eh; static int ek;
static void epart(const void *p, size_t n, double f) { eh.at[ek] = align(128); eh.f[ek++] = (float)f; w(p, n); }
static void evector(const struct tensor *t) { static float x[4096]; static int16_t a[4096]; const int n = t->n[0]; dense(t, 0, n, x); double top = 0; for (int i = 0; i < n; i++) if (fabs(x[i]) > top) top = fabs(x[i]); const double u = top / 32767; for (int i = 0; i < n; i++) a[i] = (int16_t)nearbyint(x[i] / u); epart(a, 2 * n, u); }
static void ematrix(const float *x, int N, int K)		/* [N][K] */
{
	float *d = malloc(4 * N); uint32_t *m = malloc(4 * N); int32_t *s = malloc(4 * N); int8_t *q = malloc((size_t)N * K); double top = 0; if (!d || !m || !s || !q) die("out of memory");
	for (int i = 0; i < N; i++) { float a = 0; for (int j = 0; j < K; j++) a = fmaxf(a, fabsf(x[(size_t)i * K + j])); d[i] = a / 127; if (d[i] == 0) d[i] = 1; if (d[i] > top) top = d[i]; }
	const float F = (float)top / 65535;
	for (int i = 0; i < N; i++) { int64_t z = 0; m[i] = (uint32_t)nearbyintf(d[i] / F); for (int j = 0; j < K; j++) { int v = (int)nearbyintf(x[(size_t)i * K + j] / d[i]); z += v; q[(size_t)(i / 8) * 8 * K + j / 4 * 32 + i % 8 * 4 + j % 4] = (int8_t)v; } s[i] = (int32_t)(128 * z); }
	eh.at[ek] = align(128); eh.f[ek++] = 65536 * F; w(m, 4 * N); w(s, 4 * N); w(q, (size_t)N * K); free(d); free(m); free(s); free(q);
}
static float *whole(const struct tensor *t) { size_t n = t->n[0] * t->n[1] * t->n[2] * t->n[3]; float *x = malloc(4 * n); if (!x) die("out of memory"); dense(t, 0, n, x); return x; }
static void eye_file(const char *from, const char *to)
{
	static const float up[EYE_L] = {
#include "eye_up.h"
	};
	uint64_t o; gguf(from); start(to, 4096); memcpy(eh.magic, "EYE1", 4);
#define W_(...) whole(find(__VA_ARGS__))
	{ float *a = W_("v.patch_embd.weight"), *b = W_("v.patch_embd.weight.1"); static int32_t bias[1024];
	  for (int i = 0; i < 1024; i++) { double s = 0; for (int j = 0; j < 768; j++) s += a[i * 768 + j] += b[i * 768 + j]; bias[i] = (int32_t)nearbyint(s * .5 / 127.5 * 1048576); }
	  for (int i = 0; i < 1024 * 768; i++) a[i] = a[i] / 127.5f;
	  ematrix(a, 1024, 768); epart(bias, sizeof bias, 0); free(a); free(b); }
	evector(find("v.embedding_norm.weight")); eh.f[ek] = 0; curve(sigmoid_, 512, 0, &o); eh.at[ek++] = o; curve(phi_, 512, 0, &o); eh.at[ek++] = o; decay(&o); eh.at[ek++] = o;
	{ static int16_t t[256][32]; for (int p = 0; p < 256; p++) for (int i = 0; i < 16; i++) { double f = p * (1 / pow(1e6, 2 * i / 32.)); t[p][i] = (int16_t)nearbyint(32767 * cos(f)); t[p][16 + i] = (int16_t)nearbyint(32767 * sin(f)); } epart(t, sizeof t, 0); }
	for (int l = 0; l < EYE_L; l++) {
		int conv = 0; char n[64]; snprintf(n, sizeof n, "v.blk.%d.conv2d_in_proj.weight", l); for (int i = 0; i < nT; i++) conv |= !strcmp(T[i].name, n);
		evector(find("v.blk.%d.ln1.weight", l));
		if (conv) {
			eh.conv |= 1u << l; float *x = W_("v.blk.%d.conv2d_in_proj.weight", l); ematrix(x, 3072, 1024); free(x);
			x = W_("v.blk.%d.conv2d_spatial.weight", l); static int16_t q[9 * 1024]; float top = 0; for (int i = 0; i < 1024; i++) { float s = 0; for (int j = 0; j < 9; j++) s += fabsf(x[i * 9 + j]); if (s > top) top = s; }
			const double u = (double)top / 32700; for (int j = 0; j < 9; j++) for (int i = 0; i < 1024; i++) q[j * 1024 + i] = (int16_t)nearbyintf(x[i * 9 + j] / (float)u); epart(q, sizeof q, u); epart(NULL, 0, 0); free(x);
			x = W_("v.blk.%d.conv2d_out_proj.weight", l); ematrix(x, 1024, 1024); free(x);
		} else {
			float *x = malloc(4 * 2048 * 1024), *y = x; if (!x) die("out of memory"); for (int i = 0; i < 3; i++) { const struct tensor *t = find("v.blk.%d.attn_%c.weight", l, "qkv"[i]); dense(t, 0, t->n[0] * t->n[1], y); y += t->n[0] * t->n[1]; } ematrix(x, 2048, 1024); free(x);
			evector(find("v.blk.%d.attn_q_norm.weight", l)); evector(find("v.blk.%d.attn_k_norm.weight", l)); x = W_("v.blk.%d.attn_out.weight", l); ematrix(x, 1024, 1024); free(x);
		}
		evector(find("v.blk.%d.ln2.weight", l)); float *a = W_("v.blk.%d.ffn_gate.weight", l), *b = W_("v.blk.%d.ffn_up.weight", l), *x = malloc(4 * 5120 * 1024); if (!x) die("out of memory");
		for (int c = 0; c < 20; c++) { memcpy(x + (size_t)c * 256 * 1024, a + (size_t)c * 128 * 1024, 4 * 128 * 1024); memcpy(x + (size_t)(c * 256 + 128) * 1024, b + (size_t)c * 128 * 1024, 4 * 128 * 1024); } free(a); free(b); ematrix(x, 5120, 1024); free(x);
		x = W_("v.blk.%d.ffn_down.weight", l); ematrix(x, 1024, 2560); free(x); eh.at[ek] = align(128); eh.f[ek++] = up[l]; printf("%d\n", l * 100 / 15); fflush(stdout);
	}
	static float x[4096]; static int32_t b[4096]; evector(find("mm.input_norm.weight")); evector(find("mm.input_norm.bias"));
	float *y = W_("mm.0.weight"); ematrix(y, 4096, 4096); free(y); dense(find("mm.0.bias"), 0, 4096, x); for (int i = 0; i < 4096; i++) b[i] = (int32_t)nearbyintf(x[i] * 1024); epart(b, 4 * 4096, 0);
	y = W_("mm.2.weight"); ematrix(y, 2048, 4096); free(y); dense(find("mm.2.bias"), 0, 2048, x); for (int i = 0; i < 2048; i++) b[i] = (int32_t)nearbyintf(x[i] * 1048576); epart(b, 4 * 2048, 0);
	if (ek != EYE_PARTS) die("the eye has %d parts", ek);
	eh.parts = ek; eh.end = at; finish(&eh, sizeof eh); printf("100\n");
}
int main(int c, char **v)
{
	if (c < 5) die("usage: vibeos-npu-convert TABLES model|signs|draft|eye|hear|say-ru|say-en FROM TO");
	snprintf(tables, sizeof tables, "%s", v[1]);
	if (!strcmp(v[2], "model")) model(v[3], v[4]); else if (!strcmp(v[2], "signs")) signs(v[3], v[4]); else if (!strcmp(v[2], "draft")) drafter(v[3], v[4]); else if (!strcmp(v[2], "eye")) eye_file(v[3], v[4]);
	else if (!strcmp(v[2], "hear")) hear_convert(tables, v[3], v[4]); else if (!strncmp(v[2], "say-", 4)) say_convert(tables, v[2] + 4, v[3], v[4]); else die("what is %s?", v[2]);
	return 0;
}
