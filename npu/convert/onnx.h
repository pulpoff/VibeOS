/* SPDX-License-Identifier: GPL-3.0-or-later */
/* onnx.h: what hear.c and say.c share: files, and just enough of ONNX to find a model's numbers */
#pragma once
#include <fcntl.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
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
static inline uint8_t s8_of(double v) { v = nearbyint(v); return (uint8_t)(int)((v > 127 ? 127 : v < -127 ? -127 : v) + 128); }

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
