/* SPDX-License-Identifier: GPL-3.0-or-later */
/* engine.h: what the server asks of a phone's chip.  One file per chip fills in `struct engine`:
 *   ../dsp/engine.c           the compute DSP of the POCO X3 NFC (SM7150)
 *   ../exynos9820/engine.c    the NPU of the Galaxy S10e
 *
 * The server is one process in epoll.  It forks one process for the engine, once, before anything large is loaded; `serve` below runs in there and
 * may block.  Both sides see `struct shared` (an anonymous shared mapping): the server fills in a job and rings, the engine answers and rings back.
 * No threads, no locks: only one job is under way at a time, and each field has one writer. */
#ifndef ENGINE_H
#define ENGINE_H
#include <stdint.h>

enum { E_CTX = 8192, E_WORDS = 16384, E_RULES = 8192, E_SOUND = 16000 * 40, E_TEXT = 8192, E_ROWS = 320, E_WIDTH = 2048 };
enum engine_job {
	JOB_NONE,
	JOB_LOAD,	/* bring in `model`: 0 words and actions, 1 the one that sees (a chip without it says no in `can`) */
	JOB_READ,	/* read tokens[0..n) after the kept state (from_state) or from nothing, then keep the state in `state` (a file name); nothing is written */
	JOB_WRITE,	/* read tokens[0..n) after the kept state, then write at most `max` tokens until `end` */
	JOB_LOOK,	/* `patches`: down * across rows of 768 bytes (colour, line, column, each value - 128; the four patches of a 2 x 2 block follow
			 * each other).  Its result, down * across / 4 rows, stands where JOB_WRITE's tokens are negative: token -1 - i is row i */
	JOB_HEAR,	/* sound[0..n): 16 kHz, one channel, 16 bits -> text (UTF-8) in `language` (a code, "" unknown) */
	JOB_SAY,	/* ids[0..n): the voice's own symbols, `voice`, `speaker` -> sound at `rate` */
};
struct shared {
	/* the server's */
	int32_t job, model, n, max, end, from_state, down, across, speaker;
	int32_t act;			/* the token that begins an action, 0: none on offer.  As the first word it is only taken when it leads the next best */
	float bar;			/* by more than this (natural units) */
	int32_t nrules, lrules;		/* rules behind the tokens: {length of the sign, of the text, first and last forced place, sign, text}.  Once `act` was written,
					 * whenever the last words are a rule's sign, its text is laid down: the engine checks it in one pass and keeps what the model
					 * agrees with, in the forced places whatever stands there */
	volatile int32_t stop;		/* 1: nobody wants the rest */
	char state[256], language[8], file[256];
	int32_t tokens[E_CTX + E_RULES];
	int8_t patches[E_ROWS * 4 * 768] __attribute__((aligned(4096)));
	/* the engine's */
	volatile int32_t written;	/* words[0..written) are there; stored after them (__ATOMIC_RELEASE) */
	int32_t words[E_WORDS];
	int32_t failed, passes, rate;
	float lead;			/* by how much `act` led as the first word, -99: it did not */
	float read_ms, write_ms;
	char text[E_TEXT];
	int16_t sound[E_SOUND];		/* JOB_HEAR's from the server, JOB_SAY's from the engine; `written` counts samples there, so that they can be played as they come */
};
struct engine {
	const char *name, *device;	/* "DSP"; the file whose presence means this phone has it */
	unsigned can;			/* 1 << JOB_...: what it can do */
	int (*open)(const char *dir, struct shared *s);	/* in the engine's process, first: `dir` holds the converted models.  0: failed */
	void (*serve)(struct shared *s);			/* one job; s->failed says how it went */
	void (*close)(void);
};
extern const struct engine engine_here;	/* the one this build is for */
#endif
