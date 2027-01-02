/* SPDX-License-Identifier: GPL-3.0-or-later */
/* facts.h: "Who directed Stalker?" -> "Andrei Tarkovsky", from a table (Wikidata, CC0) in one file.  A small model has room for the language or for the facts, not for
 * both: what stands in the table it neither has to know nor can make up.  A question is a relation and a name; what is found is found in one look */
#ifndef FACTS_H
#define FACTS_H
int facts_open(const char *file);	/* 1: it is there */
/* the answer as a sentence of its own in Russian or English, NULL: not in the table.  english: the same question in English (the model's), or NULL.  A name that
 * stands only in there and not in the user's own words does not count: the model has put a better known one in its place */
const char *fact_of(const char *question, const char *english, int russian);
/* what the table knows about the one name in a question: a line for the model to read, NULL: no name, or nothing known */
const char *facts_about(const char *question, int russian);
/* fact_of() has found nothing: 1, if the question is one that the table would know the answer of (who wrote, who directed, the capital of).  Then the name is rare or made up */
int fact_missing(const char *question);
#endif
