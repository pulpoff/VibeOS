/* SPDX-License-Identifier: GPL-3.0-or-later */
/* engine.h: what the server asks of a phone's chip.  One file per chip fills in a `struct engine`; the server takes the one whose phone this is:
 *   ../dsp/engine.c           the compute DSP of the POCO X3 NFC (SM7150)
 *   ../exynos9820/engine.c    the NPU of the Galaxy S10e
 *
 * The server is one process in epoll.  It forks one process for the engine, before anything large is loaded; open() and serve() below run in
 * there and may block.  Where `lanes` is 2 there are two such processes, each with a `struct shared` of its own: one for JOB_LOAD to JOB_LOOK, one
 * for JOB_HEAR and JOB_SAY, and they work at the same time.  Both sides see `struct shared` (an anonymous shared mapping): the server fills in a job and rings, the engine answers and
 * rings back.  No threads, no locks: only one job is under way at a time in each, and each field has one writer.  When a job cannot be done because the
 * chip refuses, the engine's process ends; the server starts another one for the next job. */
#ifndef ENGINE_H
#define ENGINE_H
#include <stdint.h>

enum {
	E_CTX = 8192,			/* tokens of a conversation, the answer included */
	E_WORDS = 1024 + 512,		/* tokens of one answer, a hidden thought included */
	E_RULES = 8192, E_VOCABULARY = 1 << 17,	/* more than any of the models has */
	E_ROWS = 320, E_WIDTH = 2048,	/* a picture's rows, and the numbers in one */
	E_SAY = 512,			/* tokens spoken in one breath */
	E_SOUND = 24000 * 40,		/* samples: 40 s at 24 kHz, a minute at 16 kHz */
	E_TEXT = 16384,
	E_ALWAYS = -1000,
	J_LINE = 1, J_ONLY_ACT = 2, J_NEVER_ACT = 4,	/* ONLY: when it is no order nothing is written, NEVER: when it is one */
	E_GUESSES = 8, E_GUESS = 14,
	E_MIND = 5 * 2048,		/* what the model holds behind five of its layers, for one word */
};
enum engine_table {	/* a bit for each of E_VOCABULARY tokens */
	T_STOPS,		/* ends the writing as `end` does */
	T_ASKS,			/* ends a question: behind it comes the answer */
	T_ENDS,			/* ends the answer proper: a full stop, a bracket, a line */
	T_SINGLE,		/* a single letter: a full stop behind it ends nothing */
	TABLES_
};
enum engine_job {
	JOB_NONE,
	JOB_LOAD,	/* bring in `model`, and the text kept in `from`, nothing else: what is asked next goes faster */
	JOB_READ,	/* read tokens[0..n) after the text kept in `from`, then keep the text in the file `keep`; nothing is written */
	JOB_WRITE,	/* read tokens[0..n) after the text kept in `from`, then write at most `max` tokens, until `end` */
	JOB_GUESS,	/* read tokens[0..n) as JOB_WRITE does, then write the `guesses` best answers side by side, each from another first word up to the end of its
			 * sentence -> guess[].  The text stands in the chip as before them.  Behind the tokens: three tables of E_VOCABULARY bits: may be a
			 * first word; ends an answer; a single letter, behind which a full stop ends nothing */
	JOB_LOOK,	/* `patches`: down * across rows of 768 bytes (colour, line, column, each value - 128; the four patches of a 2 x 2 block follow
			 * each other).  Its result, down * across / 4 rows, stands where JOB_WRITE's tokens are negative: token -1 - i is row i */
	JOB_HEAR,	/* sound[0..n): 16 kHz, one channel, 16 bits -> text (UTF-8); `language` is a code ("ru"): only what it is written with; "" when nobody knows */
	JOB_SAY,	/* tokens[0..n): the own symbols of `voice` (a pack), stress[0..n) -> sound at `rate`, a piece at a time; rate 0: too long */
	JOBS
};
enum { MODEL_WORDS, MODEL_SEES };	/* two language models: one for words and actions, one that sees */

