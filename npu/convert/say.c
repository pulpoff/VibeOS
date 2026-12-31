/* SPDX-License-Identifier: GPL-3.0-or-later */
/* say.c: tiny-voca, a voice of 4.5 million numbers (model.onnx, as its makers publish it) -> the speaking engine's file (../speech/sayfile.h).
 *
 * Weights become 8 bits, a scale for each output; everything between them is 16-bit integers.  Their units were measured on forty sentences and
 * lie in tables/say-LANGUAGE.f64: one for each stack of layers (text, pitch, sound), the last output, two in the part that says how long a sound
 * lasts and its two powers of two; then for each layer queries, keys, values, the two norms, the convolution, a power of two. */
#include "convert.h"
#include "../speech/sayfile.h"
#include "onnx.h"

enum { C = 192, FF = 640, LAYERS = 11, UNITS = 8 + 7 * LAYERS };
static struct onnx o;
static uint8_t file[8 << 20]; static u32 at_;
static u32 put(const void *p, size_t n) { const u32 to = at_; if (to + n + 128 > sizeof file) die("the voice is larger than thought"); memcpy(file + to, p, n); at_ = (to + n + 127) & ~127u; return to; }
static s16 s16_of(double v) { v = nearbyint(v); return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }
static s32 s32_of(double v) { v = nearbyint(v); return v > 2147483647. ? 2147483647 : v < -2147483647. ? -2147483647 : (s32)v; }
static const struct tensor *part(const char *a, const char *b, long n) { char p[96]; if (snprintf(p, sizeof p, "model.%s.%s", a, b) >= (int)sizeof p) die("%s", a); return named(&o, p, n); }
static const struct tensor *product(const char *a, const char *b, long n) { char p[96]; if (snprintf(p, sizeof p, "/%s%s%s/MatMul", a, *b ? "/" : "", b) >= (int)sizeof p) die("%s", a); return of_node(&o, p, n); }
static int power(double largest, int most) { const int s = floor(log2(32767 / largest)); return s < most ? s : most; }

