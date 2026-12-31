/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Exynos 9820 NPU from user space: see npu.h, README.md */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "npu.h"
#include "sys.h"

/* ---- device memory: single 32-bit accesses. The rings, the doorbells and the pool are three different targets, so:
 * wmb before a pointer moves; a pointer is read back before the doorbell, else the bell could arrive first */
#ifdef NPU_MOCK
#define rd mock_read
#define wr mock_write
#else
static inline u32 rd(const volatile u32 *p) { return *p; }
static inline void wr(volatile u32 *p, u32 v) { *p = v; }
#endif
#ifdef __aarch64__
#define wmb() __asm__ volatile("dsb st" ::: "memory")
#define rmb() __asm__ volatile("dsb ld" ::: "memory")
#else
#define wmb() __sync_synchronize()
#define rmb() __sync_synchronize()
#endif

#define FAIL(n, e, ...) (snprintf((n)->why, sizeof((n)->why), __VA_ARGS__), -(e))
#define PAGE(x) (((x) + 4095ull) & ~4095ull)
#define BIT(i) (1u << (i))

enum { MSG = 24, CMD = 16 };		/* bytes of a message and of the command behind it */
#define POS_MAX 0xfff00000u		/* the firmware stops when a pointer passes 2^32 */

static u32 iova(struct npu *n, u32 ofs) { return (u32)n->info.pool_iova + ofs; }

const char *npu_fw_text(u32 e)
{
	static const char *const t[] = {
		[0x01] = "no result within 3-4 s", [0x02] = "message id above 31", [0x03] = "message id still in use",
		[0x04] = "unknown command", [0x05] = "command without handler", [0x06] = "object id above 7",
		[0x07] = "not allowed in this state of the network", [0x08] = "task id is not 0", [0x09] = "no container address",
		[0x0a] = "header size 0", [0x0b] = "header too big", [0x0c] = "no heap for the header", [0x0d] = "first magic number",
		[0x0e] = "second magic number", [0x0f] = "container version", [0x10] = "network number taken", [0x11] = "chunk above 0x17c00 bytes",
		[0x13] = "too many groups", [0x14] = "too many chunks", [0x15] = "M7 code not aligned to 4", [0x16] = "command queue not aligned to 16",
		[0x17] = "command queue size no multiple of 16", [0x18] = "jobs left", [0x19] = "not registered", [0x1a] = "no vector address",
		[0x1b] = "frame id does not grow", [0x1c] = "too many address vectors", [0x1d] = "number of an address vector",
		[0x1e] = "more than 32 jobs waiting", [0x21] = "jobs did not end", [0x22] = "a network is still loaded", [0x24] = "test number",
	};
	u32 i = e - 0x100;

	return i < sizeof(t) / sizeof(*t) && t[i] ? t[i] : "unknown";
}

/* what came next after the last step that worked (its debug code) */
const char *npu_code_text(u32 c)
{
	static const char *const t[21] = {
		[0] = "nothing ran: CPU not released, no clock, or fault before main", [1] = "vector table", [2] = "memory protection",
		[3] = "caches", [4] = "timers, scheduler", [5] = "log", [6] = "image information", [7] = "score",
		[8] = "watchdog 0x178d0000", [10] = "PWM timer 0x178c0000", [11] = "DMA controller 0x17810000", [12] = "mailbox 0x178b0000",
		[14] = "command queue 0x17880000", [15] = "formatter 0x17890000", [16] = "SysTick, or the first task", [17] = "read-only code",
		[18] = "tasks", [19] = "scheduler", [20] = "all done, signature1 comes next",
	};
	return c < 21 && t[c] ? t[c] : "unknown";
}

/* ---- rings */

static void copy_log(struct npu *n)
{
	struct npu_ring *r = &n->ring[NPU_REPORT];
	u32 m = r->len - 1, w = rd(&r->ctl[RING_W]) & m, p = r->pos, k = 0, v = 0;
	char b[512];

	if (w == p)
		return;
	rmb();
	for (; n->log && p != w; p = (p + 1) & m) {
		char c;

		if (p == r->pos || !(p & 3))
			v = rd(&r->data[p / 4]);
		c = v >> 8 * (p & 3);
		n->log_lost += n->bol && c == '#';
		n->bol = c == '\n';
		if (c)
			b[k++] = (c >= ' ' && c < 127) || c == '\n' || c == '\t' ? c : '?';
		if (k == sizeof(b) || ((p + 1) & m) == w) {
			if (k)
				n->log(n->log_arg, b, k);
			k = 0;
		}
	}
	wr(&r->ctl[RING_R], r->pos = w);
}

