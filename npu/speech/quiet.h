/* SPDX-License-Identifier: GPL-3.0-or-later */
/* quiet.h: where to cut a long recording: the middle of the quietest tenth of a second in the second half of x[0..n).  16 kHz; one pass */
#ifndef QUIET_H
#define QUIET_H
#include <stdint.h>
static inline int quiet_place(const int16_t *x, int n)
{
	enum { W = 1600 };
	int64_t sum = 0, least = INT64_MAX; int at = n;
	for (int i = n / 2; i < n; i++) {
		sum += (int32_t)x[i] * x[i];
		if (i - n / 2 >= W) sum -= (int32_t)x[i - W] * x[i - W];
		if (i - n / 2 >= W - 1 && sum < least) least = sum, at = i + 1 - W / 2;
	}
	return at;
}
#endif
