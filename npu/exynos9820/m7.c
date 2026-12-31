/* SPDX-License-Identifier: GPL-3.0-or-later */
/* m7.c: runs on the NPU's own Cortex-M7 instead of Samsung's scheduler. One command starts it; then it takes products from the CPU through two words in memory.
 * No interrupts, no operating system calls, no constants in memory (build with -mexecute-only) */
typedef unsigned u32; typedef volatile u32 v32;
#define CQ ((v32 *)0x480000)
#define DM ((v32 *)0x410000)
enum { CH = 5 };
struct block { u32 q, qn, dma, dma2; };
static inline void go(u32 CHN, u32 prog) { DM[0xd08 / 4] = CHN << 24 | 0xa2u << 16; DM[0xd0c / 4] = prog; DM[0xd04 / 4] = 0; while (DM[0xd00 / 4] & 1) {} }
static inline u32 busy(u32 c) { return DM[(0x100 + 8 * c) / 4] & 15; }	/* 0 stopped, 15 faulted */
void start(void)
{
	v32 *H = ((v32 *(*)(u32, u32, u32))0xca67)(4, 0, 64);
	u32 last = H[2], idle = 0, s;
	__asm__ volatile("cpsid i");
	H[4] = 1;
	for (;;) {
		u32 g = H[0];
		if (g == last) { if (++idle > 6000000) break; continue; }
		if (g == ~0u) break;
		idle = 0; last = g;
		const struct block *b = (const struct block *)H[1]; u32 n = H[3], bad = 0, ready = 0;
		for (; n; n--, b++) {
			const u32 q = b->q, d = b->dma, d2 = b->dma2;
			if (q) { CQ[0x13c / 4] = 0; CQ[0x20 / 4] = q; CQ[0x24 / 4] = b->qn; CQ[0x14 / 4] = 0x10; }
			if (d) go(CH, d); if (d2) go(CH + 1, d2);
			if (q) { u32 t = 0; while (!(CQ[0x21c / 4] & 0x8000)) if (++t > 2000000) { bad = 0xe1000000 | n; H[6] = CQ[0x18 / 4]; H[7] = CQ[0x28 / 4]; H[9] = CQ[0x21c / 4]; H[10] = q; break; } CQ[0x184 / 4] = 0xffff; }
			if (d) { u32 t = 0; while ((s = busy(CH))) if (s == 15 || ++t > 2000000) { bad = 0xe2000000 | s << 16 | n; H[9] = DM[(0x100 + 8 * CH) / 4]; H[10] = DM[0xd00 / 4]; H[11] = DM[0x40c / 4 + 8 * CH]; H[6] = DM[(0x40 + 4 * CH) / 4]; H[7] = DM[(0x104 + 8 * CH) / 4]; break; } }
			if (d2) { u32 t = 0; while ((s = busy(CH + 1))) if (s == 15 || ++t > 2000000) { bad = 0xe3000000 | s << 16 | n; break; } }
			if (bad) break;
			__asm__ volatile("dmb"); H[12] = ++ready;
		}
		H[5] = bad;
		__asm__ volatile("dsb");
		H[4] = g;
		if (bad) break;
	}
	H[8] = 1;
	__asm__ volatile("dsb\n\tcpsie i");
}