static void finish(struct npu *n, u32 mid, u32 cmd, u32 fid, u32 err)
{
	struct npu_req *q = &n->req[mid & 31];
	u32 b = BIT(mid & 31);

	if (mid >= NPU_MIDS || !(b & (n->busy | n->late))) {
		n->stray++;
		return;
	}
	/* an answer to an older use of the id */
	if (cmd == NPU_DONE && q->cmd == NPU_PROCESS && fid != q->fid) {
		n->stray++;
		return;
	}
	err = cmd == NPU_DONE ? 0 : err ? -err : 1;
	if (n->busy & b) {
		q->end = sys_ns();
		q->fw_err = err;
		q->err = err ? -EPROTO : 0;
		n->done |= b;
	} else if (err != 0x101) {
		n->free |= b & ~n->done;	/* else npu_take() frees it */
	}
	n->busy &= ~b;
	if (err != 0x101)
		n->late &= ~b;
	else
		n->late |= b;		/* the job may still end: the id stays out of use for good */
}

static int answers(struct npu *n)
{
	struct npu_ring *r = &n->ring[NPU_ANSWER];
	u32 w = rd(&r->ctl[RING_W]), m = r->len / 4 - 1, i, got = 0;

	if (w == r->pos)
		return 0;
	rmb();
	while (r->pos != w) {
		u32 h[6], c[2], at;

		if (w - r->pos > r->len || w - r->pos < MSG + CMD)
			goto bad;
		for (i = 0; i < 6; i++)
			h[i] = rd(&r->data[(r->pos / 4 + i) & m]);
		at = h[5];
		if (h[0] != NPU_MSG || h[3] != CMD || (at & 3) || at - r->pos < MSG || at + CMD - r->pos > w - r->pos)
			goto bad;
		for (i = 0; i < 2; i++)
			c[i] = rd(&r->data[(at / 4 + i) & m]);
		r->pos = at + CMD;
		finish(n, h[1], h[2], c[0], c[1]);
		got++;
	}
	rmb();					/* results in the pool are read after this */
	wr(&r->ctl[RING_R], r->pos);
	return got;
bad:
	n->booted = 0;				/* nothing after this place can be trusted */
	return FAIL(n, EIO, "answer ring broken at %u, write pointer %u", r->pos, w);
}

/* time limits. At most 32 bits to look at */
static u64 expire(struct npu *n, u64 now)
{
	u64 first = ~0ull;
	u32 s;

	for (s = n->busy; s; s &= s - 1) {
		struct npu_req *q = &n->req[__builtin_ctz(s)];

		if (q->limit > now) {
			first = q->limit < first ? q->limit : first;
			continue;
		}
		q->end = now;
		q->err = -ETIMEDOUT;
		q->fw_err = 0;
		n->busy &= ~(s & -s);
		n->late |= s & -s;
		n->done |= s & -s;
	}
	return first;
}

int npu_poll(struct npu *n, int ms)
{
	u64 now = sys_ns(), end = now + (ms > 0 ? ms : 0) * 1000000ull, spin = now + n->spin_us * 1000ull;
	int irq = 1, got, t;

	for (;;) {
		u32 done = n->done;
		u64 first;

		if (!n->ring[NPU_ANSWER].len)
			return FAIL(n, ENXIO, "the firmware does not run");
		got = answers(n);
		copy_log(n);
		if (got < 0)
			return got;
		n->missed += got && !irq;
		first = expire(n, now = sys_ns());
		if (got || n->done != done || now >= end)
			return __builtin_popcount(n->done & ~done);
		if (now < spin)
			continue;
		/* 100 ms at a time, so that a lost interrupt costs time but no answer */
		first = (first < end ? first : end) - now;
		t = first >= 100000000ull ? 100 : (first + 999999) / 1000000;
		irq = sys_wait(t);
		if (irq < 0 && irq != -EINTR)
			return FAIL(n, -irq, "waiting for an interrupt: %s", strerror(-irq));
	}
}

