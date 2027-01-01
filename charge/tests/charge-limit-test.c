/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 pulpoff <pashkovsky@gmail.com>
 *
 * vibeos-charge-limit's functions on made-up power supplies in a temporary directory: no device, no root. */
#define CHARGE_LIMIT_TEST
#include "../vibeos-charge-limit.c"
#include <assert.h>
#include <sys/stat.h>

static char dir[] = "/tmp/charge-limit-test-XXXXXX";

static void put(const char *supply, const char *attr, const char *value)
{
	char path[500];
	FILE *f;

	snprintf(path, sizeof path, "%s/%s", dir, supply);
	mkdir(path, 0755);
	snprintf(path, sizeof path, "%s/%s/%s", dir, supply, attr);
	f = fopen(path, "w");
	assert(f);
	fprintf(f, "%s\n", value);
	fclose(f);
}

static const char *get(const char *supply, const char *attr)
{
	static char text[200];
	char path[500];

	snprintf(path, sizeof path, "%s/%s", dir, supply);
	assert(read_attr(path, attr, text, sizeof text));
	return text;
}

static void driver(const char *supply, const char *name)
{
	char path[500], target[200];

	snprintf(path, sizeof path, "%s/%s/device", dir, supply);
	mkdir(path, 0755);
	snprintf(path, sizeof path, "%s/%s/device/driver", dir, supply);
	snprintf(target, sizeof target, "../../../bus/platform/drivers/%s", name);
	assert(symlink(target, path) == 0);
}

static void clear(void)
{
	char cmd[200];

	snprintf(cmd, sizeof cmd, "rm -rf %s/*", dir);
	assert(system(cmd) == 0);
}

/* the battery filled and drained a per cent at a time: where charging is stopped, and where it goes on */
static void test_levels(void)
{
	bool held = false;
	int highest = 0, again = 0;

	for (int level = 20; level <= 100; level++) {
		held = want_held(level, held, 0, LOW_S);
		if (!held)
			highest = level;
	}
	assert(held && highest == 87);
	for (int level = 100; level > 0 && !again; level--)
		if (!(held = want_held(level, held, 0, LOW_S)))
			again = level;
	assert(again == 83);
	/* a start between the two charges on; one over the limit stops at once */
	assert(!want_held(86, false, 0, LOW_S));
	assert(want_held(95, false, 0, LOW_S));
	/* a level that a load dips for a moment: still stopped, and looked at again soon */
	assert(want_held(70, true, 0, 0) && !want_held(70, true, 0, LOW_S));
	assert(next_look(70, true, true) == LOW_S);
	/* a gauge that went quiet: as it was, then stopped; one that never said anything: charging is left alone */
	assert(!want_held(-1, false, 10, 0));
	assert(want_held(-1, true, 10, 0));
	assert(want_held(-1, false, BLIND_S, 0));
	assert(!want_held(-1, false, -1, 0));
}

/* a phone that sleeps between the looks, charging at 2.4 C (100 % in 25 min): never at 90 when a look comes */
static void test_looks(void)
{
	for (int from = 0; from < 88; from++) {
		double level = from;
		bool held = false;

		while (!held) {
			level += next_look((int) level, false, true) * 2.4 * 100 / 3600;
			held = want_held((int) level, held, 0, LOW_S);
		}
		assert(level < 90);
	}
	assert(next_look(20, false, true) == LOOK_MAX_S);
	assert(next_look(80, false, true) == LOOK_MAX_S);
	assert(next_look(86, false, true) == 30);
	assert(next_look(87, false, true) == LOOK_MIN_S);
	assert(next_look(88, true, true) == LOOK_HELD_S);
	assert(next_look(50, false, false) == LOOK_IDLE_S);
}

static void test_settings(void)
{
	setenv("CHARGE_LIMIT_STOP", "95", 1);
	settings();
	assert(stop_at == 88 && start_at == 83);
	setenv("CHARGE_LIMIT_STOP", "80", 1);
	settings();
	assert(stop_at == 80 && start_at == 75);
	setenv("CHARGE_LIMIT_START", "85", 1);
	settings();
	assert(start_at == 75);
	setenv("CHARGE_LIMIT_START", "60", 1);
	settings();
	assert(start_at == 60);
	unsetenv("CHARGE_LIMIT_STOP");
	unsetenv("CHARGE_LIMIT_START");
	settings();
}

