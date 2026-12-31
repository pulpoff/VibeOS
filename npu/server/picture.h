/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PICTURE_H
#define PICTURE_H
#include "engine.h"
int picture_patches(const char *url, struct shared *s);		/* fills in s->patches, down, across; 0: not a picture */
#endif
