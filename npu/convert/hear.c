/* SPDX-License-Identifier: GPL-3.0-or-later */
/* hear.c: a FastConformer with a CTC head (NVIDIA NeMo, as sherpa-onnx exports it: model.onnx, tokens.txt) -> the hearing engine's file (../hear/fmt.h).
 *
 * Weights become 8 bits, a scale for each output; everything between them is 16-bit integers, each with a unit: the real value of one step.  The units
 * come from the largest values seen on real speech (tables/hear.f32), measured by the engine itself (../test/measure.c). */
#include "hear.h"
#include "../hear/fmt.h"
#include <fcntl.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static void die(const char *f, ...) __attribute__((format(printf, 1, 2), noreturn));
static void die(const char *f, ...) { va_list v; va_start(v, f); vfprintf(stderr, f, v); va_end(v); fputc('\n', stderr); exit(1); }
static void *need(size_t n) { void *p = calloc(1, n); if (!p) die("no memory"); return p; }
static const uint8_t *map_file(const char *name, size_t *n)
{
	struct stat st; int f = open(name, O_RDONLY);
	if (f < 0 || fstat(f, &st) || !st.st_size) die("%s: cannot be read", name);
	void *p = mmap(NULL, st.st_size, PROT_READ, MAP_SHARED, f, 0); close(f);
	if (p == MAP_FAILED) die("%s: cannot be mapped", name);
	*n = st.st_size; return p;
}
static u8 s8_of(double v) { v = nearbyint(v); return (u8)(int)((v > 127 ? 127 : v < -127 ? -127 : v) + 128); }

/* ---- just enough of ONNX: constants by name, and the constant of each named node */
struct onnx { const uint8_t *b, *end; struct tensor { char name[96]; const float *d; long n; int dim[4], nd; } t[900]; int nt; struct { char path[96], w[96]; } node[900]; int nn; };
static uint64_t varint(const uint8_t **p) { uint64_t r = 0; int s = 0, c; do r |= (uint64_t)((c = *(*p)++) & 127) << s, s += 7; while (c & 128 && s < 64); return r; }
static int field(const uint8_t **p, const uint8_t *e, const uint8_t **v, uint64_t *n)	/* the next field: its number, its bytes (v, n) or its value (n, v = 0); 0: the end */
{
	if (*p >= e) return 0;
	const uint64_t k = varint(p); *v = NULL;
	switch (k & 7) {
	case 0: *n = varint(p); break;
	case 1: *v = *p; *n = 8; *p += 8; break;
	case 2: *n = varint(p); *v = *p; if (*n > (uint64_t)(e - *p)) die("the file is cut off"); *p += *n; break;
	case 5: *v = *p; *n = 4; *p += 4; break;
	default: die("not an ONNX file");
	}
	return k >> 3;
}
static void onnx_read(struct onnx *o, const uint8_t *b, size_t size)
{
	const uint8_t *p = b, *v, *q, *w; uint64_t n, m; int f, g;
	while ((f = field(&p, b + size, &v, &n))) if (f == 7 && v) for (q = v; (g = field(&q, v + n, &w, &m));) {
		const uint8_t *r = w, *x; uint64_t l; int h;
		if (g == 5 && o->nt < 900) {
			struct tensor *t = o->t + o->nt; int type = 0; memset(t, 0, sizeof *t);
			while ((h = field(&r, w + m, &x, &l))) {
				if (h == 1 && !x && t->nd < 4) t->dim[t->nd++] = l;
				else if (h == 1 && x) for (const uint8_t *y = x; y < x + l && t->nd < 4;) t->dim[t->nd++] = varint(&y);
				else if (h == 2) type = l;
				else if (h == 8 && l < sizeof t->name) memcpy(t->name, x, l);
				else if (h == 9) t->d = (const float *)x, t->n = l / 4;		/* not aligned: read with at() */
			}
			if (type == 1 && t->d && t->nd) o->nt++;
		} else if (g == 1 && o->nn < 900) {
			char in[4][96] = { "" }, path[96] = "", op[32] = ""; int k = 0;
			while ((h = field(&r, w + m, &x, &l))) {
				if (h == 1 && k < 4) { if (l < 96) memcpy(in[k], x, l), in[k][l] = 0; k++; }
				else if (h == 3 && l < 96) memcpy(path, x, l), path[l] = 0;
				else if (h == 4 && l < 32) memcpy(op, x, l), op[l] = 0;
			}
			if (!strcmp(op, "MatMul") || !strcmp(op, "Conv")) snprintf(o->node[o->nn].path, 96, "%s", path), snprintf(o->node[o->nn++].w, 96, "%s", in[1]);
		}
	}
}
static float at(const float *p, long i) { float f; memcpy(&f, (const char *)p + 4 * i, 4); return f; }
static const struct tensor *named(const struct onnx *o, const char *name, long n)
{
	for (int i = 0; i < o->nt; i++) if (!strcmp(o->t[i].name, name)) { if (o->t[i].n != n) die("%s has %ld numbers, not %ld", name, o->t[i].n, n); return o->t + i; }
	die("%s is not in the file", name);
}
static const struct tensor *of_node(const struct onnx *o, const char *path, long n)	/* the constant a node multiplies with; the exporter gives those names of its own */
{
	for (int i = 0; i < o->nn; i++) if (!strcmp(o->node[i].path, path)) return named(o, o->node[i].w, n);
	die("%s is not in the file", path);
}