/* the POCO X3 NFC's: the USB input's status is the switch, and offline while it is off */
static void test_poco(void)
{
	struct seen s;

	put("pm8150b-charger", "type", "USB");
	put("pm8150b-charger", "online", "1");
	put("pm8150b-charger", "status", "Charging");
	driver("pm8150b-charger", "qcom-smbx-charger");
	put("qcom_qg", "type", "Battery");
	put("qcom_qg", "capacity", "88");
	put("qcom_qg", "status", "Unknown");
	put("tcpm-source-psy", "type", "USB");
	put("tcpm-source-psy", "online", "1");
	s = look();
	assert(s.how == HOW_SMBX && s.level == 88 && s.cable && s.other_tells && s.switch_online);
	assert(set_held(&s, true) && !strcmp(get("pm8150b-charger", "status"), "Unknown"));
	assert(slipped(&s, true));              /* still online: written again */
	put("pm8150b-charger", "online", "0");
	s = look();
	assert(!slipped(&s, true) && cable_in(&s, true));
	put("tcpm-source-psy", "online", "0");
	s = look();
	assert(!cable_in(&s, true));
	assert(set_held(&s, false) && !strcmp(get("pm8150b-charger", "status"), "Charging"));
	clear();
}

/* the charger without a Type-C port's supply beside it: only the level lets go */
static void test_smbx_alone(void)
{
	struct seen s;

	put("pmi8998-charger", "type", "USB");
	put("pmi8998-charger", "online", "0");
	put("pmi8998-charger", "status", "Discharging");
	driver("pmi8998-charger", "qcom-smbx-charger");
	put("battery", "type", "Battery");
	put("battery", "capacity", "86");
	s = look();
	assert(s.how == HOW_SMBX && !s.other_tells && cable_in(&s, true) && !cable_in(&s, false));
	clear();
}

static void test_behaviour(void)
{
	struct seen s;

	put("max77705-charger", "type", "USB");
	put("max77705-charger", "online", "1");
	put("max77705-charger", "charge_behaviour", "[auto] inhibit-charge");
	put("max170xx_battery", "type", "Battery");
	put("max170xx_battery", "capacity", "90");
	put("hidpp_battery_0", "type", "Battery");
	put("hidpp_battery_0", "scope", "Device");
	put("hidpp_battery_0", "capacity", "100");
	helper = "false";
	s = look();
	assert(s.how == HOW_BEHAVIOUR && s.level == 90);
	assert(slipped(&s, true) && !slipped(&s, false));
	assert(set_held(&s, true) && !strcmp(get("max77705-charger", "charge_behaviour"), "inhibit-charge"));
	put("max77705-charger", "charge_behaviour", "auto [inhibit-charge]");
	assert(!slipped(&s, true) && slipped(&s, false));
	helper = NULL;
	clear();
}

static void test_threshold(void)
{
	struct seen s;

	put("battery", "type", "Battery");
	put("battery", "capacity", "40");
	put("battery", "charge_control_end_threshold", "100");
	put("battery", "charge_control_start_threshold", "0");
	s = look();
	assert(s.how == HOW_THRESHOLD && slipped(&s, false) && set_held(&s, false));
	assert(!strcmp(get("battery", "charge_control_end_threshold"), "88"));
	assert(!strcmp(get("battery", "charge_control_start_threshold"), "83"));
	assert(!slipped(&s, false));
	clear();
}

static void test_helper_and_none(void)
{
	struct seen s;
	char cmd[300], path[200], text[20];

	put("charger", "type", "Mains");
	put("charger", "online", "1");
	put("charger", "status", "Charging");   /* writable, but not a driver we know */
	put("battery", "type", "Battery");
	put("battery", "capacity", "50");
	assert(look().how == HOW_NONE);
	snprintf(path, sizeof path, "%s/said", dir);
	snprintf(cmd, sizeof cmd, "sh -c 'echo $0 > %s/said'", dir);
	helper = cmd;
	s = look();
	assert(s.how == HOW_HELPER && set_held(&s, true));
	assert(read_attr(dir, "said", text, sizeof text) && !strcmp(text, "off"));
	assert(set_held(&s, false) && read_attr(dir, "said", text, sizeof text) && !strcmp(text, "on"));
	helper = "false";
	assert(!set_held(&s, true));
	helper = NULL;
	unlink(path);
	clear();
}

int main(void)
{
	assert(mkdtemp(dir));
	root = dir;
	test_settings();
	test_levels();
	test_looks();
	test_poco();
	test_smbx_alone();
	test_behaviour();
	test_threshold();
	test_helper_and_none();
	assert(rmdir(dir) == 0);
	puts("charge-limit: all good");
	return 0;
}
