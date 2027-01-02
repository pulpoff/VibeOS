/* SPDX-License-Identifier: GPL-3.0-or-later */
/* chat.h: a request in the usual chat protocol -> LFM3's own chat text, and what the user said for the values the model reads badly.
 * Included by the servers (dsp/serve.c on the POCO's DSP, npu/serve.c on the Galaxy S10e's neural processor), which bring `prompt`, `tools_end` and `tooldefs`. */
/* ---- JSON as it lies in the request: values are found by walking, strings are copied out where they are needed */
static const char *ws(const char *p) { while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') p++; return p; }
static const char *over(const char *p)		/* behind the value at p */
{
	int deep = 0; p = ws(p);
	do {
		if (*p == '"') { for (p++; *p && *p != '"'; p++) if (*p == '\\' && p[1]) p++; if (*p) p++; }
		else if (*p == '{' || *p == '[') deep++, p++;
		else if (*p == '}' || *p == ']') deep--, p++;
		else if (!*p) return p;
		else if (*p == ',' || *p == ':' || *p == ' ' || *p == '\n' || *p == '\t' || *p == '\r') p++;
		else while (*p && !strchr(",:]} \n\t\r", *p)) p++;
	} while (deep > 0);
	return p;
}
static const char *member(const char *o, const char *key)	/* the value of a member, NULL: none */
{
	size_t n = strlen(key);
	if (!o || *(o = ws(o)) != '{') return NULL;
	for (o = ws(o + 1); *o == '"'; o = ws(*o == ',' ? o + 1 : o)) {
		const char *k = o + 1; int hit = !strncmp(k, key, n) && k[n] == '"';
		o = ws(over(o)); if (*o != ':') return NULL;
		o = ws(o + 1); if (hit) return !strncmp(o, "null", 4) ? NULL : o;
		o = ws(over(o));
	}
	return NULL;
}
static const char *item(const char *a) { return a && *(a = ws(a)) == '[' && *(a = ws(a + 1)) != ']' ? a : NULL; }
static const char *next(const char *v) { v = ws(over(v)); return *v == ',' ? ws(v + 1) : NULL; }
static int utf8(char *o, unsigned c) { if (c < 128) { *o = c; return 1; } if (c < 2048) { o[0] = 192 | c >> 6; o[1] = 128 | (c & 63); return 2; } if (c < 65536) { o[0] = 224 | c >> 12; o[1] = 128 | (c >> 6 & 63); o[2] = 128 | (c & 63); return 3; } o[0] = 240 | c >> 18; o[1] = 128 | (c >> 12 & 63); o[2] = 128 | (c >> 6 & 63); o[3] = 128 | (c & 63); return 4; }
static int text(const char *v, char *o, int max)	/* a string without its quotes and escapes */
{
	int n = 0; if (!v || *v != '"') { *o = 0; return 0; }
	for (v++; *v && *v != '"' && n < max - 5; v++) {
		if (*v != '\\') { o[n++] = *v; continue; }
		switch (*++v) {
		case 'n': o[n++] = '\n'; break; case 't': o[n++] = '\t'; break; case 'r': case 'b': case 'f': break;
		case 'u': { unsigned c = 0, d = 0; sscanf(v + 1, "%4x", &c); v += 4; if (c >> 10 == 54 && v[1] == '\\' && v[2] == 'u') { sscanf(v + 3, "%4x", &d); v += 6; c = 65536 + ((c & 1023) << 10 | (d & 1023)); } n += utf8(o + n, c); break; }
		default: o[n++] = *v;
		}
	}
	o[n] = 0; return n;
}
static int spaced(const char *v, char *o)	/* a value with ", " and ": ", as the model was taught */
{
	const char *e = over(v); int n = 0;
	for (v = ws(v); v < e; v++) {
		if (*v == '"') { do { if (*v == '\\') o[n++] = *v++; o[n++] = *v++; } while (*v != '"'); o[n++] = '"'; continue; }
		if (strchr(" \n\t\r", *v)) continue;
		o[n++] = *v; if (*v == ',' || *v == ':') o[n++] = ' ';
	}
	o[n] = 0; return n;
}
static int quoted(const char *s, int len, char *o)
{
	int n = 0;
	for (int i = 0; i < len; i++) { unsigned char c = s[i]; if (c == '"' || c == '\\') o[n++] = '\\', o[n++] = c; else if (c == '\n') o[n++] = '\\', o[n++] = 'n'; else if (c < 32) n += sprintf(o + n, "\\u%04x", c); else o[n++] = c; }
	o[n] = 0; return n;
}

/* ---- what the user said, for the values the model is bad at.  LFM3 chooses the action well and reads times and numbers badly */
static char asked[4096]; static struct { char w[48]; int n; } word[256]; static int nword;
static int number_word(const char *w)
{
	static const struct { const char *w; int n; } N[] = { {"one",1},{"two",2},{"three",3},{"four",4},{"five",5},{"six",6},{"seven",7},{"eight",8},{"nine",9},{"ten",10},{"eleven",11},{"twelve",12},{"thirteen",13},{"fourteen",14},{"fifteen",15},{"sixteen",16},{"seventeen",17},{"eighteen",18},{"nineteen",19},{"twenty",20},{"thirty",30},{"forty",40},{"fifty",50},
		{"один",1},{"одну",1},{"одна",1},{"два",2},{"две",2},{"три",3},{"четыре",4},{"пять",5},{"шесть",6},{"семь",7},{"восемь",8},{"девять",9},{"десять",10},{"одиннадцать",11},{"двенадцать",12},{"тринадцать",13},{"четырнадцать",14},{"пятнадцать",15},{"шестнадцать",16},{"семнадцать",17},{"восемнадцать",18},{"девятнадцать",19},{"двадцать",20},{"тридцать",30},{"сорок",40},{"пятьдесят",50},
		{"пяти",5},{"десяти",10},{"пятнадцати",15},{"четверти",15},{"двадцати",20} };
	if (*w && strspn(w, "0123456789") == strlen(w) && strlen(w) < 5) return atoi(w);
	for (size_t i = 0; i < sizeof N / sizeof *N; i++) if (!strcmp(N[i].w, w)) return N[i].n;
	return -1;
}
static void listen_to(const char *s)	/* lower case words, "7:30" as 7 and 30, "twenty five" as 25 */
{
	int n = 0; nword = 0; snprintf(asked, sizeof asked, "%s", s);
	for (unsigned char *p = (unsigned char *)asked;; p++) {
		int c = *p, d = p[1], letter = c >= '0' && c <= '9' ? 1 : (c | 32) >= 'a' && (c | 32) <= 'z' ? 1 : c >= 0xc3 ? 2 : 0;
		if (letter && n < 44 && nword < 255) {
			char *w = word[nword].w;
			if (letter == 1) w[n++] = c >= 'A' && c <= 'Z' ? c | 32 : c;
			else { p++; if (c == 0xd0 && d >= 0x90 && d <= 0x9f) d += 0x20; else if (c == 0xd0 && d >= 0xa0 && d <= 0xaf) c = 0xd1, d -= 0x20; else if ((c == 0xd1 && d == 0x91) || (c == 0xd0 && d == 0x81)) c = 0xd0, d = 0xb5; w[n++] = c; w[n++] = d; }
			continue;
		}
		if (n) { word[nword].w[n] = 0; word[nword].n = number_word(word[nword].w); n = 0; if (nword && word[nword].n > 0 && word[nword].n < 10 && word[nword - 1].n >= 20 && word[nword - 1].n % 10 == 0 && strspn(word[nword].w, "0123456789") == 0) word[nword - 1].n += word[nword].n; else nword++; }
		if (!c) break;
	}
}
static int among(const char *w, const char *list) { size_t n = strlen(w); for (const char *p = list; n && (p = strstr(p, w)); p += n) if ((p == list || p[-1] == ' ') && (p[n] == ' ' || !p[n])) return 1; return 0; }
/* the newest question leans on what was said before: words that point back, in the languages Vibe's orders were tried in; not those that are articles as well */
static int leaning(void)
{
	static const char BACK[] = "he him his she her hers it its they them their that those these there then again too also same another instead one yes ok okay no "
		"он его ему него нему им ним она ее ей ней нее они их них это этот эту эти этого этому этой то тот ту те того тому там туда тогда еще снова опять тоже также другой другую другое да нет лучше "
		"ihn ihm ihnen dort dorthin davon damit dazu nochmal wieder auch stattdessen ja nein lieber eso ese esa esto allí también otra otro sí mejor";
	for (int i = 0; i < nword; i++) if (among(word[i].w, BACK)) return 1;
	return nword < 2;
}
static const char *W(int i) { return i >= 0 && i < nword ? word[i].w : ""; }
static int spoken_time(char *out)
{
	static const char *const ORD[] = { "первого", "второго", "третьего", "четвертого", "пятого", "шестого", "седьмого", "восьмого", "девятого", "десятого", "одиннадцатого", "двенадцатого" };
	int h = -1, m = 0;
	for (int i = 0; i < nword && h < 0; i++) {
		int j = i + 1;
		if (!strcmp(W(i), "без") && word[j].n > 0 && j < nword) { m = word[j].n; j++; if (!strncmp(W(j), "минут", 10)) j++; h = !strcmp(W(j), "час") ? 1 : j < nword ? word[j].n : -1; if (h > 0) h = (h + 23) % 24, m = 60 - m; continue; }
		for (int k = 0; k < 12; k++) if (!strcmp(W(i), ORD[k]) || (!strncmp(W(i), "пол", 6) && !strcmp(W(i) + 6, ORD[k]))) { int v = strcmp(W(i), ORD[k]) || !strncmp(W(i - 1), "половин", 14) ? 30 : !strcmp(W(i - 1), "четверть") ? 15 : !strncmp(W(i - 1), "минут", 10) && i > 1 ? word[i - 2].n : -1; if (v > 0) h = k ? k : 12, m = v; }
		if (h >= 0) break;
		if (among(W(i), "past after to before") && i && i + 1 < nword) { int q = !strcmp(W(i - 1), "half") ? 30 : !strcmp(W(i - 1), "quarter") ? 15 : !strncmp(W(i - 1), "minute", 6) && i > 1 ? word[i - 2].n : word[i - 1].n; int to = among(W(i), "to before"); if (q > 0 && q < 60 && word[i + 1].n > 0 && word[i + 1].n < 13) h = to ? (word[i + 1].n + 23) % 24 : word[i + 1].n, m = to ? 60 - q : q; }
	}
	for (int i = 0; i < nword && h < 0; i++) {
		if (word[i].n < 0 || word[i].n > 23 || !strncmp(W(i + 1), "минут", 10) || !strncmp(W(i + 1), "minute", 6) || !strncmp(W(i + 1), "second", 6) || !strncmp(W(i + 1), "секунд", 12)) continue;
		int j = i + 1; h = word[i].n; if (!strncmp(W(j), "час", 6) || among(W(j), "o clock")) j++; if (j < nword && word[j].n >= 0 && word[j].n < 60) m = word[j].n;
	}
	if (h < 0) return 0;
	for (int i = 0; i < nword; i++) { if (h < 12 && among(W(i), "pm evening afternoon tonight вечера вечером дня")) h += 12; if (h == 12 && among(W(i), "am ночи")) h = 0; }
	return sprintf(out, "%02d:%02d", h, m);
}
static int sum(char *out)	/* two numbers and a sign between them: worked out here, the model cannot */
{
	for (int i = 0; i + 2 < nword; i++) {
		if (word[i].n < 0) continue;
		int j = i + 1; char op = among(W(j), "умножить times multiplied помножить x") ? '*' : among(W(j), "плюс plus прибавить") ? '+' : among(W(j), "минус minus отнять") ? '-' : among(W(j), "разделить divided делить поделить") ? '/' : 0;
		if (!op) continue;
		j++; if (among(W(j), "на by к")) j++;
		if (j >= nword || word[j].n < 0) continue;
		long a = word[i].n, c = word[j].n; const char *sign = op == '*' ? "×" : op == '/' ? ":" : op == '-' ? "−" : "+";
		if (op == '/' && (!c || a % c)) return c ? sprintf(out, "%ld %s %ld = %.2f", a, sign, c, (double)a / c) : 0;
		return sprintf(out, "%ld %s %ld = %ld", a, sign, c, op == '*' ? a * c : op == '+' ? a + c : op == '-' ? a - c : a / c);
	}
	return 0;
}
static int heard(const char *v)	/* is every word of this value among the user's, endings aside? */
{
	char keep[4096]; int n = nword, all = 1; static struct { char w[48]; int n; } save[256]; memcpy(save, word, sizeof save); snprintf(keep, sizeof keep, "%s", asked);
	listen_to(v); static char mine[256][48]; int k = nword; for (int i = 0; i < k; i++) strcpy(mine[i], word[i].w);
	memcpy(word, save, sizeof save); nword = n; strcpy(asked, keep);
	for (int i = 0; i < k && all; i++) { size_t l = strlen(mine[i]), c = l > 8 ? l - 4 : l > 4 ? l - 2 : l; all = 0; for (int j = 0; j < n; j++) if (!strncmp(word[j].w, mine[i], c)) { all = 1; break; } }
	return all && k;
}

/* ---- the request as LFM3's own chat text; returns where the fixed beginning ends */
static const char *picture;
/* With actions on offer the model that sees only acts well when it may think first; its thought is not passed on */
enum { THOUGHT = 300 };
static int brooding, thought, sees, from_vibe;	/* from_vibe: the picture shows an app's screen, the next step is wanted; else the user asks about it and gets an answer, no action */
static int content(const char *v, char *o, int max)
{
	int n = 0; if (!v) return 0;
	if (*v == '"') return text(v, o, max);
	for (const char *i = item(v); i; i = next(i)) {
		const char *u = member(i, "image_url"); if (u && *u == '{') u = member(u, "url");
		if (u && !strncmp(u, "\"data:image/", 12) && max - n > 64) { picture = u; n += sprintf(o + n, sees ? "<|vision_start|><|image|><|vision_end|>" : "(a picture, which you cannot see)"); }	/* the newest one counts */
		else { const char *t = member(i, "text"); from_vibe |= t && !strncmp(t, "\"(Not from the user", 19); n += text(t, o + n, max - n); }
	}
	return n;
}
static int quoted(const char *s, int len, char *o);
static int brief(const char *f, char *o)
{
	static char d[8192]; int n = text(member(f, "description"), d, sizeof d), k = 0; const char *ps = member(f, "parameters"), *p = member(ps, "properties"), *r = member(ps, "required");
	for (int i = 1; i < n; i++) if (strchr(".!?", d[i - 1]) && d[i] == ' ' && d[i + 1] >= 'A' && d[i + 1] <= 'Z') { n = i; break; }
	if (n > 170) for (n = 170; (d[n] & 0xc0) == 0x80; n--) ;
	k += sprintf(o + k, "{\"name\": "); k += spaced(member(f, "name"), o + k); k += sprintf(o + k, ", \"description\": \""); k += quoted(d, n, o + k); k += sprintf(o + k, "\", \"parameters\": {\"properties\": {");
	if (p && *p == '{') for (int first_ = 1; *(p = ws(p + 1)) == '"'; first_ = 0) { const char *v = ws(ws(over(p)) + 1), *ty = member(v, "type"), *en = member(v, "enum"); if (!first_) k += sprintf(o + k, ", "); k += spaced(p, o + k); k += sprintf(o + k, ": {\"type\": "); k += ty ? spaced(ty, o + k) : sprintf(o + k, "\"string\""); if (en) { k += sprintf(o + k, ", \"enum\": "); k += spaced(en, o + k); } o[k++] = '}'; p = ws(over(v)); if (*p != ',') break; }
	k += sprintf(o + k, "}, \"required\": "); k += r ? spaced(r, o + k) : sprintf(o + k, "[]"); k += sprintf(o + k, "}}"); return k;
}
static int is(const char *v, const char *s) { size_t n = strlen(s); return v && *v == '"' && !strncmp(v + 1, s, n) && v[n + 1] == '"'; }
/* the everyday actions: of all 56 this small model picks well among some twenty (Vibe's own test set) */
static int everyday(const char *f)
{
	static const char *const N[] = { "get_battery", "get_time", "get_alarms", "set_alarm", "cancel_alarm", "set_timer", "cancel_timer", "set_flashlight", "set_wifi_bluetooth", "set_volume", "set_brightness", "media_control", "open_app", "propose_call", "propose_message", "get_messages", "get_recent_calls", "get_weather", "get_events", "navigate_to", "web_search",
#ifdef NO_CALL_ACTIONS
		"undo_last_action",
#else
		"answer_call", "decline_call",
#endif
		"find_contacts", "get_storage", "get_wifi_bluetooth", "get_mobile_network", "what_did_i_miss", "get_place_hours", "propose_contact", "propose_event", "open_settings_page" };
	if (getenv("ALL")) return 1;
	for (size_t i = 0; i < sizeof N / sizeof *N; i++) if (is(member(f, "name"), N[i])) return 1;
	return 0;
}
static int build(const char *r)
{
	const char *ms = member(r, "messages"), *t = member(r, "tools"), *m = item(ms); int n = 0, fixed, sys = 0; const int max = sizeof prompt; static char args[1 << 16];
	n = sprintf(prompt, "<|startoftext|><|im_start|>system\n"); tools_end = 0;
	const int before = getenv("BEFORE") != NULL; if (before && m && is(member(m, "role"), "system")) { sys = 1; n += content(member(m, "content"), prompt + n, max - n); n += sprintf(prompt + n, "\n\n"); m = next(m); }
	if (item(t)) {		/* the actions come first: they stay the same for weeks, the words behind them hold the date */
		n += sprintf(prompt + n, "<tools>\n");
		for (const char *i = item(t); i; i = next(i)) {		/* {"name": ..., "description": ..., "parameters": ...} */
			const char *f = member(i, "function"); if (!f) f = i;
			if (!everyday(f)) continue;
			n += brief(f, prompt + n); prompt[n++] = '\n';
		}
		n += sprintf(prompt + n, "</tools>\n\n"); tools_end = n;
	}
	if (m && is(member(m, "role"), "system")) { sys = 1; n += content(member(m, "content"), prompt + n, max - n); m = next(m); }
	if (tools_end) n += sprintf(prompt + n, "\n\nThe tools are only for this phone and its data. Answer general knowledge, advice, jokes, translations, sums and small talk yourself, without a tool.");	/* last, or it is forgotten: 12 of 18 plain questions left alone for 4 */
	if (!sys && !tools_end) n = sprintf(prompt, "<|startoftext|>"); else n += sprintf(prompt + n, "<|im_end|>\n");
	fixed = n; nword = 0;
	for (; m; m = next(m)) {
		const char *role = member(m, "role");
		if (is(role, "user") || is(role, "system")) { n += sprintf(prompt + n, "<|im_start|>%s\n", is(role, "user") ? "user" : "system"); n += content(member(m, "content"), prompt + n, max - n); }
		else if (is(role, "tool")) { n += sprintf(prompt + n, "<|im_start|>tool\n<tool_response>\n"); n += content(member(m, "content"), prompt + n, max - n); n += sprintf(prompt + n, "\n</tool_response>"); }
		else if (is(role, "assistant")) {
			n += sprintf(prompt + n, "<|im_start|>assistant\n<think></think>"); n += content(member(m, "content"), prompt + n, max - n); int k = 0;
			for (const char *c = item(member(m, "tool_calls")); c; c = next(c), k++) {
				const char *f = member(c, "function"); if (!f) continue;
				n += sprintf(prompt + n, "%s<tool_call>\n<function=", k ? "\n\n" : ""); n += text(member(f, "name"), prompt + n, 200); n += sprintf(prompt + n, ">\n");
				text(member(f, "arguments"), args, sizeof args);
				const char *a = ws(args); if (*a == '{') for (a = ws(a + 1); *a == '"';) {
					n += sprintf(prompt + n, "<parameter="); n += text(a, prompt + n, 200); n += sprintf(prompt + n, ">\n"); a = ws(ws(over(a)) + 1);
					n += *a == '"' ? text(a, prompt + n, max - n) : spaced(a, prompt + n); n += sprintf(prompt + n, "\n</parameter>\n"); a = ws(over(a)); if (*a == ',') a = ws(a + 1);
				}
				n += sprintf(prompt + n, "</function>\n</tool_call>");
			}
		} else continue;
		n += sprintf(prompt + n, "<|im_end|>\n");
	}
	brooding = picture && sees && tooldefs; sprintf(prompt + n, "<|im_start|>assistant\n%s", brooding ? "<think>" : "<think></think>");
	for (const char *u = item(ms); u; u = next(u)) if (is(member(u, "role"), "user")) { static char t2[4096]; content(member(u, "content"), t2, sizeof t2); listen_to(t2); }
	return fixed;
}
