/* SPDX-License-Identifier: GPL-3.0-or-later */
/* measure.c: how large each inner quantity of the hearing model becomes on real speech, for convert/tables/hear.f32.
 *   measure MODEL.onnx TABLES sound.wav ...
 * It converts the model with the values there are, runs it, and writes what it saw; what ran into its limit is given four times the room.  Again, until
 * nothing changes: three or four rounds from nothing.  Then half as much room again stays free (unit_of() in convert/hear.c). */
#define STT_TAP
#include "../speech/hear.c"
#include "../convert/convert.h"
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
u64 stt_clock(void) { return 0; }
static const char *const names[2][16] = { H_NAMES }; static int top[H_FRONT + 25 * H_LAYER];
static void see(const char *name, int l, const s16 *x, int m, int ld, int n)
{
	int k = -1;
	if (!strcmp(name, "x0") || (*name == 'r' && name[1] >= '1' && name[1] <= '4' && !name[2])) k = H_FRONT + l * H_LAYER + H_X;
	else if (!strcmp(name, "norm_out")) k = H_FRONT + (l + 1) * H_LAYER + H_X;
	else for (int f = 0; f < 2 && k < 0; f++) for (int i = 0; i < 16; i++) if (names[f][i] && !strcmp(names[f][i], name)) { k = f ? H_FRONT + l * H_LAYER + i : i; break; }
	for (int i = 0; k >= 0 && i < m; i++) for (int j = 0; j < n; j++) { const int v = abs(x[i * ld + j]); if (v > top[k]) top[k] = v; }
}
void stt_tap(const char *name, int l, const s16 *x, int m, int ld, int n) { see(name, l, x, m, ld, n); }
static const void *map(const char *p, size_t *n) { struct stat st; const int f = open(p, O_RDONLY); if (f < 0 || fstat(f, &st)) { perror(p); exit(1); } *n = st.st_size; const void *m = mmap(0, *n, PROT_READ, MAP_PRIVATE, f, 0); close(f); return m; }
static int q_of(float seen) { int q = 11; while (q > -4 && seen * 1.5f * (q >= 0 ? 1 << q : 1.0f / (1 << -q)) > 32767) q--; return q; }	/* as in convert/hear.c */

int main(int c, char **v)
{
	static float seen[H_FRONT + 25 * H_LAYER]; char p[600], bin[600]; const int L = 17, n = H_FRONT + (L + 1) * H_LAYER;
	if (c < 4) return fprintf(stderr, "usage: measure model.onnx TABLES sound.wav ...\n"), 1;
	snprintf(p, sizeof p, "%s/hear.f32", v[2]); snprintf(bin, sizeof bin, "%s/measure.tmp", v[2]);
	FILE *f = fopen(p, "rb"); if (!f || (int)fread(seen, 4, n, f) != n) { for (int i = 0; i < n; i++) seen[i] = i < H_FRONT ? 100 : 20; } if (f) fclose(f);
	for (int round = 1; round <= 8; round++) {
		f = fopen(p, "wb"); fwrite(seen, 4, n, f); fclose(f);
		fflush(stdout); if (!fork()) { freopen("/dev/null", "w", stdout); hear_convert(v[2], v[1], bin); _exit(0); } int st; extern pid_t wait(int *); wait(&st); if (st) return 1;
		size_t sz; const void *file = map(bin, &sz); static stt S; void *work = mmap(0, stt_plan(&S, file, 0), PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0); stt_plan(&S, file, work);
		static char text[1 << 14]; memset(top, 0, sizeof top); int full = 0; float worst = 0;
		for (int i = 3; i < c; i++) {
			size_t ws, o = 12; const u8 *w = map(v[i], &ws); while (o + 8 <= ws && memcmp(w + o, "data", 4)) { u32 l; memcpy(&l, w + o + 4, 4); o += 8 + ((l + 1) & ~1u); }
			int k = (ws - o - 8) / 2; if (k > (int)S.h->tmax * 1280) k = S.h->tmax * 1280;
			stt_run(&S, (const s16 *)(w + o + 8), k, 1, text, sizeof text); if (round == 8 || c < 14) printf("  %s\n", text); munmap((void *)w, ws);
		}
		for (int i = 0; i < n; i++) {
			const int k = i < H_FRONT ? -1 : (i - H_FRONT) % H_LAYER; if ((i < H_FRONT && i > H_HEAD) || k > H_A2 || (i >= H_FRONT + L * H_LAYER && k)) { seen[i] = 1; continue; }
			const int q = q_of(seen[i]); const float unit = k == H_A1 || k == H_A2 || k == H_DW ? ldexpf(1, -q) : seen[i] * 1.5f / 32767, now = top[i] >= 32700 ? seen[i] * 4 : fmaxf(top[i] * unit, 1e-6f);
			full += top[i] >= 32700; worst = fmaxf(worst, fabsf(log2f(now / seen[i]))); seen[i] = now;
		}
		printf("round %d: %d at their limit, the largest change %.2f times\n", round, full, exp2f(worst)); munmap((void *)file, sz);
		if (!full && worst < .1f) break;
	}
	f = fopen(p, "wb"); fwrite(seen, 4, n, f); fclose(f); unlink(bin); return 0;
}
