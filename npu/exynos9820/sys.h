/* SPDX-License-Identifier: GPL-3.0-or-later */
/* what the library wants from the system: sys.c = /dev/npu0, mock.c = a firmware of our own in the same process */
#ifndef SYS_H
#define SYS_H
#include <stddef.h>
#include <stdint.h>

int sys_open(void);				/* 0 or -errno */
void sys_close(void);
int sys_fd(void);				/* for poll(), -1 if there is none */
int sys_ioctl(unsigned long req, unsigned long arg);
void *sys_map(uint64_t off, size_t len);	/* NULL: errno */
void sys_unmap(void *p, size_t len);
int sys_wait(int ms);				/* sleeps until an interrupt: 1, time over: 0, or -errno */
uint64_t sys_ns(void);

#ifdef NPU_MOCK
uint32_t mock_read(const volatile uint32_t *p);
void mock_write(volatile uint32_t *p, uint32_t v);
#endif
#endif