int npu_fits(struct npu *n)
{
	return n->booted && n->ring[NPU_LOW].pos < POS_MAX && n->ring[NPU_HIGH].pos < POS_MAX && n->ring[NPU_ANSWER].pos < POS_MAX &&
	       (n->free | n->busy | n->done);
}

/* round robin: an id rests as long as possible */
static u32 next_mid(struct npu *n)
{
	u32 s = n->free & ~(BIT(n->mid) - 1);

	return __builtin_ctz(s ? s : n->free);
}

int npu_put(struct npu *n, u32 cmd, u32 a, u32 b, u32 len, u32 payload)
{
	struct npu_ring *r = &n->ring[cmd == NPU_PROCESS];
	u32 w = r->pos, at = w + MSG, m = r->len - 1, end, used, mid, i;

	if (!npu_fits(n))
		return n->booted ? FAIL(n, EOVERFLOW, "pointers or message ids are used up: boot again") :
				   FAIL(n, ENXIO, "the firmware does not run");
	if (!n->free)
		return -EAGAIN;
	used = w - rd(&r->ctl[RING_R]);
	if (used > r->len) {
		n->booted = 0;
		return FAIL(n, EIO, "read pointer of ring %u is broken", cmd == NPU_PROCESS);
	}
	if (r->len - (at & m) < CMD)		/* a command never wraps, a message may */
		at = (at | m) + 1;
	end = at + CMD;
	if (used + end - w > r->len)
		return -EAGAIN;

	mid = next_mid(n);
	n->mid = (mid + 1) & 31;
	n->free &= ~BIT(mid);
	{
		const u32 h[6] = { NPU_MSG, mid, cmd, CMD, 0, at }, c[4] = { a, b, len, payload };

		for (i = 0; i < 6; i++)
			wr(&r->data[(w / 4 + i) & (m / 4)], h[i]);
		for (i = 0; i < 4; i++)
			wr(&r->data[(at / 4 + i) & (m / 4)], c[i]);
	}
	n->req[mid] = (struct npu_req){ .cmd = cmd, .fid = b, .err = -EINPROGRESS, .start = sys_ns() };
	n->req[mid].limit = n->req[mid].start + n->limit_ms * 1000000ull;
	n->busy |= BIT(mid);
	wmb();
	wr(&r->ctl[RING_W], r->pos = end);
	(void)rd(&r->ctl[RING_W]);
	wmb();
	i = cmd == NPU_PROCESS ? 0x30 / 4 : 0x08 / 4;	/* groups 2 and 0, word "generate" */
	wr(&n->mbox[i], cmd == NPU_PROCESS ? 0xffffffff : 0x10000);
	(void)rd(&n->mbox[i]);
	return mid;
}

int npu_take(struct npu *n, int mid)
{
	struct npu_req *q = &n->req[mid & 31];
	u32 b = BIT(mid & 31);

	if (mid < 0 || mid >= NPU_MIDS || !(b & (n->busy | n->done)))
		return FAIL(n, EINVAL, "message id %d is not under way", mid);
	if (n->busy & b)
		return -EINPROGRESS;
	n->done &= ~b;
	if (!(n->late & b))
		n->free |= b;
	n->fw_err = q->fw_err;
	if (q->err == -EPROTO)
		return FAIL(n, EPROTO, "command %u refused: 0x%x, %s", q->cmd, q->fw_err, npu_fw_text(q->fw_err));
	if (q->err)
		return FAIL(n, -q->err, "command %u: no answer in %d ms, debug code %u", q->cmd, n->limit_ms, n->tcu ? rd(&n->tcu[NPU_HDR / 4 + HDR_CODE]) : 0);
	return 0;
}

int npu_wait(struct npu *n, int mid)
{
	int ret;

	if (mid < 0)
		return mid;
	while ((ret = npu_take(n, mid)) == -EINPROGRESS) {
		ret = npu_poll(n, n->limit_ms);
		if (ret < 0) {				/* the rings are dead */
			n->busy &= ~BIT(mid);
			return ret;
		}
	}
	return ret;
}

