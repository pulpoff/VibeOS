/* SPDX-License-Identifier: GPL-3.0-or-later */
/* rpc.h: programs of our own on a Qualcomm DSP, from a plain process: /dev/fastrpc-* and nothing else.
 *
 * rpc_open() starts a process on the DSP from the vendor's shell for unsigned programs and forks the child that answers the DSP: it loads our
 * libraries by asking Linux for them, call by call (seven calls are enough).  rpc_module() then opens a library, rpc_call() calls it.
 * The protocol was learnt from hexagonrpc (https://github.com/linux-msm/hexagonrpc, GPL-3.0-or-later). */
#ifndef RPC_H
#define RPC_H
#include <errno.h>
#include <fcntl.h>
#include <misc/fastrpc.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define SC(method, in, out) ((unsigned)(method) << 24 | (unsigned)(in) << 16 | (unsigned)(out) << 8)
#define ARG(b, l) { .ptr = (uintptr_t)(b), .length = (l), .fd = -1 }
#define DMA(d, l) { .ptr = (uintptr_t)(d).p, .length = (l), .fd = (d).fd }
struct dma { void *p; int fd; size_t n; };
static int rpc_fd = -1, rpc_other = -1;
static const char *rpc_device;

static inline double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec * 1e-9;
}
static inline int rpc_call(uint32_t handle, uint32_t sc, struct fastrpc_invoke_args *a)
{
	struct fastrpc_invoke i = { .handle = handle, .sc = sc, .args = (uintptr_t)a };
	int r = ioctl(rpc_fd, FASTRPC_IOCTL_INVOKE, &i);
	return r < 0 ? -errno : r;
}
static inline struct dma rpc_take_from(int fd, size_t n)
{
	struct fastrpc_alloc_dma_buf d = { .size = (n + 4095) & ~4095ul };
	struct dma r = { .n = d.size };
	if (ioctl(fd, FASTRPC_IOCTL_ALLOC_DMA_BUFF, &d)) { perror("memory for the DSP"); _exit(1); }
	r.fd = d.fd;
	r.p = mmap(NULL, d.size, PROT_READ | PROT_WRITE, MAP_SHARED, d.fd, 0);
	if (r.p == MAP_FAILED) { perror("memory for the DSP"); _exit(1); }
	return r;
}
/* Memory from a second opening of the device: a buffer lies in the address window (4 GB) of the opening that made it for as long as it lives, and
 * in ours only during a call. */
static inline struct dma rpc_take(size_t n)
{
	if (rpc_other < 0 && (rpc_other = open(rpc_device, O_RDWR | O_CLOEXEC)) < 0) { perror(rpc_device); _exit(1); }
	return rpc_take_from(rpc_other, n);
}
static inline uint32_t rpc_module(const char *name)	/* 0: it cannot be opened */
{
	uint32_t in[2] = { strlen(name) + 1, 256 }, out[2] = { 0, 0 };
	char err[256] = "";
	struct fastrpc_invoke_args a[] = { ARG(in, sizeof in), ARG(name, in[0]), ARG(out, sizeof out), ARG(err, sizeof err) };
	int r = rpc_call(0, SC(0, 2, 2), a);
	if (r || out[1]) { fprintf(stderr, "the DSP cannot open %s: %d %x %s\n", name, r, out[1], err); return 0; }
	return out[0];
}

