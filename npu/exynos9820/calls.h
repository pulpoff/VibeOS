/* SPDX-License-Identifier: GPL-3.0-or-later */
/* calls.h: the calls in the model's words -> the protocol's tool calls, checked against the tools' own descriptions. Included after event() by the servers of chat.h. */
static const char *kind(const char *tool, const char *par)	/* "type" of a tool's parameter, NULL: it has none of that name */
{
	for (const char *i = item(tooldefs); i; i = next(i)) { const char *f = member(i, "function"); if (!f) f = i; if (is(member(f, "name"), tool)) { const char *p = member(member(member(f, "parameters"), "properties"), par); return p ? member(p, "type") ?: "\"string\"" : NULL; } }
	return NULL;
}
static const char *allowed(const char *tool, const char *par)	/* the list of a parameter's values, its own or its items'; NULL: free */
{
	for (const char *i = item(tooldefs); i; i = next(i)) { const char *f = member(i, "function"); if (!f) f = i; if (is(member(f, "name"), tool)) { const char *p = member(member(member(f, "parameters"), "properties"), par), *e = member(p, "enum"); return e ? e : member(member(p, "items"), "enum"); } }
	return NULL;
}
static int nearest(const char *list, const char *v, int len, char *out)	/* "Mon" or "Monday" -> "monday"; 0: none is near */
{
	char e[64]; int n = len < 3 ? len : 3;
	for (int whole = 1; whole >= 0; whole--) for (const char *i = item(list); i; i = next(i)) { int l = text(i, e, sizeof e); if (whole ? l == len && !strncasecmp(e, v, l) : l >= n && !strncasecmp(e, v, n)) return sprintf(out, "%s", e); }
	return 0;
}
static void called(struct conn *c, char *s)	/* <tool_call> ... in the model's words -> the protocol's tool calls */
{
	static char args[1 << 16], d[1 << 17], esc[1 << 17];
	for (char *f; (f = strstr(s, "<function=")); s = f) {
		char *name = f + 10, *e = strchr(name, '>'), *stop; int n = 0, k = 0; if (!e) return;
		*e = 0; f = e + 1; stop = strstr(f, "</function>"); if (stop) *stop = 0;
		args[n++] = '{';
		for (char *p = f; (p = strstr(p, "<parameter="));) {
			char *key = p + 11, *v0 = strchr(key, '>'), *z; if (!v0) break; char *v = v0;
			*v++ = 0; if (*v == '\n') v++; z = strstr(v, "</parameter>"); if (z) *z = 0; else z = v + strlen(v);
			char *t = z; while (t > v && t[-1] == '\n') *--t = 0;
			const char *ty = kind(name, key); int str = is(ty, "string"), ok = ty != NULL;
			if (ok && !str) ok = is(ty, "boolean") ? !strcmp(v, "true") || !strcmp(v, "false") : is(ty, "array") ? *v == '[' : is(ty, "object") ? *v == '{' : *v && strspn(v, "0123456789.-") == strlen(v);
			char at[8]; if (ok && str && !strcmp(key, "time") && spoken_time(at)) v = at;
			else if (ok && str && !strcmp(key, "label") && !heard(v)) ok = 0;	/* a name the user did not give */
			static char fit[2048]; const char *few = ok ? allowed(name, key) : NULL;
			if (few && str) { if (nearest(few, v, strlen(v), fit)) v = fit; else ok = 0; }
			else if (few && *v == '[') { int m = 1, k2 = 0; char e[64], g[64]; fit[0] = '['; for (const char *i = item(v); i && m < 1900; i = next(i)) { int l = text(i, e, sizeof e); if (nearest(few, e, l, g)) m += sprintf(fit + m, "%s\"%s\"", k2++ ? ", " : "", g); } fit[m++] = ']'; fit[m] = 0; if (k2) v = fit; else ok = 0; }
			if (ok) { n += sprintf(args + n, "%s\"%s\": ", k++ ? ", " : "", key); if (str) { args[n++] = '"'; n += quoted(v, strlen(v), args + n); args[n++] = '"'; } else n += sprintf(args + n, "%s", v); }
			p = z + 1;
		}
		args[n++] = '}'; args[n] = 0; quoted(args, n, esc);
		snprintf(d, sizeof d, "\"tool_calls\":[{\"index\":%d,\"id\":\"call_%ld_%d\",\"type\":\"function\",\"function\":{\"name\":\"%s\",\"arguments\":\"%s\"}}]", calls, (long)time(NULL), calls, name, esc);
		event(c, d, "null"); calls++; snprintf(lastcall, sizeof lastcall, "%s", name); f = stop ? stop + 1 : f + strlen(f);
	}
}