/* w(output, input) = d[input * step_i + output * step_o]; `unit`: one for each output, or one for all */
static fc make_fc(const float *d, long step_o, long step_i, const struct tensor *b, int n, int k, double in, const double *unit, int one)
{
	const int n32 = (n + 31) & ~31, k4 = (k + 3) & ~3; fc f = { .k = k4, .n = n32, .wide = 1 };
	static uint8_t w[FF * FF * 2]; static s16 mul[FF]; static s32 bias[FF]; static double m[FF]; double top = 0;
	memset(w, 128, (size_t)n32 * k4); memset(mul, 0, sizeof mul); memset(bias, 0, sizeof bias);
	for (int c = 0; c < n; c++) {
		double s = 1e-9;
		for (int r = 0; r < k; r++) s = fmax(s, fabs((double)at(d, c * step_o + r * step_i)));
		s /= 127; m[c] = s / unit[one ? 0 : c]; top = fmax(top, m[c]);
		for (int r = 0; r < k; r++) w[c / 32 * 32 * k4 + 32 * (r & ~3) + 4 * (c % 32) + (r & 3)] = s8_of(at(d, c * step_o + r * step_i) / s);
		bias[c] = s32_of(at(b->d, c) / unit[one ? 0 : c]);
	}
	for (int c = 0; c < n; c++) mul[c] = s16_of(fmin(m[c] / top * 32768, 32767));
	f.w = put(w, (size_t)n32 * k4); f.mul = put(mul, 2 * n32); f.bias = put(bias, 4 * n32); f.f = in * top / 16;
	return f;
}
static fc matrix(const char *a, const char *b, int k, int n, double in, const double *unit, int one)
{
	char p[400]; snprintf(p, sizeof p, "%s%s%s", a, *b ? "." : "", b);
	return make_fc(product(a, b, (long)n * k)->d, 1, n, part(p, "bias", n), n, k, in, unit, one);
}
static norm make_norm(const char *a, const char *b, int n, double in, double out)
{
	char p[400]; s16 g[C]; s32 c[C]; double top = 0; snprintf(p, sizeof p, "%s.%s", a, b);
	const struct tensor *w = part(p, "weight", n), *v = part(p, "bias", n); norm r = { .eps = 1e-5 / (in * in) };
	for (int i = 0; i < n; i++) top = fmax(top, fabs(at(w->d, i) / out / 1024));
	r.sh = power(top, 14);
	for (int i = 0; i < n; i++) g[i] = s16_of(at(w->d, i) / out / 1024 * (1 << r.sh)), c[i] = s32_of(at(v->d, i) / out);
	r.g = put(g, 2 * n); r.b = put(c, 4 * n); return r;
}
static triple make_triple(const char *a, double out)		/* three numbers in steps of 1/4096 times a matrix */
{
	const struct tensor *w = product(a, "", 3 * C), *b = part(a, "bias", C); static s16 q[3 * C]; static s32 c[C]; double top = 0; triple t;
	for (int i = 0; i < 3 * C; i++) top = fmax(top, fabs(at(w->d, i) / 4096 / out));
	t.sh = power(top, 15);
	for (int i = 0; i < 3 * C; i++) q[i] = s16_of(at(w->d, i) / 4096 / out * (1 << t.sh));
	for (int i = 0; i < C; i++) c[i] = s32_of(at(b->d, i) / out * (1 << t.sh) + (1 << t.sh >> 1));
	t.w = put(q, sizeof q); t.b = put(c, sizeof c); return t;
}
static dw make_conv(const char *a, double in, double out)	/* seven frames, in the middle of nine */
{
	const struct tensor *w = part(a, "depthwise.weight", 7 * C), *b = part(a, "depthwise.bias", C); static s16 q[9 * C]; static s32 c[C]; double top = 0, sum = 0; dw d;
	memset(q, 0, sizeof q);
	for (int i = 0; i < C; i++) { double s = 0; for (int k = 0; k < 7; k++) { const double v = fabs(at(w->d, 7 * i + k) * in / out); top = fmax(top, v); s += v; } sum = fmax(sum, s); }
	d.sh = floor(log2(fmin(32767 / top, 64000 / sum))); if (d.sh > 15) d.sh = 15;
	for (int i = 0; i < C; i++) { for (int k = 0; k < 7; k++) q[(k + 1) * C + i] = s16_of(at(w->d, 7 * i + k) * in / out * (1 << d.sh)); c[i] = s32_of(at(b->d, i) / out * (1 << d.sh) + (1 << d.sh >> 1)); }
	d.w = put(q, sizeof q); d.b = put(c, sizeof c); return d;
}
static u32 rows(const char *name, long n, double unit)
{
	static s16 q[128 * C]; if (n > 128 * C) die("%s: too many rows", name);
	const struct tensor *t = part(name, "weight", n); for (long i = 0; i < n; i++) q[i] = s16_of(at(t->d, i) / unit);
	return put(q, 2 * n);
}
static u32 table_of(double (*f)(double))			/* 256 values, then the steps between them */
{
	s16 v[257], t[512]; for (int i = 0; i <= 256; i++) v[i] = s16_of(f(i));
	for (int i = 0; i < 256; i++) t[i] = v[i], t[256 + i] = v[i + 1] - v[i];
	return put(t, sizeof t);
}
static double normal(double i) { return fmin(16384 * (1 + erf((i * 256 - 32768) / 2048 / sqrt(2))), 32767); }
static double decay(double i) { return fmin(32768 * exp(-i / 16), 32767); }
static double lifter(int i) { return i ? 1 / (1 + i / 4.) : 2; }