/* ---- the child that answers the DSP.  A message is a row of buffers: {length, padding to 8, bytes}.  The first holds all plain numbers */
enum { RPC_BUFS = 8, RPC_FILES = 16, RPC_BACK = 1 << 20 };
static int rpc_encode(char *to, int at, const void *from, uint32_t n)
{
	memcpy(to + at, &n, 4);
	at += 4;
	if (!n) return at;
	while (at & 7) to[at++] = 0;
	memcpy(to + at, from, n);
	return at + n;
}
static uint32_t rpc_answer(uint32_t handle, uint32_t sc, char *in[], uint32_t len[], char *back, int *nback, const char *const *dirs)
{
	enum { REMOTECTL, STD, MEM };		/* the numbers we give out as handles */
	static int file[RPC_FILES];		/* + 1; 0: free */
	static char piece[RPC_BACK - 4096];
	const uint32_t *p = (const uint32_t *)in[0];
	uint32_t method = sc >> 24 & 31, out[24] = { 0 };
	int nin = sc >> 16 & 255, at = 0;
	const uint32_t failed = 1, unknown = 20;

	*nback = 0;
	if (sc & 255) return unknown;
	if (method == 31) { if (!nin || len[0] < 4) return unknown; method = *p; }
	if (nin && len[0] < 4) return unknown;
#define BACK(b, n) (at = rpc_encode(back, at, b, n), *nback = at)
	switch (handle << 8 | method) {
	case REMOTECTL << 8 | 0: {		/* open {length, room for a message} name -> {handle, error} message */
		if (nin < 2 || p[1] > 4096) return failed;
		out[0] = !strcmp(in[1], "apps_std") ? STD : !strcmp(in[1], "apps_mem") ? MEM : 0;
		out[1] = out[0] ? 0 : -5;
		memset(piece, 0, p[1]);
		BACK(out, 8); BACK(piece, p[1]);
		return 0; }
	case REMOTECTL << 8 | 1:		/* close {handle, room} -> {error} message */
		if (len[0] < 8 || p[1] > 4096) return failed;
		memset(piece, 0, p[1]);
		BACK(out, 4); BACK(piece, p[1]);
		return 0;
	case STD << 8 | 2:			/* flush */
		return 0;
	case STD << 8 | 3:			/* close {file} */
		if (p[0] < RPC_FILES && file[p[0]]) close(file[p[0]] - 1), file[p[0]] = 0;
		return 0;
	case STD << 8 | 4: {			/* read {file, bytes} -> {bytes, end} data */
		if (len[0] < 8 || p[0] >= RPC_FILES || !file[p[0]] || p[1] > sizeof piece) return failed;
		ssize_t r = read(file[p[0]] - 1, piece, p[1]);
		if (r < 0) return failed;
		memset(piece + r, 0, p[1] - r);
		out[0] = r; out[1] = (uint32_t)r < p[1];
		BACK(out, 8); BACK(piece, p[1]);
		return 0; }
	case STD << 8 | 9:			/* seek {file, to, from where} */
		if (len[0] < 12 || p[0] >= RPC_FILES || !file[p[0]] || p[2] > 2) return failed;
		return lseek(file[p[0]] - 1, (int32_t)p[1], (int[]){ SEEK_SET, SEEK_CUR, SEEK_END }[p[2]]) < 0 ? failed : 0;
	case STD << 8 | 19: {			/* open {lengths} variable, delimiter, name, mode -> {file} */
		char path[512]; int k = 1, f = -1;
		if (nin < 5 || strcmp(in[1], "ADSP_LIBRARY_PATH") || strchr(in[3], '/') || *in[4] != 'r') return failed;
		while (k < RPC_FILES && file[k]) k++;
		for (const char *const *d = dirs; *d && f < 0; d++) { snprintf(path, sizeof path, "%s/%s", *d, in[3]); f = open(path, O_RDONLY | O_CLOEXEC); }
		if (f < 0 || k == RPC_FILES) { if (f >= 0) close(f); return failed; }
		file[k] = f + 1; out[0] = k;
		BACK(out, 4);
		return 0; }
	case STD << 8 | 31: {			/* stat {31, length} name -> 96 bytes */
		char path[512]; struct stat st; int r = -1; uint64_t q[12] = { 0 };
		if (nin < 2 || strchr(in[1], '/')) return failed;
		for (const char *const *d = dirs; *d && r; d++) { snprintf(path, sizeof path, "%s/%s", *d, in[1]); r = stat(path, &st); }
		if (r) return failed;
		q[1] = st.st_dev; q[2] = st.st_ino; q[3] = st.st_mode | (uint64_t)st.st_nlink << 32; q[5] = st.st_size; q[6] = st.st_atime; q[8] = st.st_mtime; q[10] = st.st_ctime;
		BACK(q, 96);
		return 0; }
	case MEM << 8 | 2: {			/* more memory for the DSP's process {heap, flags, flags, 0, address (64), bytes (64)} -> {0, address} */
		if (len[0] < 32) return failed;
		struct fastrpc_req_mmap m = { .fd = -1, .flags = p[2], .size = ((const uint64_t *)in[0])[3] };
		if (!(p[2] & 0x1000) || ioctl(rpc_fd, FASTRPC_IOCTL_MMAP, &m)) return failed;
		uint64_t q[2] = { 0, m.vaddrout & 0xffffffff };
		BACK(q, 16);
		return 0; }
	}
#undef BACK
	return unknown;
}
static void rpc_listen(const char *const *dirs)
{
	static char got[4096] __attribute__((aligned(8))), back[RPC_BACK] __attribute__((aligned(8))), copy[RPC_BUFS][4096] __attribute__((aligned(8)));
	uint32_t context = 0, result = -1; int nback = 0;
	if (rpc_call(3, SC(3, 0, 0), NULL)) _exit(1);
	for (;;) {
		uint32_t in[4] = { context, result, nback, 256 }, out[4] = { 0 }, len[RPC_BUFS] = { 0 }; char *buf[RPC_BUFS];
		struct fastrpc_invoke_args a[] = { ARG(in, sizeof in), ARG(back, nback), ARG(out, sizeof out), ARG(got, 256) };
		if (rpc_call(3, SC(4, 2, 2), a) || out[3] > 256) _exit(1);		/* the DSP's process has ended */
		context = out[0];
		int n = out[2] >> 16 & 255, ok = n <= RPC_BUFS; uint32_t at = 0;
		for (int i = 0; i < RPC_BUFS; i++) buf[i] = copy[i], copy[i][0] = 0;
		for (int i = 0; ok && i < n; i++) {
			if (at + 4 > out[3]) { ok = 0; break; }
			memcpy(&len[i], got + at, 4); at += 4;
			if (!len[i]) continue;
			at = (at + 7) & ~7u;
			if (len[i] > 256 || at + len[i] > out[3]) { ok = 0; break; }
			memcpy(copy[i], got + at, len[i]); copy[i][len[i]] = 0; at += len[i];
		}
		nback = 0;
		result = ok ? rpc_answer(out[1], out[2], buf, len, back, &nback, dirs) : 14;
	}
}
/* dirs: where the DSP's programs lie, ends with NULL.  1: our process runs on the DSP */
static inline int rpc_open(const char *device, const char *shell, const char *const *dirs)
{
	struct fastrpc_init_create c = { .attrs = FASTRPC_MODE_UNSIGNED_MODULE };
	struct stat st; struct dma d; uint32_t h; ssize_t got = 0, r; int f = open(shell, O_RDONLY | O_CLOEXEC);
	rpc_device = device;
	if (f < 0 || fstat(f, &st)) { perror(shell); return 0; }
	if ((rpc_fd = open(device, O_RDWR | O_CLOEXEC)) < 0) { perror(device); close(f); return 0; }
	d = rpc_take_from(rpc_fd, st.st_size);
	while (got < st.st_size && (r = read(f, (char *)d.p + got, st.st_size - got)) > 0) got += r;
	close(f);
	c.file = (uintptr_t)d.p; c.filefd = d.fd; c.filelen = st.st_size;
	r = got == st.st_size ? ioctl(rpc_fd, FASTRPC_IOCTL_INIT_CREATE, &c) : -1;
	if (r) perror("a process on the DSP");
	munmap(d.p, d.n); close(d.fd);
	if (r) return 0;
	if (!(h = rpc_module("adsp_default_listener")) || rpc_call(h, SC(0, 0, 0), NULL)) return 0;
	const pid_t me = getpid();
	if (!fork()) {
		prctl(PR_SET_PDEATHSIG, SIGKILL);
		if (getppid() != me) _exit(1);
		rpc_listen(dirs);
	}
	return 1;
}
#endif
