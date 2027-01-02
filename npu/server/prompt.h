/* SPDX-License-Identifier: GPL-3.0-or-later */
/* prompt.h: a chat request as LFM3's own text, and LFM3's text as an answer */
#ifndef PROMPT_H
#define PROMPT_H
#include <stdint.h>
enum { P_MAX = 6 << 20 };
struct prompt {
	const char *tools;	/* the request's list of actions, NULL: none on offer */
	const char *picture;	/* the newest picture, "data:image/...": still in the request; NULL: none */
	int thinks;		/* the answer begins with a thought that is not passed on */
	int looked;		/* the picture shows an app's screen and Vibe asks for the next step; else the user asks about it and gets an answer, no action */
	int asked;		/* the last message is the user's: a question, not the next step of a task */
	int ask;		/* a question about the world, in Russian or English */
	int doubted;		/* the model does not know the answer to the newest question; it was to be looked up */
	char question[400];	/* that question */
	int russian;		/* it is told to answer in Russian */
	char failed[48];	/* the action that has just failed, in this turn; "": none */
	int leans;		/* the newest question leans on what was said before: "call him" */
	int turn;		/* where the newest message of the user begins; text[fixed..turn) is what was said before it */
	int tools_end, fixed;	/* text[0..tools_end) is the same for weeks, text[0..fixed) for one day */
	int len;
	char text[P_MAX];
};
void prompt_build(struct prompt *p, const char *body, int sees, int skip);	/* skip: so many of the oldest messages, up to the next question */
/* LFM3 knows in English much of what it gets wrong in Russian, and behind an answer its inside tells whether it has made it up (main.c, truth).  So such a question is
 * first put into English and answered there in a few words, unseen and outside the conversation; if it is true, the answer in the user's language follows on
 * the next line.  prompt_aside: what the detour begins with, always the same; prompt_aside_ask: the rest */
extern const char prompt_aside[];
int prompt_aside_ask(const struct prompt *p, char *out, int max);
int prompt_russian(const struct prompt *p);
int prompt_named(const struct prompt *p);	/* it asks for a country, a city, a currency or a language: names.h knows those.  Not for the planet Mercury, a town in Nevada */
int prompt_sign(const char *known);	/* "...? Au." */
int prompt_looks(const struct prompt *p);	/* may it be looked up in the web, and has that not just failed? */
void prompt_doubt(const struct prompt *p);	/* it is being looked up */
int prompt_sum(char *out);	/* two numbers and a sign in the user's last words: the sum, worked out here; 0: there is none */
/* the texts that are known before the model says them, for one request: rules as in engine.h.  at: where they go.  Returns their number, *l their length */
int prompt_rules(const struct prompt *p, const void *tok, int32_t *at, int max, int *l);
/* `<tool_call>...` in the model's words -> one call of `event` for each action: its name and its arguments, both ready to stand in JSON.  How many */
int prompt_called(const struct prompt *p, char *said, void (*event)(void *, int i, const char *name, const char *args), void *to);
int prompt_doubtful(const struct prompt *p, const char *said, float lead);	/* a look-up nobody asked for, or one that has just failed? */
#endif