void say_convert(const char *tables, const char *language, const char *from, const char *to)
{
	static const struct { const char *name; int layers; } stack[3] = { { "encoder", 4 }, { "prosody_stack", 2 }, { "acoustic_stack", 5 } };
	char p[600], n[96]; size_t size, units; double u[UNITS]; const uint8_t *b = map_file(from, &size); voice v = { .magic = 0x32535454, .nvoice = 2 }; int l = 0;
	snprintf(p, sizeof p, "%s/say-%s.f64", tables, language); const void *t = map_file(p, &units); if (units != sizeof u) die("%s: wrong size", p); memcpy(u, t, sizeof u);
	onnx_read(&o, b, size); at_ = (sizeof v + 127) & ~127u;
	for (int i = 0; i < o.nt; i++) if (!strcmp(o.t[i].name, "model.tokens.weight")) v.nvoc = o.t[i].dim[0];
	v.lang = !strcmp(language, "ru"); v.vowel = v.lang ? 53 : 43;
	if (v.nvoc != (v.lang ? 61 : 76)) die("not the voice this is made for (%d sounds)", v.nvoc);
	const double enc = u[0], pro = u[1], aco = u[2], last = u[3], e1 = ldexp(1, (int)u[6] - 11), e2 = ldexp(1, (int)u[7] - 11), one = 8 / 32767., gain = 32 / 32767., pitch[3] = { 4 / 32767., 60 / 32767., 8 / 32767. };
	v.tok = rows("tokens", (long)v.nvoc * C, enc); v.str = rows("stress", 3 * C, enc); v.voi = rows("voices", 2 * C, enc); v.fvoi = rows("frame_voices", 2 * C, pro);
	v.phi = table_of(normal); v.ex = table_of(decay);
	v.sd = one; for (int i = 0; i < 3; i++) v.sp[i] = pitch[i]; v.sceh = v.scen = gain;
	v.pos = make_triple("frame_position", pro); v.proj = make_triple("prosody_projection", aco);
	v.nen = make_norm("encoder", "norm", C, enc, pro); v.npr = make_norm("prosody_stack", "norm", C, pro, aco); v.nac = make_norm("acoustic_stack", "norm", C, aco, last);
	v.dn1 = make_norm("duration", "norm1", 128, e1, u[4]); v.dn2 = make_norm("duration", "norm2", 128, e2, u[5]);
	/* how long: three neighbours side by side */
	for (int i = 0; i < 2; i++) {
		const int d = i ? 128 : C; snprintf(n, sizeof n, "duration.conv%d", i + 1);
		const struct tensor *w = part(n, "weight", 128L * d * 3); float *x = need(4L * 128 * d * 3);
		for (int c = 0; c < 128; c++) for (int j = 0; j < 3; j++) for (int r = 0; r < d; r++) x[c * 3 * d + j * d + r] = at(w->d, ((long)c * d + r) * 3 + j);
		*(i ? &v.dc2 : &v.dc1) = make_fc(x, 3 * d, 1, part(n, "bias", 128), 128, 3 * d, i ? u[4] : pro, i ? &e2 : &e1, 1); free(x);
	}
	v.ds1 = u[6]; v.ds2 = u[7];
	v.dout = matrix("duration", "out", 128, 2, u[5], &one, 1); v.phead = matrix("prosody_head", "", C, 3, aco, pitch, 0);
	double f[98]; for (int i = 0; i < 98; i++) f[i] = i < 80 ? 1 / 2048. / lifter(i) : i < 96 ? 1 / 2048. / lifter(i - 79) : gain;
	v.harm = make_fc(product("harmonic", "", 98 * C)->d, 1, 98, named(&o, "model.vocoder.harmonic.bias", 98), 98, C, last, f, 0);
	for (int i = 0; i < 36; i++) f[i] = i < 32 ? 1 / 2048. / lifter(i) : gain;
	v.noise = make_fc(product("noise", "", 36 * C)->d, 1, 36, named(&o, "model.vocoder.noise.bias", 36), 36, C, last, f, 0);
	for (int s = 0; s < 3; s++) for (int i = 0; i < stack[s].layers; i++, l++) {
		const double *q = u + 8 + 7 * l, x = u[s], s4 = ldexp(1, (int)q[6] - 11); block *k = v.b + l; static double each[3 * C];
		char g[96]; snprintf(g, sizeof g, "%s.blocks.%d", stack[s].name, i); snprintf(n, sizeof n, "%s/blocks.%d", stack[s].name, i);
#define FC(name, ks, ns, in, out, one_) ({ char w_[128], b_[128]; snprintf(w_, sizeof w_, "%s", name); for (char *z = w_; *z; z++) if (*z == '.') *z = '/'; snprintf(b_, sizeof b_, "%s.%s", g, name); \
		make_fc(product(n, w_, (long)(ks) * (ns))->d, 1, ns, part(b_, "bias", ns), ns, ks, in, out, one_); })
		for (int c = 0; c < 3 * C; c++) each[c] = q[c / C];
		k->n1 = make_norm(g, "norm1", C, x, q[3]); k->qkv = FC("attention.qkv", C, 3 * C, q[3], each, 0); k->fac = 2 * q[0] * 2 * q[1] / sqrt(48) * 4096 / 256;
		k->out = FC("attention.out", C, C, q[2], &x, 1); k->n2 = make_norm(g, "norm2", C, x, q[4]); k->dw = make_conv(g, q[4], q[5]);
		k->ex = FC("expand", C, FF, q[5], &s4, 1); k->shl = q[6]; k->pr = FC("project", FF, C, s4, &x, 1); k->wide = 1;
	}
	v.size = at_; memcpy(file, &v, sizeof v);
	FILE *out = fopen(to, "wb"); if (!out || fwrite(file, at_, 1, out) != 1 || fclose(out)) die("%s: cannot be written: is the phone full?", to);
}