int npu_call(struct npu *n, u32 cmd, u32 a, u32 b, u32 len, u32 payload)
{
	u64 end = sys_ns() + n->limit_ms * 1000000ull;
	int mid, ret;

	while ((mid = npu_put(n, cmd, a, b, len, payload)) == -EAGAIN) {
		if (sys_ns() >= end)
			return FAIL(n, EAGAIN, "no room for command %u in %d ms", cmd, n->limit_ms);
		if (!(n->free | n->busy | n->late))
			return FAIL(n, EAGAIN, "all message ids wait to be collected");
		ret = npu_poll(n, 10);
		if (ret < 0)
			return ret;
	}
	return npu_wait(n, mid);
}

/* ---- power and boot */

static void unmap(struct npu *n)
{
	if (n->tcu)
		sys_unmap((void *)n->tcu, NPU_TCU_SIZE);
	if (n->mbox)
		sys_unmap((void *)n->mbox, NPU_MBOX_SIZE);
	n->tcu = n->mbox = NULL;
	memset(n->ring, 0, sizeof(n->ring));
	n->booted = 0;
}

int npu_open(struct npu *n)
{
	int ret = sys_open();

	n->limit_ms = n->limit_ms ? n->limit_ms : 5000;	/* above the firmware's own limit: its report says more than ours */
	if (ret)
		return FAIL(n, -ret, "/dev/npu0: %s", strerror(-ret));
	ret = sys_ioctl(NPU_IOC_INFO, (unsigned long)&n->info);
	if (!ret && n->info.abi == NPU_ABI && n->want) {	/* our memory: ours until we close the device */
		ret = sys_ioctl(NPU_IOC_POOL, n->want);
		if (ret) {
			sys_close();
			return FAIL(n, -ret, "%lu MB of memory: %s", n->want >> 20, strerror(-ret));
		}
		ret = sys_ioctl(NPU_IOC_INFO, (unsigned long)&n->info);
	}
	if (ret || n->info.abi != NPU_ABI) {
		ret = ret ? ret : -EPROTONOSUPPORT;
		sys_close();
		return FAIL(n, -ret, "module: %s, interface %u, expected %u", strerror(-ret), n->info.abi, NPU_ABI);
	}
	if (n->info.pool_size) {
		if (n->info.pool_iova < 0x80000000u || n->info.pool_iova + n->info.pool_size > 0xe0000000ull) {
			sys_close();
			return FAIL(n, ERANGE, "pool at 0x%llx: the firmware accepts 0x80000000..0xe0000000", (unsigned long long)n->info.pool_iova);
		}
		n->pool = sys_map(NPU_MAP_POOL, n->info.pool_size);
		if (!n->pool) {
			ret = errno;
			sys_close();
			return FAIL(n, ret, "mapping the pool: %s", strerror(ret));
		}
	}
	return 0;
}

int npu_power(struct npu *n, u32 khz)
{
	int ret;

	if (!khz)
		unmap(n);
	ret = sys_ioctl(NPU_IOC_POWER, khz);
	if (ret)
		return FAIL(n, -ret, "power %u kHz: %s", khz, strerror(-ret));
	if (khz && !n->tcu) {
		n->tcu = sys_map(NPU_MAP_TCU, NPU_TCU_SIZE);
		n->mbox = n->tcu ? sys_map(NPU_MAP_MBOX, NPU_MBOX_SIZE) : NULL;
		if (!n->mbox) {
			ret = errno;
			unmap(n);
			return FAIL(n, ret, "mapping the registers: %s", strerror(ret));
		}
	}
	sys_ioctl(NPU_IOC_INFO, (unsigned long)&n->info);
	return 0;
}

