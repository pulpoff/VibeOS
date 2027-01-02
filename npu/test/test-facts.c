/* test-facts.c TABLE: lines "russian? question TAB english" in (2, 3: all that is known about it; 4: would the table know it), the answers out */
#include "../server/facts.c"
int main(int c, char **v)
{
	static char l[8192]; if (c < 2 || !facts_open(v[1])) return 1;
	while (fgets(l, sizeof l, stdin)) { char *e = strchr(l + 2, '\t'); l[strcspn(l, "\n")] = 0; if (e) *e++ = 0; const char *a = *l == '4' ? fact_missing(l + 2) ? "missing" : NULL : *l > '1' ? facts_about(l + 2, *l == '3') : fact_of(l + 2, e && *e ? e : NULL, *l == '1'); printf("%s\n", a ?: "-"); }
	return 0;
}
