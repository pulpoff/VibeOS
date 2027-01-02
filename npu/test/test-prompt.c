/* SPDX-License-Identifier: GPL-3.0-or-later */
/* test-prompt.c: a chat request as LFM3's own text, times and sums out of the user's words, and LFM3's words as actions.  No model, no chip */
#include "../server/prompt.c"
#include <assert.h>

static struct prompt p; static char got[1 << 16];
static void take(void *to, int i, const char *name, const char *args) { (void)to; snprintf(got + strlen(got), sizeof got - strlen(got), "%d %s %s;", i, name, args); }
static const char *said(const char *words) { static char s[4096]; snprintf(s, sizeof s, "%s", words); *got = 0; prompt_called(&p, s, take, NULL); return got; }
static const char *at(const char *words) { static char t[8]; listen_to(words); return spoken_time(t) ? t : "-"; }
static const char *sum(const char *words) { static char t[96]; listen_to(words); return prompt_sum(t) ? t : "-"; }
#define SAME(a, b) do { const char *a_ = (a), *b_ = (b); if (strcmp(a_, b_)) { fprintf(stderr, "line %d:\n  %s\nnot\n  %s\n", __LINE__, a_, b_); return 1; } } while (0)

int main(void)
{
	SAME(at("Wake me at half past seven"), "07:30");
	SAME(at("wake me at 7:05 pm"), "19:05");
	SAME(at("a quarter to nine in the evening"), "20:45");
	SAME(at("Разбуди меня без десяти восемь"), "07:50");
	SAME(at("Поставь будильник на полседьмого вечера"), "18:30");
	SAME(at("Разбуди меня в семь часов тридцать пять минут"), "07:35");
	SAME(at("set a timer for ten minutes"), "-");
	SAME(at("Поставь таймер на десять минут"), "-");
	SAME(at(""), "-");
	SAME(sum("What is 17 times 23?"), "17 × 23 = 391");
	SAME(sum("сколько будет двадцать пять плюс семь"), "25 + 7 = 32");
	SAME(sum("7 divided by 2"), "7 : 2 = 3.50");
	SAME(sum("5 divided by 0"), "-");
	SAME(sum("Who is it?"), "-");

	/* half a letter waits for its other half */
	assert(js_whole("a\xc2\xab", 3) == 3 && js_whole("a\xc2", 2) == 1 && js_whole("\xe2\x80", 2) == 0 && js_whole("\xe2\x80\x9d", 3) == 3 && js_whole("\xf0\x9f\x98", 3) == 0 && js_whole("ab", 2) == 2 && js_whole("", 0) == 0);

	static const char tools[] = "\"tools\": [{\"type\": \"function\", \"function\": {\"name\": \"set_alarm\", \"description\": \"Sets an alarm. More words.\", \"parameters\": {\"type\": \"object\","
		"\"properties\": {\"time\": {\"type\": \"string\"}, \"label\": {\"type\": \"string\"}, \"days\": {\"type\": \"array\", \"items\": {\"type\": \"string\", \"enum\": [\"monday\", \"friday\"]}}, \"on\": {\"type\": \"boolean\"}},"
		"\"required\": [\"time\"]}}}, {\"type\": \"function\", \"function\": {\"name\": \"rarely_used\"}}]";
	static char body[1 << 16];
	snprintf(body, sizeof body, "{%s, \"messages\": [{\"role\": \"system\", \"content\": \"Be \\\"kind\\\".\"}, {\"role\": \"user\", \"content\": \"Wake me at half past six on Monday\"}]}", tools);
	prompt_build(&p, body, 0, 0);
	SAME(p.text, "<|startoftext|><|im_start|>system\n<tools>\n{\"name\": \"set_alarm\", \"description\": \"Sets an alarm.\", \"parameters\": {\"properties\": {\"time\": {\"type\": \"string\"}, "
		"\"label\": {\"type\": \"string\"}, \"days\": {\"type\": \"array\"}, \"on\": {\"type\": \"boolean\"}}, \"required\": [\"time\"]}}\n</tools>\n\nBe \"kind\".\n\nThe tools are only for this phone and its data. "
		"Answer general knowledge, advice, jokes, translations, sums and small talk yourself, without a tool.<|im_end|>\n<|im_start|>user\nWake me at half past six on Monday<|im_end|>\n<|im_start|>assistant\n<think></think>");
	assert(!strncmp(p.text + p.tools_end, "Be ", 3) && !strncmp(p.text + p.fixed, "<|im_start|>user", 16));
	/* the time from the user's words, the day by its beginning, no name the user did not give, nothing the action does not know */
	SAME(said("<tool_call>\n<function=set_alarm>\n<parameter=time>\n06:00\n</parameter>\n<parameter=label>\nParty\n</parameter>\n<parameter=days>\n[\"Mon\"]\n</parameter>\n<parameter=on>\ntrue\n</parameter>\n<parameter=x>\n1\n</parameter>\n</function>\n</tool_call>"),
		"0 set_alarm {\\\"time\\\": \\\"06:30\\\", \\\"days\\\": [\\\"monday\\\"], \\\"on\\\": true};");
	SAME(said("<function=set_alarm>\n<parameter=on>\nyes\n</parameter>"), "0 set_alarm {};");
	SAME(said("<function=set_alarm>\n<parameter=on>"), "0 set_alarm {};");
	SAME(said("<function=set_alarm"), "");
	SAME(said("<function=a\"b>\n</function><function=set_alarm>\n</function>"), "0 a\\\"b {};1 set_alarm {};");

	/* pictures: a question about one is answered, not acted on; one from Vibe is acted on, after a thought; who cannot see says so */
	static const char picture[] = "{\"type\": \"image_url\", \"image_url\": {\"url\": \"data:image/png;base64,AAAA\"}}";
	snprintf(body, sizeof body, "{%s, \"messages\": [{\"role\": \"user\", \"content\": [%s, {\"type\": \"text\", \"text\": \"What is this?\"}]}]}", tools, picture);
	prompt_build(&p, body, 1, 0);
	SAME(p.text, "<|startoftext|><|im_start|>user\n<|vision_start|><|image|><|vision_end|>What is this?<|im_end|>\n<|im_start|>assistant\n<think></think>");
	assert(p.picture && !p.tools && !p.thinks);
	prompt_build(&p, body, 0, 0);
	assert(!p.picture && p.tools && strstr(p.text, "user\n(a picture, which you cannot see) What is this?"));
	snprintf(body, sizeof body, "{%s, \"messages\": [{\"role\": \"user\", \"content\": [%s, {\"type\": \"text\", \"text\": \"(Not from the user: the screen)\"}]}]}", tools, picture);
	prompt_build(&p, body, 1, 0);
	assert(p.picture && p.tools && p.thinks);

	assert(p.asked);

	/* what was said and done before */
	snprintf(body, sizeof body, "{\"messages\": [{\"role\": \"user\", \"content\": \"Hi\"}, {\"role\": \"assistant\", \"content\": null, \"tool_calls\": [{\"function\": {\"name\": \"f\", \"arguments\": \"{\\\"a\\\": \\\"x\\\\ny\\\", \\\"b\\\": [1,2]}\"}}]},"
		"{\"role\": \"tool\", \"content\": \"done\"}]}");
	prompt_build(&p, body, 1, 0);
	SAME(p.text, "<|startoftext|><|im_start|>user\nHi<|im_end|>\n<|im_start|>assistant\n<think></think><tool_call>\n<function=f>\n<parameter=a>\nx\ny\n</parameter>\n<parameter=b>\n[1, 2]\n</parameter>\n"
		"</function>\n</tool_call><|im_end|>\n<|im_start|>tool\n<tool_response>\ndone\n</tool_response><|im_end|>\n<|im_start|>assistant\n<think></think>");
	assert(!p.asked && prompt_doubtful(&p, "<tool_call>\n<function=get_time>\n", 3) && !prompt_doubtful(&p, "<tool_call>\n<function=get_time>\n", 5) && !prompt_doubtful(&p, "<tool_call>\n<function=set_alarm>\n", 0));
	/* a look-up that failed a moment ago is not tried again with other words; the next question may */
	snprintf(body, sizeof body, "{%s, \"messages\": [{\"role\": \"user\", \"content\": \"Who was Newton?\"}, {\"role\": \"assistant\", \"tool_calls\": [{\"id\": \"1\", \"type\": \"function\", \"function\": {\"name\": \"web_search\", \"arguments\": \"{}\"}}]}, "
		"{\"role\": \"tool\", \"tool_call_id\": \"1\", \"content\": \"{\\\"error\\\":\\\"no\\\"}\"}]}", tools);
	prompt_build(&p, body, 0, 0);
	assert(strstr(p.text, "Answer my question in its own language now,"));
	SAME(p.failed, "web_search"); assert(prompt_doubtful(&p, "<tool_call>\n<function=web_search>\n", 20) && !prompt_doubtful(&p, "<tool_call>\n<function=get_time>\n", 20));
	strcpy(strrchr(body, ']'), ", {\"role\": \"user\", \"content\": \"And Gauss?\"}]}"); prompt_build(&p, body, 0, 0); SAME(p.failed, "");

	/* questions about the world go by way of English; what it found stands behind its question from then on, before Vibe's own hint */
	assert(worldly("Столица Сирии?") && worldly("В каком городе стоит Колизей?") && worldly("Из чего делают тофу?") && worldly("Кто такой Юрий Гагарин?") && worldly("Как называется столица Перу"));
	assert(!worldly("Кто мне звонил?") && !worldly("Когда он умер?") && !worldly("Какой сегодня день?") && !worldly("Кто тебя создал?") && !worldly("Расскажи анекдот") && worldly("Who wrote Hamlet?") && worldly("How many strings does a violin have?") && !worldly("Who wrote to me?") && !worldly("What does serendipity mean?") && !worldly("What is a black hole?") && worldly("Кто изобрёл телефон?") && worldly("Who invented the telephone?") && !worldly("Какой у меня телефон?") && !worldly("Что такое фотосинтез?") && worldly("What is the capital of Chad?") && !worldly("What time is it?") && !worldly("Call Anna at home.") && !worldly("What's on my calendar today?") && !worldly("Как приготовить борщ?")
	       && !worldly("Яка столиця Індії, де вона?") && !worldly("Кто?") && !worldly("Поставь таймер на десять минут"));
	snprintf(body, sizeof body, "{%s, \"messages\": [{\"role\": \"system\", \"content\": \"Always answer in Russian.\"}, {\"role\": \"user\", \"content\": \"Столица Чада?\\n\\n[Answer in Russian.]\"}]}", "\"tools\": [{\"function\": {\"name\": \"web_search\"}}]");
	prompt_build(&p, body, 0, 0);
	SAME(p.question, "Столица Чада?"); SAME(p.text + p.turn, "<|im_start|>user\nСтолица Чада?\n\n[Answer in Russian.]<|im_end|>\n<|im_start|>assistant\n<think></think>"); assert(p.russian && p.ask && prompt_russian(&p) && !p.doubted && prompt_looks(&p));
	static const char *const named[] = { "Столица Чада?", "В какой стране изобрели бумагу?", "Какая валюта в Японии?" }, *const unnamed[] = { "Какая планета ближе всего к Солнцу?", "Кто написал «Гамлета»?", "Какая река течёт через Лондон?" };
	for (int i = 0; i < 3; i++) { strcpy(p.question, named[i]); assert(prompt_named(&p)); strcpy(p.question, unnamed[i]); assert(!prompt_named(&p)); }
	strcpy(p.question, "Столица Чада?");
	assert(prompt_sign("What is the symbol of gold? Au.") && prompt_sign("Which vitamin? D.") && !prompt_sign("What is the currency of Japan? Yen.") && !prompt_sign("Who? Alexander Fleming.") && !prompt_sign("Chad"));
	/* what it does not know is looked up; when that fails it knows that it does not know */
	prompt_doubt(&p); strcpy(strrchr(body, ']'), ", {\"role\": \"assistant\", \"tool_calls\": [{\"id\": \"1\", \"function\": {\"name\": \"web_search\", \"arguments\": \"{}\"}}]}, {\"role\": \"tool\", \"content\": \"{\\\"error\\\":\\\"no\\\"}\"}]}");
	prompt_build(&p, body, 0, 0); assert(p.doubted && !p.asked && !strcmp(p.failed, "web_search") && !prompt_looks(&p));
	strcpy(strrchr(body, ']'), ", {\"role\": \"assistant\", \"content\": \"Нджамена.\"}, {\"role\": \"user\", \"content\": \"А какая там валюта?\"}]}"); prompt_build(&p, body, 0, 0);
	assert(!p.ask && !p.doubted && p.leans && !strncmp(p.text + p.turn, "<|im_start|>user\nА какая", 24) && p.turn > p.fixed);

	/* an order that leans on what was said before is not carried out without that */
	static const char *const back[] = { "Перезвони ему", "Call him back.", "А теперь ещё на пять минут", "Да", "Mach das nochmal", "Turn it off again" }, *const own[] = { "Поставь таймер на десять минут", "Open the camera.", "Schalte das WLAN aus.", "Позвони маме" };
	for (int i = 0; i < 6; i++) { listen_to(back[i]); assert(leaning()); }
	for (int i = 0; i < 4; i++) { listen_to(own[i]); assert(!leaning()); }

	/* a long conversation loses its oldest questions, and begins with one */
	snprintf(body, sizeof body, "{\"messages\": [{\"role\": \"system\", \"content\": \"S\"}, {\"role\": \"user\", \"content\": \"1\"}, {\"role\": \"assistant\", \"content\": \"2\"}, {\"role\": \"user\", \"content\": \"3\"}, {\"role\": \"assistant\", \"content\": \"4\"}, {\"role\": \"user\", \"content\": \"5\"}]}");
	static const char *const left[] = { "1", "3", "3", "5", "5", "5" };
	for (int i = 0; i < 6; i++) { char want[64]; snprintf(want, sizeof want, "S<|im_end|>\n<|im_start|>user\n%s<", left[i]); prompt_build(&p, body, 1, i); if (!strstr(p.text, want)) { fprintf(stderr, "skip %d: %s\n", i, p.text); return 1; } }

	/* half a request, and nonsense */
	for (size_t n = strlen(body); n--;) body[n] = 0, prompt_build(&p, body, 1, 0);
	static const char *const odd[] = { "", "[", "{\"messages\":[{\"role\":\"user\",\"content\":[{\"image_url\":{\"url\":3}}]}]}", "{\"messages\":{}}", "{\"messages\":[1,2]}", "{\"tools\":[1, {\"name\": 3}, {\"name\": \"a\", \"parameters\": 5}, {\"name\": \"b\", \"parameters\": {\"properties\": {\"x\": 1, \"y\"}}}],\"messages\":[{\"role\":\"assistant\",\"tool_calls\":[{\"function\":{\"arguments\":\"{\\\"a\\\"\"}}]}]}" };
	for (size_t i = 0; i < sizeof odd / sizeof *odd; i++) prompt_build(&p, odd[i], 1, 0);
	puts("ok");
	return 0;
}
