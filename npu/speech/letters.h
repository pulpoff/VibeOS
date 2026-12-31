/* SPDX-License-Identifier: GPL-3.0-or-later */
/* letters.h: which letters each language of the hearing model is written with, besides a to z for those in Latin script.  Where the speaker's
 * language is known, pieces with other letters are left out of the choice: the model mixes neighbours up otherwise ("Будільник" for "Будильник"). */
#ifndef LETTERS_H
#define LETTERS_H
static const struct { char code[4]; int latin; const char *letters; } LETTERS[] = {
	{ "be", 0, "абвгдеёжзійклмнопрстуўфхцчшыьэюяАБВГДЕЁЖЗІЙКЛМНОПРСТУЎФХЦЧШЫЬЭЮЯ" },
	{ "ru", 0, "абвгдеёжзийклмнопрстуфхцчшщъыьэюяАБВГДЕЁЖЗИЙКЛМНОПРСТУФХЦЧШЩЪЫЬЭЮЯ" },
	{ "uk", 0, "абвгґдеєжзиіїйклмнопрстуфхцчшщьюяАБВГҐДЕЄЖЗИІЇЙКЛМНОПРСТУФХЦЧШЩЬЮЯ" },
	{ "de", 1, "äöüßÄÖÜ" }, { "en", 1, "é" }, { "es", 1, "áéíñóúüÁÉÍÑÓÚÜ¿¡" }, { "fr", 1, "àâæçéèêëîïôœùûüÿÀÂÆÇÉÈÊËÎÏÔŒÙÛÜŸ" },
	{ "hr", 1, "čćđšžČĆĐŠŽ" }, { "it", 1, "àèéìíîòóùúÀÈÉÌÍÎÒÓÙÚ" }, { "pl", 1, "ąćęłńóśźżĄĆĘŁŃÓŚŹŻ" },
};
#endif
