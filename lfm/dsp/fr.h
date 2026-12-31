/* SPDX-License-Identifier: GPL-3.0-or-later */
// fr.h: FastRPC from a plain process: descriptor from hexagonrpcd, DMA buffers, calls, opening a program
#pragma once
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
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#define SC(m, in, out) ((unsigned)(m) << 24 | (in) << 16 | (out) << 8)
#define ARG(b, l) { .ptr = (uintptr_t)(b), .length = (l), .fd = -1 }
#define DMA(d, l) { .ptr = (uintptr_t)(d).p, .length = (l), .fd = (d).fd }
static int fr;
struct dma { void *p; int fd; size_t n; };
static inline double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static inline struct dma take(size_t n)
{
	struct fastrpc_alloc_dma_buf d = { .size = (n + 4095) & ~4095ul };
	struct dma r = { .n = d.size };
	if (ioctl(fr, FASTRPC_IOCTL_ALLOC_DMA_BUFF, &d)) { perror("dma"); exit(1); }
	r.fd = d.fd; r.p = mmap(NULL, d.size, PROT_READ | PROT_WRITE, MAP_SHARED, d.fd, 0);
	if (r.p == MAP_FAILED) { perror("mmap"); exit(1); }
	return r;
}
/* Memory from a second opening of the device: a buffer lies in the address window of the opening that made it for as long as it lives, and in
 * ours only during a call.  Ours is 4 GB and nearly full. */
static inline struct dma take_apart(size_t n)
{
	static int other = -1; const int mine = fr; if (other < 0 && (other = open("/dev/fastrpc-cdsp", O_RDWR | O_CLOEXEC)) < 0) { perror("second opening"); exit(1); }
	fr = other; struct dma r = take(n); fr = mine; return r;
}
static inline int call(uint32_t h, uint32_t sc, struct fastrpc_invoke_args *a)
{
	struct fastrpc_invoke i = { .handle = h, .sc = sc, .args = (uintptr_t)a };
	int r = ioctl(fr, FASTRPC_IOCTL_INVOKE, &i);
	return r < 0 ? -errno : r;
}
static inline uint32_t mod_open(const char *name)
{
	uint32_t in[2] = { strlen(name) + 1, 256 }, out[2] = { 0, 0 };
	char err[256] = "";
	struct fastrpc_invoke_args a[] = { ARG(in, sizeof(in)), ARG(name, in[0]), ARG(out, sizeof(out)), ARG(err, sizeof(err)) };
	int r;
	fr = atoi(getenv("HEXAGONRPC_FD") ?: "-1");
	r = call(0, SC(0, 2, 2), a);
	if (r || out[1]) { printf("open %s: %d %x %s\n", name, r, out[1], err); kill(getppid(), 15); exit(1); }
	return out[0];
}
static inline void done(void) { fflush(stdout); kill(getppid(), 15); }
