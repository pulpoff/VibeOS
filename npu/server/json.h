/* SPDX-License-Identifier: GPL-3.0-or-later */
/* json.h: JSON as it lies in the request.  Values are found by walking, strings are copied out where they are needed; nothing is built */
#ifndef JSON_H
#define JSON_H
#include <stdio.h>
#include <string.h>
#define J static inline __attribute__((unused))

J const char *js_ws(const char *p) { while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') p++; return p; }
J const char *js_over(const char *p)		/* behind the value at p */
{
	int deep = 0;
	p = js_ws(p);
	do {
		if (*p == '"') { for (p++; *p && *p != '"'; p++) if (*p == '\\' && p[1]) p++; if (*p) p++; }
		else if (*p == '{' || *p == '[') deep++, p++;
		else if (*p == '}' || *p == ']') deep--, p++;
		else if (!*p) return p;
		else if (strchr(",: \n\t\r", *p)) p++;
		else while (*p && !strchr(",:]} \n\t\r", *p)) p++;
	} while (deep > 0);
	return p;
}
J const char *js_member(const char *o, const char *key)	/* the value of a member, NULL: none */
{
	size_t n = strlen(key);
	if (!o || *(o = js_ws(o)) != '{') return NULL;
	for (o = js_ws(o + 1); *o == '"'; o = js_ws(*o == ',' ? o + 1 : o)) {
		const char *k = o + 1; int hit = !strncmp(k, key, n) && k[n] == '"';
		if (*(o = js_ws(js_over(o))) != ':') return NULL;
		o = js_ws(o + 1);
		if (hit) return !strncmp(o, "null", 4) ? NULL : o;
		o = js_ws(js_over(o));
	}
	return NULL;
}
J const char *js_item(const char *a) { return a && *(a = js_ws(a)) == '[' && *(a = js_ws(a + 1)) != ']' && *a ? a : NULL; }	/* the first of a list */
J const char *js_next(const char *v) { v = js_ws(js_over(v)); return *v == ',' ? js_ws(v + 1) : NULL; }
J int js_is(const char *v, const char *s) { size_t n = strlen(s); return v && *v == '"' && !strncmp(v + 1, s, n) && v[n + 1] == '"'; }
J int js_utf8(char *o, unsigned c)
{
	if (c < 128) { *o = c; return 1; }
	if (c < 2048) { o[0] = 192 | c >> 6; o[1] = 128 | (c & 63); return 2; }
	if (c < 65536) { o[0] = 224 | c >> 12; o[1] = 128 | (c >> 6 & 63); o[2] = 128 | (c & 63); return 3; }
	o[0] = 240 | c >> 18; o[1] = 128 | (c >> 12 & 63); o[2] = 128 | (c >> 6 & 63); o[3] = 128 | (c & 63); return 4;
}
J int js_hex(const char *p, unsigned *c)	/* four digits */
{
	*c = 0;
	for (int i = 0; i < 4; i++) { int d = p[i] >= '0' && p[i] <= '9' ? p[i] - '0' : (p[i] | 32) >= 'a' && (p[i] | 32) <= 'f' ? (p[i] | 32) - 'a' + 10 : -1; if (d < 0) return 0; *c = *c << 4 | d; }
	return 1;
}
J int js_text(const char *v, char *o, int max)	/* a string without its quotes and escapes, at most max - 1 bytes and a 0 */
{
	int n = 0;
	if (max < 6 || !v || *v != '"') { if (max > 0) *o = 0; return 0; }
	for (v++; *v && *v != '"' && n < max - 5; v++) {
		unsigned c, d;
		if (*v != '\\') { o[n++] = *v; continue; }
		if (!*++v) break;
		if (*v == 'n') o[n++] = '\n';
		else if (*v == 't') o[n++] = '\t';
		else if (*v == 'r' || *v == 'b' || *v == 'f') continue;
		else if (*v == 'u' && js_hex(v + 1, &c)) {
			v += 4;
			if (c >> 10 == 54 && v[1] == '\\' && v[2] == 'u' && js_hex(v + 3, &d)) v += 6, c = 65536 + ((c & 1023) << 10 | (d & 1023));
			if (c) n += js_utf8(o + n, c);
		} else o[n++] = *v;
	}
	o[n] = 0;
	return n;
}
J int js_spaced(const char *v, char *o, int max)	/* a value with ", " and ": ", as the model was taught */
{
	const char *e = js_over(v); int n = 0;
	for (v = js_ws(v); v < e && n < max - 8; v++) {
		if (*v == '"') {
			do { if (*v == '\\') o[n++] = *v++; o[n++] = *v++; } while (v < e && *v != '"' && n < max - 8);
			o[n++] = '"';
			continue;
		}
		if (strchr(" \n\t\r", *v)) continue;
		o[n++] = *v;
		if (*v == ',' || *v == ':') o[n++] = ' ';
	}
	o[n] = 0;
	return n;
}
J int js_whole(const char *s, int len)	/* s[0..len) without a last letter (UTF-8) of which a part is missing */
{
	for (int i = 1; i <= 4 && i <= len; i++) {
		const unsigned char c = s[len - i];
		if ((c & 0xc0) == 0x80) continue;
		return i < (c < 0xc0 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4) ? len - i : len;
	}
	return len;
}
J int js_quoted(const char *s, int len, char *o, int max)	/* the inside of a string */
{
	int n = 0;
	for (int i = 0; i < len && n < max - 8; i++) {
		unsigned char c = s[i];
		if (c == '"' || c == '\\') o[n++] = '\\', o[n++] = c;
		else if (c == '\n') o[n++] = '\\', o[n++] = 'n';
		else if (c < 32) n += sprintf(o + n, "\\u%04x", c);
		else o[n++] = c;
	}
	o[n] = 0;
	return n;
}
#undef J
#endif
