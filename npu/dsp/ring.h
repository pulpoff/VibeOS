/* SPDX-License-Identifier: GPL-3.0-or-later */
/* ring.h: reads a file into memory with many requests at once: io_uring by its three system calls, no library, no thread.  The memory of the
 * DSP's buffers cannot take part in direct input, so each piece passes through a small buffer of our own. */
#pragma once
#include <linux/io_uring.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
enum { RQ = 16, RPIECE = 512 << 10 };
struct ring { int fd; unsigned *sqtail, *sqmask, *array, *cqhead, *cqtail, *cqmask; struct io_uring_sqe *sqe; struct io_uring_cqe *cqe; char *buf; };
static int ring_open(struct ring *r)
{
	struct io_uring_params p; memset(&p, 0, sizeof p); if ((r->fd = syscall(__NR_io_uring_setup, RQ, &p)) < 0) return 0;
	size_t a = p.sq_off.array + p.sq_entries * 4, b = p.cq_off.cqes + p.cq_entries * sizeof(struct io_uring_cqe); if (b > a) a = b;
	char *q = mmap(0, a, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, r->fd, IORING_OFF_SQ_RING), *c = p.features & IORING_FEAT_SINGLE_MMAP ? q : mmap(0, a, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, r->fd, IORING_OFF_CQ_RING);
	r->sqe = mmap(0, p.sq_entries * sizeof(struct io_uring_sqe), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, r->fd, IORING_OFF_SQES);
	if (q == MAP_FAILED || c == MAP_FAILED || r->sqe == MAP_FAILED) return 0;
	r->sqtail = (void *)(q + p.sq_off.tail); r->sqmask = (void *)(q + p.sq_off.ring_mask); r->array = (void *)(q + p.sq_off.array); r->cqhead = (void *)(c + p.cq_off.head); r->cqtail = (void *)(c + p.cq_off.tail); r->cqmask = (void *)(c + p.cq_off.ring_mask); r->cqe = (void *)(c + p.cq_off.cqes);
	return !posix_memalign((void **)&r->buf, 4096, (size_t)RQ * RPIECE);
}
/* file[from, from + n) -> to; fd opened with O_DIRECT.  0: something failed */
static int ring_read(struct ring *r, int fd, size_t from, size_t n, char *to)
{
	static struct { size_t at, len; } w[RQ]; const size_t skip = from & 4095; size_t next = 0, done = 0; from -= skip; n += skip; unsigned busy = 0, tail = *r->sqtail, head = *r->cqhead, fresh = 0;
#define ASK(i) { w[i].at = next; w[i].len = n - next < RPIECE ? n - next : RPIECE; unsigned k = tail & *r->sqmask; struct io_uring_sqe *s = r->sqe + k; memset(s, 0, sizeof *s); s->opcode = IORING_OP_READ; s->fd = fd; s->off = from + next; \
	s->addr = (unsigned long)(r->buf + (size_t)(i) * RPIECE); s->len = (w[i].len + 4095) & ~4095ul; s->user_data = i; r->array[k] = k; __atomic_store_n(r->sqtail, ++tail, __ATOMIC_RELEASE); next += w[i].len; busy++; fresh++; }
	for (int i = 0; i < RQ && next < n; i++) ASK(i)
	while (busy) {
		if (syscall(__NR_io_uring_enter, r->fd, fresh, 1, IORING_ENTER_GETEVENTS, 0, 0) < 0) return 0;
		fresh = 0;
		while (head != __atomic_load_n(r->cqtail, __ATOMIC_ACQUIRE)) {
			struct io_uring_cqe *c = r->cqe + (head & *r->cqmask); int i = c->user_data; int got = c->res; __atomic_store_n(r->cqhead, ++head, __ATOMIC_RELEASE); busy--;
			if (got < (int)w[i].len) return 0;
			{ const size_t s = w[i].at ? 0 : skip; memcpy(to + w[i].at + s - skip, r->buf + (size_t)i * RPIECE + s, w[i].len - s); }
			done += w[i].len; if (next < n) ASK(i)
		}
	}
	return done == n;
#undef ASK
}
