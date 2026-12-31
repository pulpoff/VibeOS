/* SPDX-License-Identifier: GPL-3.0-or-later */
/* main.c: lfm3 FILE [options] "prompt" : answers one chat message greedily.  Tests: -p perplexity of token files, -r greedy choices against reference texts */
#define _DEFAULT_SOURCE
#include "llm.h"
#include "tok.h"
#include "draft.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

int main(int argc, char **argv)
{
	const char *ppl = NULL, *ref = NULL, *file = argc > 1 ? argv[1] : "", *msg = NULL, *sys = NULL, *state = NULL, *pic = NULL;
	int from = 0, count = 0, dblock = 0, dnodes = 0, dvocab = 0, hide = 0; const char *dfile = NULL;
	int ctx = 2048, max = 200, think = 0, ids = 0, same = 0, fd = open(file, O_RDONLY), chunk = ROWS;
	struct stat st;
	static char text[1 << 16];
	static int32_t t[1 << 16];

	for (int i = 2; i < argc; i++)
		if (!strcmp(argv[i], "-p")) ppl = argv[++i];
		else if (!strcmp(argv[i], "-x")) same = atoi(argv[++i]);	/* with -p */
		else if (!strcmp(argv[i], "-r")) ref = argv[++i];
		else if (!strcmp(argv[i], "-c")) ctx = (atoi(argv[++i]) + 31) & ~31;
		else if (!strcmp(argv[i], "-n")) max = atoi(argv[++i]);
		else if (!strcmp(argv[i], "-b")) chunk = atoi(argv[++i]);
		else if (!strcmp(argv[i], "-I")) pic = argv[++i];	/* a picture: rows of H floats (eye.py) */
		else if (!strcmp(argv[i], "-t")) think = 1;
		else if (!strcmp(argv[i], "-i")) ids = 1;
		else if (!strcmp(argv[i], "-S")) { sys = argv[++i]; state = argv[++i]; }	/* fixed beginning, file for its state */
		else if (!strcmp(argv[i], "-q")) { msg = argv[++i]; from = atoi(argv[++i]); count = atoi(argv[++i]); }	/* questions, one a line */
		else if (!strcmp(argv[i], "-D")) { dfile = argv[++i]; dblock = atoi(argv[++i]); dnodes = atoi(argv[++i]); dvocab = atoi(argv[++i]); hide = atoi(argv[++i]); }	/* drafter: file, block, nodes, columns, hide the prompt */
		else msg = argv[i];
	if (fd < 0 || fstat(fd, &st) || (!ppl && !msg && !ref)) {
		fprintf(stderr, "usage: lfm3 FILE [-n tokens] [-c context] [-b rows] [-t] [-i] \"message\" | -p tokens.bin | -r reference.bin\n");
		return 1;
	}
	const uint8_t *f = mmap(NULL, st.st_size, PROT_READ, MAP_SHARED, fd, 0);
	const struct file_head *h = (const void *)f;
	if (f == MAP_FAILED || memcmp(h->magic, "LFM3Q4\0\1", 8)) return 2;
	const void *tok = f + h->tok;
	const int32_t *order = (const int32_t *)(f + h->order);
	size_t n = llm_size(ctx);
	void *work = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
	llm *m = llm_init(work, &(struct weights){ { f }, { 0 }, 1 }, ctx);
	if (getenv("SIGNS")) { int g = open(getenv("SIGNS"), O_RDONLY); struct stat z; if (g >= 0 && !fstat(g, &z)) llm_signs(m, mmap(NULL, z.st_size, PROT_READ, MAP_SHARED, g, 0)); }
	if (ppl && !same) {		/* file: sequences of int32 count, columns */
		static float v[128000 + 32];
		int32_t k;
		double sum = 0; int cnt = 0;
		FILE *in = fopen(ppl, "rb");
		while (in && fread(&k, 4, 1, in) == 1 && fread(t, 4, k, in) == (size_t)k) {
			llm_rewind(m);
			for (int i = 0; i < k; i += chunk) {
				int c = k - i < chunk ? k - i : chunk;
				if (!llm_forward(m, t + i, NULL, c, 0, 0)) return 3;
				for (int r = 0; r < c && i + r + 1 < k; r++, cnt++) {
					double z = 0; float mx = -1e30f;
					llm_logits(m, r, v);
					for (uint32_t j = 0; j < h->vocab; j++) mx = v[j] > mx ? v[j] : mx;
					for (uint32_t j = 0; j < h->vocab; j++) z += exp(v[j] - mx);
					sum -= v[t[i + r + 1]] - mx - log(z);
				}
				llm_commit(m, NULL, c);
			}
			printf("%d tokens, nll %.4f, perplexity %.3f\n", cnt, sum / cnt, exp(sum / cnt)); fflush(stdout);
		}
		return 0;
	}
	if (same) {			/* N tokens, then 8 more fed as a batch, one by one and as a tree with wrong branches: equal numbers? */
		static float v[128000 + 32];
		int32_t k, all[64]; uint32_t got[3][9]; int8_t par[17]; uint8_t path[8];
		FILE *in = fopen(ppl, "rb");
		int c = 0;
		while (in && fread(&k, 4, 1, in) == 1 && fread(t + c, 4, k, in) == (size_t)k) c += k;
		for (int way = 0; way < 3; way++) {
			llm_rewind(m);
			for (int i = 0; i < same; i += k) { k = same - i < chunk ? same - i : chunk; llm_forward(m, t + i, NULL, k, 0, 0); llm_commit(m, NULL, k); }
			for (int i = 0; i < 8; i++) { all[2 * i] = t[same + i]; all[2 * i + 1] = 1000 + i; par[2 * i] = i ? 2 * i - 2 : -1; par[2 * i + 1] = 2 * i; path[i] = 2 * i; }
			if (way == 0) llm_forward(m, t + same, NULL, 8, 0, 0);
			if (way == 2) llm_forward(m, all, par, 16, 0, 0);
			for (int i = 0; i < 9; i++) {
				if (i == 8 || way == 1) {
					if (i == 8 && way != 1) llm_commit(m, way ? path : NULL, 8);
					llm_forward(m, t + same + i, NULL, 1, 0, 0);
				}
				llm_logits(m, i == 8 || way == 1 ? 0 : way == 2 ? 2 * i : i, v);
				got[way][i] = 2166136261u;
				for (uint32_t j = 0; j < h->vocab; j++) { union { float f; uint32_t u; } x = { v[j] }; got[way][i] = (got[way][i] ^ x.u) * 16777619u; }
				if (way == 1 || i == 8) llm_commit(m, NULL, 1);
			}
		}
		for (int i = 0; i < 9; i++) printf("%08x %08x %08x %s\n", got[0][i], got[1][i], got[2][i], got[0][i] == got[1][i] && got[0][i] == got[2][i] ? "equal" : "DIFFERENT");
		return 0;
	}
	if (ref) {			/* file: sequences of int32 total, prompt length, columns.  The text is fed as it is; up to the first
					 * other choice this equals free running, since rows and batches give the same numbers */
		int32_t k[2]; int eq = 0, all = 0, full = 0, seqs = 0;
		FILE *in = fopen(ref, "rb");
		while (in && fread(k, 4, 2, in) == 2 && fread(t, 4, k[0], in) == (size_t)k[0]) {
			int first = -1, ok = 0; double a = now();
			llm_rewind(m);
			for (int i = 0; i < k[0]; i += chunk) {
				int c = k[0] - i < chunk ? k[0] - i : chunk;
				if (!llm_forward(m, t + i, NULL, c, 2, 0)) return 3;
				for (int r = 0; r < c; r++)
					if (i + r + 1 >= k[1] && i + r + 1 < k[0]) {
						if (llm_best(m, r) == t[i + r + 1]) ok++;
						else if (first < 0) first = i + r + 1 - k[1];
					}
				llm_commit(m, NULL, c);
			}
			printf("text %d: %d of %d choices equal, first other one at %d, %.1f s\n", seqs++, ok, k[0] - k[1], first, now() - a); fflush(stdout);
			eq += ok; all += k[0] - k[1]; full += first < 0;
		}
		printf("%d of %d choices equal (%.2f %%), %d of %d texts identical\n", eq, all, 100.0 * eq / all, full, seqs);
		return 0;
	}
	if (sys) {
		static uint8_t keep[40 << 20] __attribute__((aligned(128)));
		int end = tok_special(tok, "<|im_end|>"), q = 0; FILE *in = fopen(state, "rb"); char line[1024]; double z = now();
		if (!in) {
			in = fopen(sys, "r"); strcpy(text, "<|startoftext|>"); size_t l = strlen(text); text[l + fread(text + l, 1, sizeof text - l - 1, in)] = 0; fclose(in);
			int k = tok_encode(tok, text, strlen(text), 1, t, ctx - 1);
			for (int i = 0; i < k; i += 32) { int c = k - i < 32 ? k - i : 32; if (!llm_forward(m, t + i, NULL, c, 0, 0)) return 3; llm_commit(m, NULL, c); }
			llm_save(m, keep); in = fopen(state, "wb"); fwrite(keep, 1, llm_state(m), in); fclose(in);
			printf("fixed part: %d tokens in %.1f s, state %.1f MB\n", k, now() - z, llm_state(m) / 1e6); return 0;
		}
		if (fread(keep, 1, sizeof keep, in) < 1000) return 2;
		fclose(in); in = fopen(msg, "r");
		while (in && fgets(line, sizeof line, in)) {
			if (q++ < from || q > from + count) continue;
			line[strcspn(line, "\n")] = 0; llm_load(m, keep);
			snprintf(text, sizeof text, "<|im_start|>user\n%s<|im_end|>\n<|im_start|>assistant\n%s", line, getenv("TAIL") ? getenv("TAIL") : "<think></think>");
			int k = tok_encode(tok, text, strlen(text), 1, t, 4096), next = 0;
			for (int i = 0; i < k; i += 32) { int c = k - i < 32 ? k - i : 32; if (!llm_forward(m, t + i, NULL, c, i + c == k, 0)) return 3; llm_commit(m, NULL, c); if (i + c == k) next = llm_best(m, c - 1); }
			if (getenv("GAP")) {	/* how much the action's sign leads before the best other word */
				static float v[128000 + 32]; int c = (k - 1) % 32, tc = -1; for (uint32_t j = 0; j < h->vocab; j++) { int len; const char *w = tok_text(tok, order, j, &len); if (len == 11 && !memcmp(w, "<tool_call>", 11)) tc = j; }
				if (tc < 0) { int32_t z[8]; tok_encode(tok, "<tool_call>", 11, 1, z, 8); tc = z[0]; }
				if (getenv("PAIR")) {	/* two words: by how much is the first likelier than the second? */
					char w[64], *n; float g[2]; snprintf(w, sizeof w, "%s", getenv("PAIR")); n = strchr(w, '|'); *n++ = 0; llm_logits(m, c, v);
					for (int e = 0; e < 2; e++) { int32_t z[8]; tok_encode(tok, e ? n : w, strlen(e ? n : w), 1, z, 8); g[e] = v[z[0]]; }
					printf("%.2f\t%s\n", g[0] - g[1], line); fflush(stdout); continue;
				}
				llm_logits(m, c, v); float o = -1e30f; for (uint32_t j = 0; j < h->vocab; j++) if ((int)j != tc && v[j] > o) o = v[j];
				printf("%.2f\t%s\n", v[tc] - o, line); fflush(stdout); continue;
			}
			printf("Q: %s\nA: ", line);
			for (int i = 0; i < max && next != end && !(getenv("NAME") && i > 5 && next == 1); i++) { int len; const char *w = tok_text(tok, order, next, &len); fwrite(w, 1, len, stdout); if (!llm_forward(m, &next, NULL, 1, 1, 0)) break; llm_commit(m, NULL, 1); next = llm_best(m, 0); }
			printf("\n"); fflush(stdout);
		}
		return 0;
	}
	snprintf(text, sizeof text, "<|startoftext|><|im_start|>user\n%s<|im_end|>\n<|im_start|>assistant\n%s", msg, think ? "<think>" : "<think></think>");
	if (dfile) {		/* the same text with guesses: words a pass */
		int k = tok_encode(tok, text, strlen(text), 1, t, ctx - 1), end = tok_special(tok, "<|im_end|>"), mask = tok_special(tok, "<|pad|>"), passes = 0, out = 0, hist[20] = { 0 }; struct stat z; int g = open(dfile, O_RDONLY); fstat(g, &z);
		const void *df = mmap(NULL, z.st_size, PROT_READ, MAP_SHARED, g, 0); size_t sz = draft_size(1024); void *w2 = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0); draft *d = draft_init(w2, df, NULL, 1024, dvocab, mask);
		static int32_t tap[ROWS * 5 * H], tk[32]; int8_t pa[32]; float c5[5] = { 1, 1, 1, 1, 1 }; if (getenv("TAPC")) sscanf(getenv("TAPC"), "%f,%f,%f,%f,%f", c5, c5 + 1, c5 + 2, c5 + 3, c5 + 4);
		llm_taps(m, tap, c5); int32_t *all = malloc(1 << 18), next = 0; double t0, tv = 0, td = 0;
		for (int i = 0; i < k; i += 16) { int c = k - i < 16 ? k - i : 16; llm_forward(m, t + i, NULL, c, i + c == k, 0); if (!hide) draft_context(d, m, NULL, c, 0); llm_commit(m, NULL, c); if (i + c == k) next = llm_best(m, c - 1); }
		if (hide) draft_restart(d, k);
		t0 = now();
		while (out < max && next != end) {
			double a = now(); int n = draft_tree(d, m, next, dblock, dnodes, tk, pa, 0); td += now() - a; a = now(); uint8_t path[32]; int cur = 0, kept = 1; path[0] = 0;
			if (getenv("SHOWTREE")) { for (int i = 0; i < n; i++) { int len; const char *q = tok_text(tok, order, tk[i], &len); fprintf(stderr, "%d<-%d '%.*s'  ", i, pa[i], len, q); } fprintf(stderr, "\n"); }
			if (!llm_forward(m, tk, pa, n, 2, 0)) break;
			tv += now() - a; all[out++] = next;
			for (;;) { int want = llm_best(m, cur), hit = 0; for (int i = 1; i < n; i++) if (pa[i] == cur && tk[i] == want) { hit = i; break; } next = want; if (!hit || want == end) break; path[kept++] = hit; cur = hit; all[out++] = want; }
			draft_context(d, m, path, kept, 0); llm_commit(m, path, kept); passes++; hist[kept]++;
		}
		for (int i = 0; i < out && i < max; i++) { int len; const char *q = tok_text(tok, order, all[i], &len); if (ids) printf("%d ", order[all[i]]); else fwrite(q, 1, len, stdout); }
		printf("\n"); fprintf(stderr, "[%d words in %d passes: %.2f a pass; draft %.0f ms, check %.0f ms; %.1f/s here; passes by words:", out, passes, (double)out / passes, td * 1e3 / passes, tv * 1e3 / passes, out / (now() - t0)); for (int i = 1; i < 17; i++) fprintf(stderr, " %d", hist[i]); fprintf(stderr, "]\n");
		return 0;
	}
	int k = tok_encode(tok, text, strlen(text), 1, t, ctx - 1), end = tok_special(tok, "<|im_end|>"), out = 0;
	if (pic) {		/* the picture's rows before the question */
		int g = open(pic, O_RDONLY), rows = (int)(lseek(g, 0, SEEK_END) / (4 * H)); float *x = malloc((size_t)rows * 4 * H); int32_t *X = malloc((size_t)rows * 4 * H);
		pread(g, x, (size_t)rows * 4 * H, 0);
		for (size_t i = 0; i < (size_t)rows * H; i++) X[i] = (int32_t)(x[i] * 1048576.0f);
		llm_seen(m, X);
		snprintf(text, sizeof text, "<|startoftext|><|im_start|>user\n<|vision_start|>");
		k = tok_encode(tok, text, strlen(text), 1, t, ctx - 1);
		for (int i = 0; i < rows; i++) t[k++] = -1 - i;
		snprintf(text, sizeof text, "<|vision_end|>%s<|im_end|>\n<|im_start|>assistant\n%s", msg, think ? "<think>" : "<think></think>");
		k += tok_encode(tok, text, strlen(text), 1, t + k, ctx - 1 - k);
	}
	double t0 = now(), t1;
	for (int i = 0; i < k; i += chunk) {
		int c = k - i < chunk ? k - i : chunk;
		if (!llm_forward(m, t + i, NULL, c, i + c == k, 0)) return 3;
		llm_commit(m, NULL, c);
		if (i + c == k) t[0] = llm_best(m, c - 1);
	}
	t1 = now();
	memset(&llm_count, 0, sizeof llm_count);
	while (out < max && t[0] != end) {
		int len; const char *s = tok_text(tok, order, t[0], &len);
		if (ids) printf("%d ", order[t[0]]); else fwrite(s, 1, len, stdout);
		fflush(stdout);
		out++;
		if (out == max || !llm_forward(m, t, NULL, 1, 1, 0)) break;
		llm_commit(m, NULL, 1);
		t[0] = llm_best(m, 0);
	}
	if (ids && t[0] == end) printf("%d", order[end]);
	int steps = out > 1 ? out - 1 : 1;
	fprintf(stderr, "\n[%d prompt tokens, %.1f/s; %d tokens, %.1f/s; work buffer %.1f MB; per token %.1f MB weights, %.2f MB caches, %.3f billion multiply-adds]\n",
		k, k / (t1 - t0), out, steps / (now() - t1), n / 1e6, llm_count.weight_bytes / 1e6 / steps, llm_count.cache_bytes / 1e6 / steps, llm_count.macs / 1e9 / steps);
	return 0;
}