int npu_boot(struct npu *n)
{
	/* offsets count downwards from the end of the SRAM; the first 4 KB belong to the header */
	static const struct { u32 ofs, len; } ring[NPU_RINGS] = { { 0x1400, 0x400 }, { 0x1800, 0x400 }, { 0x2000, 0x800 }, { 0x4000, 0x2000 } };
	struct npu_wait w = { .addr = NPU_TCU_PHYS + NPU_HDR + 4 * HDR_SIG1, .mask = ~0u, .value = NPU_SIG1, .timeout_ms = 3000 };
	volatile u32 *h;
	int i, k, ret;

	if (!n->tcu)
		return FAIL(n, ENXIO, "no power");
	h = n->tcu + NPU_HDR / 4;
	memset(n->ring, 0, sizeof(n->ring));
	n->booted = 0;
	sys_ioctl(NPU_IOC_SHUTDOWN, 0);
	ret = sys_ioctl(NPU_IOC_BOOT, 0);
	if (ret)
		return FAIL(n, -ret, "starting the firmware: %s", strerror(-ret));
	ret = sys_ioctl(NPU_IOC_WAIT, (unsigned long)&w);
	if (ret)			/* the CPU keeps running, for a look at it; its watchdog bites 15 s after the start */
		return FAIL(n, -ret, "no signature1 (0x%x): %s; debug code %u, next was: %s", w.last, strerror(-ret), rd(&h[HDR_CODE]), npu_code_text(rd(&h[HDR_CODE])));
	for (i = 0; i < NPU_RINGS; i++) {
		struct npu_ring *r = &n->ring[i];

		*r = (struct npu_ring){ h + HDR_RING + 4 * i, n->tcu + (NPU_TCU_SIZE - ring[i].ofs) / 4, ring[i].len, 0 };
		for (k = 0; k < 4; k++)
			wr(&r->ctl[k], k == RING_OFS ? ring[i].ofs : k == RING_LEN ? ring[i].len : 0);
	}
	wr(&h[HDR_MAX_SLOT], 0);
	wr(&h[HDR_TIME], (u32)(sys_ns() / 1000000));	/* base of the time stamps in the log */
	wr(&h[HDR_VERSION], NPU_VERSION);
	wr(&h[HDR_LOG_LEVEL], 192);			/* as Samsung; the task that would read it never runs */
	wmb();
	wr(&h[HDR_SIG2], NPU_SIG2);
	(void)rd(&h[HDR_SIG2]);

	n->free = ~0u;
	n->busy = n->done = n->late = n->mid = n->nets = n->brk = 0;
	n->bol = n->booted = 1;
	sys_ioctl(NPU_IOC_INFO, (unsigned long)&n->info);
	return 0;
}

void npu_off(struct npu *n)
{
	int limit = n->limit_ms, ret = 0;
	u32 s;

	if (n->booted) {
		n->limit_ms = limit > 3000 ? 3000 : limit;	/* a purge may take 2 s */
		for (s = n->nets; s && ret != -ETIMEDOUT; s &= s - 1) {
			ret = npu_call(n, NPU_PURGE, __builtin_ctz(s), 0, 0, 0);
			if (!ret)
				ret = npu_call(n, NPU_UNLOAD, __builtin_ctz(s), 0, 0, 0);
		}
		if (ret != -ETIMEDOUT && npu_call(n, NPU_POWERDOWN, 0, 0, 0, 0))
			npu_poll(n, 300);		/* Samsung's pause before a rude end */
	}
	if (n->ring[NPU_REPORT].len)
		copy_log(n);
	if (n->tcu)
		sys_ioctl(NPU_IOC_SHUTDOWN, 0);
	npu_power(n, 0);
	n->limit_ms = limit;
	n->nets = n->brk = 0;
}

void npu_close(struct npu *n)
{
	if (n->tcu)
		npu_off(n);
	if (n->pool)
		sys_unmap(n->pool, n->info.pool_size);
	n->pool = NULL;
	sys_close();
}

/* ---- networks */

/* words of the header of a container, ncp_header.h version 9 */
enum { MAGIC1, HVER, HSIZE, IVER, NET_ID, AVO = 10, AVC, MVO, MVC, CVO, CVC, GVO, GVC, BVER, BODY, BODY_SIZE, BVO, BVC, MAGIC2 = 33, NCP_WORDS };
enum { AV = 16, MV = 32, CV = 16, GV = 56, BV = 48 };	/* bytes per vector */
enum { IN, OUT, TMP, WEIGHT = 7, WMASK, LUT, NCP, GOLDEN, CUCODE };
enum { CHUNK_MAX = 0x17c00, HEAP = 0x1d800 };		/* half of the firmware's code cache; its heap */

