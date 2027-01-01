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
	char failed[48];	/* the action that has just failed, in this turn; "": none */
	int tools_end, fixed;	/* text[0..tools_end) is the same for weeks, text[0..fixed) for one day */
	int len;
	char text[P_MAX];
};
void prompt_build(struct prompt *p, const char *body, int sees, int skip);	/* skip: so many of the oldest messages, up to the next question */
int prompt_sum(char *out);	/* two numbers and a sign in the user's last words: the sum, worked out here; 0: there is none */
/* the texts that are known before the model says them, for one request: rules as in engine.h.  at: where they go.  Returns their number, *l their length */
int prompt_rules(const struct prompt *p, const void *tok, int32_t *at, int max, int *l);
/* `<tool_call>...` in the model's words -> one call of `event` for each action: its name and its arguments, both ready to stand in JSON.  How many */
int prompt_called(const struct prompt *p, char *said, void (*event)(void *, int i, const char *name, const char *args), void *to);
int prompt_doubtful(const struct prompt *p, const char *said, float lead);	/* a look-up nobody asked for, or one that has just failed? */
#endif
