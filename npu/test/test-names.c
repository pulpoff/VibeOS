/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "../server/names.c"
#include <assert.h>
int main(void)
{
	static const char *const P[][2] = { { "City in Egypt\4Cairo", "Каир" }, { "Japan", "Япония" }, { "Yen", "иена" } }; char d[] = "/tmp/namesXXXXXX", p[256]; assert(mkdtemp(d));
	snprintf(p, sizeof p, "%s/ru", d); mkdir(p, 0700); strcat(p, "/LC_MESSAGES"); mkdir(p, 0700); strcat(p, "/iso_4217.mo");
	uint32_t h[7 + 12] = { 0x950412deu, 0, 3, 28, 28 + 24, 0, 0 }; char text[256]; uint32_t at = 0;
	for (int k = 0; k < 2; k++) for (int i = 0; i < 3; i++) { const int n = strlen(P[i][k]); h[7 + k * 6 + 2 * i] = n; h[8 + k * 6 + 2 * i] = sizeof h + at; memcpy(text + at, P[i][k], n + 1); at += n + 1; }
	FILE *f = fopen(p, "w"); fwrite(h, sizeof h, 1, f); fwrite(text, at, 1, f); fclose(f); setenv("VIBEOS_NPU_LOCALES", d, 1);
	assert(!strcmp(name_translated(" Cairo.", "ru"), "Каир") && !strcmp(name_translated("the yen", "ru"), "Иена") && !strcmp(name_translated("JAPAN", "ru"), "Япония") && !strcmp(name_translated("Cairo, Egypt", "ru"), "Каир") && !strcmp(name_translated("Cairo (on the Nile).", "ru"), "Каир") && !strcmp(name_translated("Japanese yen", "ru"), "Иена") && !strcmp(name_translated("Cairó", "ru"), "Каир") && !name_translated("Kairo", "ru") && !name_translated("", "ru") && !name_translated("Cairo", "de"));
	assert(!truncate(p, sizeof h + 4)); assert(!name_translated("Cairo", "xx") && !name_translated("Yen", "ru"));		/* half a file */
	unlink(p); puts("ok"); return 0;
}