/* ---- the file */
static uint8_t *hb; static u32 hat, hcap;
static u32 room(size_t n) { const u32 o = hat; hat = (hat + n + 127) & ~127u; if (hat > hcap) die("the hearing model is larger than thought"); return o; }
static float largest(const float *x, int n) { float m = 0; for (int i = 0; i < n; i++) m = fmaxf(m, fabsf(x[i])); return m; }
static s16 s16_of(double v) { v = nearbyint(v); return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }
static s32 s32_of(double v) { v = nearbyint(v); return v > 2147483647. ? 2147483647 : v < -2147483648. ? -2147483647 - 1 : (s32)v; }

/* a matrix of n outputs with k inputs each, w[n][k] in real numbers -> u8 [n/32][k/4][32][4] + 128, a scale for each output.  out[c]: the unit of output c */
static float pack(const float *w, int n, int k, const float *out, u8 *to, s16 *mul)
{
	float *s = need(4 * n), top = 0;
	for (int c = 0; c < n; c++) { s[c] = largest(w + (size_t)c * k, k) / 127; if (!(s[c] > 0)) s[c] = 1e-9f; top = fmaxf(top, s[c] / out[c]); }
	for (int c = 0; c < n; c++) {
		mul[c] = s16_of(s[c] / out[c] / top * 32767); if (mul[c] < 1) mul[c] = 1;
		for (int r = 0; r < k; r++) to[(size_t)(c / 32) * 32 * k + 32 * (r & ~3) + 4 * (c % 32) + (r & 3)] = s8_of(w[(size_t)c * k + r] / s[c]);
	}
	free(s);
	return top;
}
/* w[n][k], b[n] (or none), times `gain`, between the units in and out[] -> an fc; n is rounded up to 32 */
static fc make_fc(const float *w, const float *b, int n, int k, double gain, double in, const float *out)
{
	const int n32 = (n + 31) & ~31; fc f = { .k = k, .n = n32, .wide = 1 };
	float *full = need((size_t)n32 * k * 4), *unit = need(4 * n32);
	for (int c = 0; c < n32; c++) unit[c] = c < n ? out[c] : 1e9f;
	for (size_t i = 0; i < (size_t)n * k; i++) full[i] = w[i] * gain;
	f.w = room((size_t)n32 * k); f.mul = room(2 * n32); f.bias = room(4 * n32);
	f.f = in * pack(full, n32, k, unit, hb + f.w, (s16 *)(hb + f.mul));
	for (int c = 0; c < n32; c++) ((s32 *)(hb + f.bias))[c] = c < n ? (b ? s32_of(b[c] * gain / unit[c]) : 0) : -32768;	/* what pads the head never wins */
	free(full); free(unit);
	return f;
}
static float *flat(float v, int n) { static float u[8192]; for (int i = 0; i < n; i++) u[i] = v; return u; }
static norm make_norm(const struct tensor *g, const struct tensor *b, int D, double in, double out)
{
	norm n = { .g = room(2 * D), .b = room(4 * D), .eps = 1e-5 / (in * in) }; float m = 0;
	for (int i = 0; i < D; i++) m = fmaxf(m, fabsf(at(g->d, i)));
	for (n.sh = 0; n.sh < 24 && m / (1024 * out) * (2 << n.sh) < 32767; n.sh++) ;
	for (int i = 0; i < D; i++) ((s16 *)(hb + n.g))[i] = s16_of(at(g->d, i) / (1024 * out) * (1 << n.sh)), ((s32 *)(hb + n.b))[i] = s32_of(at(b->d, i) / out);
	return n;
}
static dw make_dw(const float *w, const float *b, int C, double in, double out)		/* w[C][9] */
{
	dw d = { .w = room(2 * 9 * C), .b = room(4 * C) }; double one = 0, sum = 0;
	for (int c = 0; c < C; c++) { double s = 0; for (int k = 0; k < 9; k++) { const double v = fabs(w[c * 9 + k]) * in / out; one = fmax(one, v); s += v; } sum = fmax(sum, s + fabs(b[c]) / out / 32768); }
	for (d.sh = 0; d.sh < 24 && one * (2 << d.sh) < 32767 && sum * (2 << d.sh) < 65000; d.sh++) ;	/* nine products of 16 bits stay in 32 */
	for (int c = 0; c < C; c++) {
		for (int k = 0; k < 9; k++) ((s16 *)(hb + d.w))[k * C + c] = s16_of(w[c * 9 + k] * in / out * (1 << d.sh));
		((s32 *)(hb + d.b))[c] = s32_of(b[c] / out * (1 << d.sh)) + (1 << d.sh >> 1);
	}
	return d;
}

