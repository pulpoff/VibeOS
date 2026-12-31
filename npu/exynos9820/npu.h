/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * User-space client of the Exynos 9820 NPU: boot, mailbox rings, networks. The protocol is described in README.md.
 *
 * One thread, no locks, no malloc: everything lives in struct npu (a static variable of the caller) and in the DMA pool.
 * Functions return 0 (or a number >= 0) or -errno; npu.why then says it in words. -EPROTO: the firmware refused, npu.fw_err
 * has its number. Nothing blocks longer than npu.limit_ms.
 */
#ifndef NPU_H
#define NPU_H
#include <stddef.h>
#include <stdint.h>
#include "npu_ioctl.h"

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;

enum npu_cmd { NPU_LOAD, NPU_UNLOAD, NPU_PROCESS, NPU_PROFILE, NPU_PURGE, NPU_POWERDOWN, NPU_TEST, NPU_DONE = 100, NPU_NDONE };
enum { NPU_LOW, NPU_HIGH, NPU_ANSWER, NPU_REPORT, NPU_RINGS };
enum { NPU_MIDS = 32, NPU_NETS = 8, NPU_IO = 32, NPU_AVS = 0x1d800 / 16 };	/* the last: what fits in the firmware's heap */

/* struct mailbox_hdr: 33 words at the end of the TCU SRAM */
enum { HDR_MAX_SLOT, HDR_TIME, HDR_CODE, HDR_LOG_LEVEL, HDR_RING = 13, HDR_TOTAL = 29, HDR_VERSION, HDR_SIG2, HDR_SIG1, HDR_WORDS };
enum { RING_OFS, RING_LEN, RING_W, RING_R };	/* words of a ring description, four rings from HDR_RING on */
#define NPU_HDR		(NPU_TCU_SIZE - 4 * HDR_WORDS)
#define NPU_SIG1	0x0c0ffee0u
#define NPU_SIG2	0xc0dec0deu
#define NPU_VERSION	0x00060004u
#define NPU_MSG		0xc0decafeu		/* a message; */
#define NPU_MSG_OLD	0xcafec0deu		/* answered, its place is free */

struct npu_ring { volatile u32 *ctl, *data; u32 len, pos; };	/* pos: the pointer that we move */

struct npu_req {
	u64 start, end, limit;		/* ns */
	u32 cmd, fid, fw_err;
	int err;
};

struct npu {
	struct npu_info info;
	volatile u32 *tcu, *mbox;	/* device memory: 32-bit accesses only */
	u8 *pool;			/* ordinary uncached memory, seen by the NPU at info.pool_iova */
	struct npu_ring ring[NPU_RINGS];
	/* message ids as sets of bits. None of them: the firmware gave up on it and may still answer, unusable until the next boot */
	u32 free, busy, done, late;	/* late: our limit is over, the answer has not come */
	u32 mid;			/* where the search for a free one starts */
	struct npu_req req[NPU_MIDS];
	u32 nets;			/* object ids in use */
	u32 brk;			/* pool bytes in use */
	unsigned long want;		/* before npu_open(): bytes of pool it is to ask for */
	int booted;
	int limit_ms, spin_us;		/* time limit per command; busy waiting before the sleep */
	u32 fw_err;			/* last error number of the firmware */
	u32 stray, missed, log_lost;	/* answers to nothing; answers found without an interrupt; lines it had to drop, seen in the text */
	int bol;
	void (*log)(void *, const char *, size_t);	/* gets the text of the firmware; NULL: thrown away unread, faster */
	void *log_arg;
	char why[200];
};

/* power, firmware */
int npu_open(struct npu *n);
int npu_power(struct npu *n, u32 khz);		/* 0: off */
int npu_boot(struct npu *n);			/* also a second time: everything loaded is gone then */
void npu_off(struct npu *n);			/* unloads, says goodbye to the firmware, cuts the power */
void npu_close(struct npu *n);

/* After -EPROTO go on calling npu_poll() for a moment: the firmware writes 150 lines about its state and waits when nobody reads.
 * commands. npu_put() gives the message id; every id >= 0 has to be collected with npu_wait() or npu_take() */
int npu_put(struct npu *n, u32 cmd, u32 a, u32 b, u32 len, u32 payload);	/* -EAGAIN: no room now */
int npu_poll(struct npu *n, int ms);		/* waits for answers up to ms, handles all, prints the log: number of finished ids */
int npu_take(struct npu *n, int mid);		/* -EINPROGRESS, or the result */
int npu_wait(struct npu *n, int mid);
int npu_call(struct npu *n, u32 cmd, u32 a, u32 b, u32 len, u32 payload);	/* put and wait */
int npu_fits(struct npu *n);			/* 0: too close to the end of the pointers or ids, boot again */

/* networks */
struct npu_map { u32 av, size, ofs, format, w, h, c; };		/* a buffer; ofs in the pool */
struct npu_net {
	u32 size, hdr, body;			/* of the container */
	u32 av, navs, mv, nmvs, cv, ncvs, gv, ngvs, id;
	u32 nin, nout;
	struct npu_map io[2 * NPU_IO];		/* inputs, then outputs */
	u64 imb;				/* bytes of intermediate maps */
	/* once loaded */
	u32 oid, fid, start, end, vec;		/* pool space; vec: one array of address vectors per message id */
};
int npu_parse(struct npu_net *t, const void *ncp, size_t size, char why[200]);
int npu_load(struct npu *n, struct npu_net *t, const void *ncp, size_t size);
int npu_start(struct npu *n, struct npu_net *t, const u32 *ofs);	/* ofs: pool offsets of all buffers, or NULL: its own; gives an id */
int npu_run(struct npu *n, struct npu_net *t);				/* start and wait */
int npu_unload(struct npu *n, struct npu_net *t);
long npu_alloc(struct npu *n, u32 size);	/* pool offset, page aligned; freed when the last network goes, or by a boot */

const char *npu_fw_text(u32 err);
const char *npu_code_text(u32 debug_code);
#endif
