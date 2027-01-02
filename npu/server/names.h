/* SPDX-License-Identifier: GPL-3.0-or-later */
/* names.h: "Cairo" -> "Каир", from the translations the phone has anyway: cities (libgweather), countries, currencies and languages (iso-codes).  LFM3 knows many a
 * name in English and not in Russian, and then makes one up */
#ifndef NAMES_H
#define NAMES_H
const char *name_translated(const char *english, const char *language);	/* language: "ru"; NULL: not in there */
#endif