static u32 get(const void *p, u32 ofs)
{
	u32 v;

	memcpy(&v, (const u8 *)p + ofs, 4);
	return v;
}

static int is_weight(u32 type) { return type == WEIGHT || type == WMASK || type == CUCODE; }

/* everything that the firmware would answer with abort() or a wild access is refused here */
int npu_parse(struct npu_net *t, const void *f, size_t size, char why[200])
{
#define BAD(...) return snprintf(why, 200, __VA_ARGS__), -EINVAL
	u8 use[NPU_AVS] = { 0 };	/* per address vector: 1 + memory type */
	u32 h[NCP_WORDS], i, core, chunk = 0, sum = 0;
	struct npu_map out[NPU_IO];
	static const struct { u32 ofs, cnt, len; const char *name; } tab[] = {
		{ AVO, AVC, AV, "address" }, { MVO, MVC, MV, "memory" }, { CVO, CVC, CV, "chunk" }, { GVO, GVC, GV, "group" } };

	memset(t, 0, sizeof(*t));
	if (size < sizeof(h) || size > 0x40000000)
		BAD("%zu bytes are no container", size);
	memcpy(h, f, sizeof(h));
	if (h[MAGIC1] != NPU_SIG1 || h[MAGIC2] != NPU_SIG2)
		BAD("magic numbers %08x %08x", h[MAGIC1], h[MAGIC2]);
	if (h[HVER] != 9 || h[IVER] != 8)
		BAD("container version %u, function library %u; the firmware wants 9 and 8", h[HVER], h[IVER]);
	if (h[HSIZE] < sizeof(h) || h[HSIZE] > size || h[HSIZE] & 3)
		BAD("header of %u bytes in a file of %zu", h[HSIZE], size);
	if (h[BVC] > (h[HSIZE] - sizeof(h)) / BV)
		BAD("%u blob vectors do not fit the header", h[BVC]);
	core = h[HSIZE] - BV * h[BVC];		/* the firmware copies only this part */
	if (core >= HEAP)
		BAD("header of %u bytes, the firmware's heap has %u", core, HEAP);
	if (h[BVC] && (h[BVO] & 3 || h[BVO] > size || size - h[BVO] < (u64)BV * h[BVC]))
		BAD("blob vectors at %u outside the file", h[BVO]);
	for (i = 0; i < 4; i++) {
		u32 o = h[tab[i].ofs], c = h[tab[i].cnt];

		if (c && (o & 3 || o < sizeof(h) || o > core || c > (core - o) / tab[i].len))
			BAD("%u %s vectors at %u outside the header of %u bytes", c, tab[i].name, o, core);
		if (!c && i != 1)
			BAD("no %s vector", tab[i].name);
	}
	*t = (struct npu_net){ .size = size, .hdr = h[HSIZE], .body = h[BODY], .av = h[AVO], .navs = h[AVC], .mv = h[MVO], .nmvs = h[MVC],
			       .cv = h[CVO], .ncvs = h[CVC], .gv = h[GVO], .ngvs = h[GVC], .id = h[NET_ID] };

	for (i = 0; i < t->ncvs; i++) {
		u32 ofs = get(f, t->cv + CV * i + 4), len = get(f, t->cv + CV * i + 8);
		u64 at = (u64)t->body + ofs;

		if (!len || len > CHUNK_MAX || len & 3)
			BAD("chunk %u has %u bytes, 4..%u in steps of 4 are possible", i, len, CHUNK_MAX);
		if (at & 3 || at + len > size || at < t->hdr)
			BAD("chunk %u at %llu + %u outside the body", i, (unsigned long long)at, len);
		if (get(f, t->cv + CV * i) != i)
			BAD("chunk %u has number %u", i, get(f, t->cv + CV * i));
		sum += get(f, t->cv + CV * i + 12);
	}
	if (sum != t->ngvs)
		BAD("the chunks count %u groups, the header %u", sum, t->ngvs);
	/* the firmware goes on to the next chunk whenever the chunk number of the next group is another one */
	for (i = 0; i < t->ngvs; i++) {
		u32 g[14], len;
		u64 code, isa;

		memcpy(g, (const u8 *)f + t->gv + GV * i, GV);
		if (g[0] != i)
			BAD("group %u has number %u", i, g[0]);
		if (g[7] != chunk && !(i && g[7] == chunk + 1))
			BAD("group %u is in chunk %u, expected %u or the next", i, g[7], chunk);
		chunk = g[7];
		if (chunk >= t->ncvs)
			BAD("group %u is in chunk %u of %u", i, chunk, t->ncvs);
		len = get(f, t->cv + CV * chunk + 8);
		code = (u64)g[2] + g[10];
		isa = (u64)g[2] + g[12];
		if (code & 3 || isa & 15 || g[13] & 15)
			BAD("group %u: M7 code at %llu, commands at %llu + %u are not aligned", i, (unsigned long long)code, (unsigned long long)isa, g[13]);
		if (code + g[11] > len || isa + g[13] > len)
			BAD("group %u leaves its chunk of %u bytes", i, len);
		if (g[13] && !g[6])
			BAD("group %u has commands but batch 0", i);
		if (g[5] & 16 && (g[5] & 2 || g[4]))	/* 16: waits until status is 0; 2: sets it */
			BAD("group %u would wait for ever: flags %x, status %u", i, g[5], g[4]);
	}
	if (chunk + 1 != t->ncvs)
		BAD("groups use %u of %u chunks", chunk + 1, t->ncvs);

	for (i = 0; i < t->nmvs; i++) {
		u32 m[8], a[4], was, len;
		struct npu_map *p;

		memcpy(m, (const u8 *)f + t->mv + MV * i, MV);
		if (m[7] >= t->navs)
			BAD("memory vector %u uses address vector %u of %u", i, m[7], t->navs);
		if (m[0] > CUCODE)
			BAD("memory vector %u has type %u", i, m[0]);
		if (m[0] > TMP && !is_weight(m[0]))
			continue;
		memcpy(a, (const u8 *)f + t->av + AV * m[7], AV);
		len = a[3];
		was = use[m[7]];
		if (was && is_weight(was - 1) != is_weight(m[0]))
			BAD("address vector %u is a weight and a buffer", m[7]);
		if (was == m[0] + 1 || (was && (m[0] == TMP || is_weight(m[0]))))
			continue;		/* seen before; an input or output beats an intermediate map */
		if (was && was != TMP + 1)
			BAD("address vector %u is an input and an output", m[7]);
		use[m[7]] = m[0] + 1;
		if (is_weight(m[0])) {
			if ((u64)a[1] + len > size)
				BAD("weights %u at %u + %u outside the file", m[7], a[1], len);
			continue;
		}
		if (len > 0x40000000)
			BAD("buffer %u has %u bytes", m[7], len);
		if (was)
			t->imb -= PAGE(len);
		if (m[0] == TMP) {
			t->imb += PAGE(len);
			continue;
		}
		if (!len)
			BAD("%s %u has no size", m[0] == IN ? "input" : "output", m[7]);
		if ((m[0] == IN ? t->nin : t->nout) == NPU_IO)
			BAD("more than %d inputs or outputs", NPU_IO);
		p = m[0] == IN ? &t->io[t->nin++] : &out[t->nout++];
		*p = (struct npu_map){ .av = m[7], .size = len, .format = m[1], .w = m[2], .h = m[3], .c = m[5] };
	}
	memcpy(t->io + t->nin, out, t->nout * sizeof(*out));
	return 0;
#undef BAD
}

