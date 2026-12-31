/* SPDX-License-Identifier: GPL-3.0-or-later */
/* nap.h: waiting for a word in shared memory to change: a moment awake, then asleep in the kernel. Between processes; no locks */
#ifndef NAP_H
#define NAP_H
#include <stdint.h>
#include <unistd.h>
#ifdef __linux__
#include <linux/futex.h>
#include <sys/syscall.h>
static inline void nap(uint32_t *w, uint32_t seen) { syscall(SYS_futex, w, FUTEX_WAIT, seen, 0, 0, 0); }
static inline void wake(uint32_t *w) { syscall(SYS_futex, w, FUTEX_WAKE, 64, 0, 0, 0); }
#else
static inline void nap(uint32_t *w, uint32_t seen) { (void)w; (void)seen; usleep(50); }
static inline void wake(uint32_t *w) { (void)w; }
#endif
static inline uint32_t next_go(uint32_t *go, uint32_t *asleep, uint32_t seen)	/* the value that differs from `seen` */
{
	uint32_t g; int n = 0;
	while ((g = __atomic_load_n(go, __ATOMIC_ACQUIRE)) == seen) {
		if (++n < 100000) { __asm__ volatile("yield"); continue; }
		__atomic_store_n(asleep, 1, __ATOMIC_SEQ_CST); if (__atomic_load_n(go, __ATOMIC_SEQ_CST) == seen) nap(go, seen);
		__atomic_store_n(asleep, 0, __ATOMIC_SEQ_CST); n = 0;
	}
	return g;
}
#endif
