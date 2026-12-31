/* SPDX-License-Identifier: GPL-3.0-or-later */
/* the real device: /dev/npu0, its interrupts through an edge-triggered epoll */
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <sys/epoll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include "npu_ioctl.h"
#include "sys.h"

static int dev = -1, ep = -1;

int sys_open(void)
{
	struct epoll_event e = { .events = EPOLLIN | EPOLLET };
	int ret;

	dev = open("/dev/npu0", O_RDWR | O_CLOEXEC);
	ep = dev < 0 ? -1 : epoll_create1(EPOLL_CLOEXEC);
	if (ep >= 0 && !epoll_ctl(ep, EPOLL_CTL_ADD, dev, &e))
		return 0;
	ret = -errno;
	sys_close();
	return ret;
}

void sys_close(void)
{
	if (ep >= 0)
		close(ep);
	if (dev >= 0)
		close(dev);
	dev = ep = -1;
}

int sys_fd(void) { return dev; }
int sys_ioctl(unsigned long req, unsigned long arg) { return ioctl(dev, req, arg) < 0 ? -errno : 0; }

void *sys_map(uint64_t off, size_t len)
{
	void *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, dev, off);

	return p == MAP_FAILED ? NULL : p;
}

void sys_unmap(void *p, size_t len) { munmap(p, len); }

int sys_wait(int ms)
{
	struct epoll_event e;
	struct npu_event ev;
	int n = epoll_wait(ep, &e, 1, ms);

	if (n <= 0)
		return n ? -errno : 0;
	/* re-arms: what arrives from here on is a new edge, what came before is found in the rings afterwards */
	return read(dev, &ev, sizeof(ev)) < 0 ? -errno : 1;
}

uint64_t sys_ns(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000000000ull + t.tv_nsec;
}