long npu_alloc(struct npu *n, u32 size)
{
	u64 end = PAGE((u64)n->brk + size);
	long at = n->brk;

	if (!n->pool || end > n->info.pool_size)
		return FAIL(n, ENOMEM, "%u bytes do not fit the pool: %u of %llu used", size, n->brk, (unsigned long long)n->info.pool_size);
	n->brk = end;
	return at;
}

int npu_load(struct npu *n, struct npu_net *t, const void *ncp, size_t size)
{
	static u32 done[(NPU_AVS + 31) / 32];
	u32 pass, i, was = n->brk;
	int ret = npu_parse(t, ncp, size, n->why);
	long at;
	u8 *f;

	if (ret)
		return ret;
	if (!n->booted)
		return FAIL(n, ENXIO, "the firmware does not run");
	if ((n->nets & 0xff) == 0xff)
		return FAIL(n, ENOSPC, "%d networks are loaded", NPU_NETS);
	t->oid = __builtin_ctz(~n->nets);
	t->start = was;
	at = npu_alloc(n, size);
	if (at < 0)
		return at;
	f = n->pool + at;
	memcpy(f, ncp, size);
	memset(done, 0, sizeof(done));
	/* inputs and outputs first, since they beat intermediate maps with the same address vector */
	for (pass = 0; pass < 2; pass++)
		for (i = 0; i < t->nmvs; i++) {
			u32 mv = t->mv + MV * i, type = get(ncp, mv), k = get(ncp, mv + 28), av = t->av + AV * k, len = get(ncp, av + 12), v;

			if (pass != (type > OUT))
				continue;
			if (type == TMP)
				memset(f + mv + 16, 0, 4);	/* stride, as the driver; that of inputs and outputs stays as in the file */
			if (done[k / 32] >> (k & 31) & 1 || (type > TMP && !is_weight(type)))
				continue;
			done[k / 32] |= BIT(k & 31);
			if (type <= OUT || (type == TMP && !len))
				continue;
			if (type == TMP) {
				at = npu_alloc(n, len);
				if (at < 0)
					goto fail;
				memset(n->pool + at, 0, len);
				v = iova(n, at);
			} else {
				v = iova(n, t->start) + get(ncp, av + 4);
			}
			memcpy(f + av + 4, &v, 4);
		}
	at = npu_alloc(n, NPU_MIDS * AV * (t->nin + t->nout));
	if (at < 0)
		goto fail;
	t->vec = at;
	for (i = 0; i < t->nin + t->nout; i++) {
		at = npu_alloc(n, t->io[i].size);
		if (at < 0)
			goto fail;
		t->io[i].ofs = at;
		memset(n->pool + at, 0, t->io[i].size);
	}
	t->end = n->brk;
	n->nets |= BIT(t->oid);
	ret = npu_call(n, NPU_LOAD, t->oid, 0, t->hdr, iova(n, t->start));
	if (ret != -EPROTO || n->fw_err == 0x101)
		return ret;		/* loaded, or nobody knows: then number and memory stay taken until the next boot */
	n->nets &= ~BIT(t->oid);
	at = ret;
fail:
	n->brk = was;
	return at;
}