struct shared {
	/* the server's */
	volatile int32_t job;		/* the engine sets it back to JOB_NONE when it is done, and rings */
	volatile int32_t stop;		/* 1: nobody wants the rest */
	int32_t model, n, max, end;
	int32_t down, across;
	int32_t on;			/* JOB_WRITE or JOB_READ goes on behind the last JOB_WRITE's words (all but the newest, which was never read), as they stand in the
					 * chip; `from` is not looked at */
	int32_t rows;			/* JOB_WRITE: so many rows of the last JOB_LOOK stand among the tokens */
	int32_t judge;			/* JOB_WRITE: J_..., 0: `act` is judged by its lead.  Behind everything else stand E_MIND / 5 + 1 floats, a line through what the
					 * model holds behind its 18th layer after the last word read: above it the first word is `act`, below it is not.  `lead` is the distance */
	int32_t act;			/* the token that begins an action, 0: none on offer.  As the first word it is only taken when it leads the next best */
	float bar;			/* by more than this (natural units); E_ALWAYS: it is taken whatever it does */
	int32_t nrules, lrules;		/* behind the tokens: rules {length of the sign, of the text, first and last forced place, sign, text}.  Once `act` was
					 * written, whenever the last words are a rule's sign, its text is laid down: the engine checks it in one pass and keeps what
					 * the model agrees with, and in the forced places whatever stands there.  An engine may leave the rules alone */
	int32_t guesses;
	int32_t stops;			/* JOB_WRITE: a short answer behind a question; four more tables of bits stand behind all that, see enum engine_table */
	int32_t minds;			/* JOB_WRITE: fill `mind` */
	int32_t without;		/* JOB_WRITE: behind the tokens and the rules stands a bit for each of E_VOCABULARY tokens: 1: not to be written */
	int32_t quick;			/* JOB_HEAR: a first look at a sentence that goes on, quickly rather than as well as can be */
	int32_t speaker; float speed, pitch;
	char from[256], keep[256];	/* files; from "" begins with nothing */
	char language[8], voice[64];
	int32_t tokens[E_CTX + E_RULES + TABLES_ * E_VOCABULARY / 32];
	uint8_t stress[E_CTX];
	int8_t patches[E_ROWS * 4 * 768] __attribute__((aligned(4096)));
	/* the engine's */
	volatile int32_t written;	/* words[0..written) are there, or sound[0..written); stored after them (__ATOMIC_RELEASE) */
	int32_t words[E_WORDS];
	int32_t passes, rate;
	float lead;			/* by how much `act` led as the first word, -99: it did not */
	int32_t mind[2][E_MIND];	/* with `stops`: behind the last word of the answer proper ("Jules Verne", before the full stop), if there is one; and behind the last word written but one */
	int32_t proper;			/* there is one */
	struct guess { float lead; int32_t n, end, token[E_GUESS]; } guess[E_GUESSES];	/* lead: of its first word before the best of all, at most 0; end: the word that ended it, not among its n */
	int32_t inside[E_GUESSES][E_MIND];	/* behind the last of its n words */
	float read_ms, write_ms;
	char text[E_TEXT];
	int16_t sound[E_SOUND];		/* the server's for JOB_HEAR, the engine's for JOB_SAY */
};

/* What can be put on the phone, one directory each under the models' directory.  It is downloaded as its makers publish it and then put into the
 * chip's own form once, by vibeos-npu-convert WHAT FROM TO, step by step; the originals go when the last step is done. */
struct engine_pack {
	const char *id, *kind;		/* "chat", "eyes", "hearing", "voice" */
	struct { const char *what, *from, *to; } step[6];
};
struct engine {
	const char *name;		/* "DSP" */
	int (*here)(void);		/* is this its phone, and may we use the chip? */
	unsigned can;			/* 1 << JOB_... */
	const struct engine_pack *packs;	/* ends with an id of NULL */
	int lanes;
	const char *state;		/* version of the files JOB_READ keeps */
	/* the server's process: the word list of a language model; 0: it is not there */
	int (*vocabulary)(const char *dir, int model, const void **tok, const int32_t **order);
	/* the engine's process */
	int (*open)(const char *dir, struct shared *s);		/* 0: failed */
	int (*serve)(struct shared *s);				/* one job; 0: the chip refused, this process is of no more use */
};
extern const struct engine engine_sm7150;	/* dsp/engine.c */
void engine_ring(struct shared *s);		/* there is something new to look at; serve()'s return rings by itself */
#endif