static const float *seen_max;
static float unit_of(int i) { return seen_max[i] * 1.5f / 32767; }		/* half as much again as was ever seen */
static int q_of(int i) { int q = 11; while (q > -4 && seen_max[i] * 1.5f * (q >= 0 ? 1 << q : 1.0f / (1 << -q)) > 32767) q--; return q; }	/* the same as a power of two, at most 11 */

static float *floats(const struct tensor *t) { float *x = need(4 * t->n); memcpy(x, t->d, 4 * t->n); return x; }
static float *turned(const struct tensor *t, int in, int out) { float *x = need(4 * t->n); for (int c = 0; c < out; c++) for (int r = 0; r < in; r++) x[(size_t)c * in + r] = at(t->d, (long)r * out + c); return x; }	/* [in][out] -> [out][in] */

void hear_convert(const char *tables, const char *from, const char *to)
{
	static struct onnx o; static hdr h; size_t size; const uint8_t *b = map_file(from, &size); char p[600], n[128]; size_t ntab, nmax;
	snprintf(p, sizeof p, "%s/mel.bin", tables); const uint8_t *mel = map_file(p, &ntab);
	snprintf(p, sizeof p, "%s/hear.f32", tables); seen_max = (const float *)map_file(p, &nmax);
	const char *lay; int L = 0;
	onnx_read(&o, b, size);
	for (int i = 0; i < o.nn; i++) if ((lay = strstr(o.node[i].path, "/layers."))) { const int l = atoi(lay + 8) + 1; if (l > L) L = l; }
	const int D = 512, H = 8, K = D / H, C = 256, F = 10, T = 384, P = 768; int V = -1;
	for (int i = 0; i < o.nt; i++) if (!strcmp(o.t[i].name, "ctc_decoder.decoder_layers.0.bias")) V = o.t[i].n - 1;
	if (L != 17 || V < 1 || V > 4000 || ntab != 9472 || nmax != 4u * (H_FRONT + (L + 1) * H_LAYER)) die("not the FastConformer this is made for (%d layers, %d pieces)", L, V);
	hcap = 130 << 20; hb = need(hcap); hat = 0;
	h.magic = 0x32545453; h.D = D; h.H = H; h.L = L; h.nmel = 80; h.C = C; h.vocab = V; h.tmax = T; h.P = P;
	room(sizeof h);
	/* the tables of the first step, sound -> 80 bands: the same for every NeMo model of this kind */
	const u32 was = 10496, now = room(ntab), move = now - was; memcpy(hb + now, mel, ntab);
	h.win = 10496 + move; h.tw = 12160 + move; h.rev = 14208 + move; h.band = 14464 + move; h.melw = 14848 + move; h.lg = 16896 + move; h.sig = 17920 + move; h.ex = 18944 + move;
	/* the word pieces */
	snprintf(p, sizeof p, "%.*stokens.txt", (int)(strrchr(from, '/') ? strrchr(from, '/') + 1 - from : 0), from);
	size_t nt; const char *t = (const char *)map_file(p, &nt), *e = t + nt; h.pieces = room(4 * (V + 1)); u32 at_ = 0; char *text = need(nt);
	for (int i = 0; i <= V; i++) {
		const char *nl = t < e ? memchr(t, '\n', e - t) : NULL, *sp = nl ? nl : e; if (t >= e) die("tokens.txt has %d pieces, not %d", i, V + 1);
		while (sp > t && *sp != ' ') sp--;
		if (atoi(sp + 1) != i) die("tokens.txt: piece %d is not in its place", i);
		((u32 *)(hb + h.pieces))[i] = at_;
		if (i == V || *t == '<') sp = t;					/* <unk>, <blk> */
		while (t < sp) if (!memcmp(t, "\xe2\x96\x81", 3)) text[at_++] = ' ', t += 3; else text[at_++] = *t++;
		t = nl ? nl + 1 : e;
	}
	h.text = room(at_ + 8); memcpy(hb + h.text, text, at_); free(text);
	/* sound in, an eighth of the frames out */
	const float U0 = unit_of(H_C0), U2 = unit_of(H_C2), U3 = unit_of(H_C3), U5 = unit_of(H_C5), U6 = unit_of(H_C6), mel_unit = 1.f / 2048;
#define X(l) unit_of(H_FRONT + (l) * H_LAYER + H_X)
#define ENC(i, k) (snprintf(n, sizeof n, "encoder.pre_encode.conv.%d.%s", i, k), n)
	{ float *w = floats(named(&o, ENC(0, "weight"), C * 9)), *c = floats(named(&o, ENC(0, "bias"), C)); h.s0 = make_dw(w, c, C, mel_unit, U0); free(w); free(c); }
	{ float *w = floats(named(&o, ENC(2, "weight"), C * 9)), *c = floats(named(&o, ENC(2, "bias"), C)); h.s2 = make_dw(w, c, C, U0, U2); free(w); free(c); }
	{ float *w = floats(named(&o, ENC(3, "weight"), C * C)), *c = floats(named(&o, ENC(3, "bias"), C)); h.s3 = make_fc(w, c, C, C, 1, U2, flat(U3, C)); free(w); free(c); }
	{ float *w = floats(named(&o, ENC(5, "weight"), C * 9)), *c = floats(named(&o, ENC(5, "bias"), C)); h.s5 = make_dw(w, c, C, U3, U5); free(w); free(c); }
	{ float *w = floats(named(&o, ENC(6, "weight"), C * C)), *c = floats(named(&o, ENC(6, "bias"), C)); h.s6 = make_fc(w, c, C, C, 1, U5, flat(U6, C)); free(w); free(c); }
	{	/* its inputs come band by band here, channel by channel there */
		float *w = turned(of_node(&o, "/pre_encode/out/MatMul", (long)C * F * D), C * F, D), *z = need((size_t)C * F * D * 4), *c = floats(named(&o, "encoder.pre_encode.out.bias", D));
		for (int d = 0; d < D; d++) for (int f = 0; f < F; f++) for (int k = 0; k < C; k++) z[((size_t)d * F + f) * C + k] = w[((size_t)d * C + k) * F + f];
		h.so = make_fc(z, c, D, C * F, 1, U6, flat(X(0), D)); free(w); free(z); free(c);
	}
	for (int i = 0; i < L; i++) {
		layer *l = h.l + i; const int base = H_FRONT + i * H_LAYER; const double x = X(i);
#define U(m) unit_of(base + (m))
#define PATH(k) (snprintf(p, sizeof p, "/layers.%d/%s", i, k), p)
#define NAME(k) (snprintf(n, sizeof n, "encoder.layers.%d.%s", i, k), n)
#define NORM(k, out) ({ const struct tensor *g_ = named(&o, NAME(k ".weight"), D), *b_ = named(&o, NAME(k ".bias"), D); make_norm(g_, b_, D, x, out); })
#define FF(which, a, c, nm, shl, qi, ni) { \
		const int q = q_of(base + (qi)); const float ua = q >= 0 ? 1.f / (1 << q) : (float)(1 << -q); \
		l->nm = NORM("norm_" which, U(ni)); l->shl = 11 - q; \
		{ float *w_ = turned(of_node(&o, PATH(which "/linear1/MatMul"), 4L * D * D), D, 4 * D), *b_ = floats(named(&o, NAME(which ".linear1.bias"), 4 * D)); l->a = make_fc(w_, b_, 4 * D, D, 1, U(ni), flat(ua, 4 * D)); free(w_); free(b_); } \
		{ float *w_ = turned(of_node(&o, PATH(which "/linear2/MatMul"), 4L * D * D), 4 * D, D), *b_ = floats(named(&o, NAME(which ".linear2.bias"), D)); l->c = make_fc(w_, b_, D, 4 * D, .5, ua, flat(x, D)); free(w_); free(b_); } }
		FF("feed_forward1", f1a, f1b, n1, sh1, H_A1, H_N1)
		/* attention */
		const float uq = U(H_Q), uk = U(H_K), uv = U(H_V), un = U(H_N2);
		l->n2 = NORM("norm_self_att", un);
#define ATT(k, un_, to_) ({ float *w_ = turned(of_node(&o, PATH("self_attn/linear_" k "/MatMul"), (long)D * D), D, D), *b_ = floats(named(&o, NAME("self_attn.linear_" k ".bias"), D)); const fc f_ = make_fc(w_, b_, D, D, 1, un_, flat(to_, D)); free(w_); free(b_); f_; })
		l->q = ATT("q", un, uq); l->k = ATT("k", un, uk); l->v = ATT("v", un, uv); l->o = ATT("out", U(H_AV), x);
		for (int k = 0; k < 2; k++) {
			const struct tensor *u = named(&o, k ? NAME("self_attn.pos_bias_v") : NAME("self_attn.pos_bias_u"), D);
			const u32 r = room(2 * D); *(k ? &l->bv : &l->bu) = r;
			for (int d = 0; d < D; d++) ((s16 *)(hb + r))[d] = s16_of(at(u->d, d) / uq);
		}
		{	/* where a frame lies from another, seen by each head: column c is tmax - 1 - c frames back */
			float *w = turned(of_node(&o, PATH("self_attn/linear_pos/MatMul"), (long)D * D), D, D), *full = need((size_t)H * P * K * 4), top;
			for (int c = 0; c < P; c++) {
				static double pe[512]; const int pos = T - 1 - c;
				for (int d = 0; d < D; d += 2) { const double a = pos * exp(-log(10000.) * d / D); pe[d] = sin(a); pe[d + 1] = cos(a); }
				for (int d = 0; d < D; d++) { double s = 0; for (int e_ = 0; e_ < D; e_++) s += w[(size_t)d * D + e_] * pe[e_]; full[((size_t)(d / K) * P + c) * K + d % K] = s; }
			}
			l->pos = room((size_t)H * P * K); l->pmul = room(2 * H * P);
			top = pack(full, H * P, K, flat(1, H * P), hb + l->pos, (s16 *)(hb + l->pmul));
			l->fac = uq * uk / sqrt(K) * 16; l->fbd = uq * top / sqrt(K) * 16; l->fav = uv / U(H_AV);
			free(w); free(full);
		}
		/* the convolution: the gates of the first step in units of 1/2048, what they let through in its own */
		{
			const int q = q_of(base + H_DW); const float ud = q >= 0 ? 1.f / (1 << q) : (float)(1 << -q); static float half[1024];
			l->n3 = NORM("norm_conv", U(H_N3)); l->shc = 11 - q;
			for (int c = 0; c < 2 * D; c++) half[c] = c < D ? U(H_GLU) : 1.f / 2048;
			float *w = floats(named(&o, NAME("conv.pointwise_conv1.weight"), 2L * D * D)), *c = floats(named(&o, NAME("conv.pointwise_conv1.bias"), 2 * D)); l->c1 = make_fc(w, c, 2 * D, D, 1, U(H_N3), half); free(w); free(c);
			int k = 0; PATH("conv/depthwise_conv/Conv"); while (k < o.nn && strcmp(o.node[k].path, p)) k++; if (k == o.nn) die("%s is not in the file", p);
			const struct tensor *wt = named(&o, o.node[k].w, 9 * D), *bt = wt + 1; if (bt >= o.t + o.nt || bt->n != D) die("%s has no bias beside it", p);
			w = floats(wt); c = floats(bt); l->dw = make_dw(w, c, D, U(H_GLU), ud); free(w); free(c);
			w = floats(named(&o, NAME("conv.pointwise_conv2.weight"), (long)D * D)); c = floats(named(&o, NAME("conv.pointwise_conv2.bias"), D)); l->c2 = make_fc(w, c, D, D, 1, ud, flat(x, D)); free(w); free(c);
		}
		FF("feed_forward2", f2a, f2b, n4, sh2, H_A2, H_N4)
		l->n5 = NORM("norm_out", X(i + 1)); l->wq = l->wp = 1;
		printf("%d\n", (i + 1) * 95 / L); fflush(stdout);
	}
	{ float *w = floats(named(&o, "ctc_decoder.decoder_layers.0.weight", (long)(V + 1) * D)), *c = floats(named(&o, "ctc_decoder.decoder_layers.0.bias", V + 1)); h.head = make_fc(w, c, V + 1, D, 1, X(L), flat(unit_of(H_HEAD), V + 1)); free(w); free(c); }
	h.size = hat; memcpy(hb, &h, sizeof h);
	FILE *out = fopen(to, "wb"); if (!out || fwrite(hb, hat, 1, out) != 1 || fclose(out)) die("%s: cannot be written: is the phone full?", to);
	printf("100\n");
}