int npu_start(struct npu *n, struct npu_net *t, const u32 *ofs)
{
	u32 cnt = t->nin + t->nout, i;
	int mid;

	if (!n->free)
		return -EAGAIN;
	mid = next_mid(n);		/* each id has its array, which nobody touches before the answer */
	for (i = 0; i < cnt; i++) {
		const u32 v[4] = { t->io[i].av, iova(n, ofs ? ofs[i] : t->io[i].ofs), 0, t->io[i].size };

		if (ofs && (u64)ofs[i] + t->io[i].size > n->info.pool_size)
			return FAIL(n, EFAULT, "buffer %u leaves the pool", i);
		memcpy(n->pool + t->vec + AV * (cnt * mid + i), v, AV);
	}
	mid = npu_put(n, NPU_PROCESS, t->oid, t->fid + 1, cnt, iova(n, t->vec + AV * cnt * mid));
	if (mid >= 0)
		t->fid++;		/* the firmware wants growing numbers */
	return mid;
}

int npu_run(struct npu *n, struct npu_net *t)
{
	int mid = npu_start(n, t, NULL);

	return mid == -EAGAIN ? FAIL(n, EAGAIN, "all places are taken") : npu_wait(n, mid);
}

int npu_unload(struct npu *n, struct npu_net *t)
{
	int ret = npu_call(n, NPU_PURGE, t->oid, 0, 0, 0);

	if (!ret)
		ret = npu_call(n, NPU_UNLOAD, t->oid, 0, 0, 0);
	if (ret)
		return ret;		/* it may still write to its buffers: number and memory stay taken until the next boot */
	n->nets &= ~BIT(t->oid);
	if (!n->nets)
		n->brk = 0;
	else if (n->brk == t->end)
		n->brk = t->start;
	return 0;
}
