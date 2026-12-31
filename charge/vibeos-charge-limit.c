/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (c) 2026 pulpoff <pashkovsky@gmail.com>
 *
 * vibeos-charge-limit: no VibeOS device charges its battery past 90 %. A lithium battery kept full on the charger ages
 * fast, and swells: a POCO X3 NFC that lay on its charger as a development device did (12-2026; 100 %, 4.48 V, and
 * still charging). Charging stops at 88 %, so that neither a late look nor the gauge's rounding takes it to 90, and
 * starts again at 83 %, so that it does not switch on and off at the limit.
 *
 * How charging is stopped, the first of these the device has:
 *  - charge_behaviour (the power supply class's own): inhibit-charge, and auto again. The charger goes on feeding the
 *    phone, and the battery rests;
 *  - charge_control_end_threshold (and _start_): the charger, or its controller, keeps the limit itself;
 *  - qcom_smbx without it (PM8150B, PMI8998: the POCO's kernel up to 0.3.1, the OnePlus 6T's): its supply's status,
 *    written "Unknown", takes the USB input off, and any other value puts it back. The phone runs on its battery then,
 *    down to the lower level;
 *  - CHARGE_LIMIT_HELPER, a device package's own program.
 * With none of them it says so in the log, once.
 *
 * A phone that sleeps goes on charging, and no program runs. So while the cable is in and the battery charges, a
 * CLOCK_BOOTTIME_ALARM timer wakes the phone for the next look: after 15 s for each per cent that is left, which is
 * faster than any phone charges (2.4 C), and at most a minute. With no cable nothing ever wakes the phone for this: the plug does, by the
 * charger's uevent.
 *
 * The environment (a drop-in of vibeos-charge-limit.service, from the device package or the owner):
 *   CHARGE_LIMIT_STOP     charging stops at this level, 50 to 89 (default 88)
 *   CHARGE_LIMIT_START    and starts again at this one (default: 5 under it)
 *   CHARGE_LIMIT_HELPER   a program, run with "off" or "on" as its last argument; it ends with 0 when it is done
 * vibeos-charge-limit --check: what it sees and what it would do, once; nothing is written.
 * A phone that is switched off charges by its firmware, where nothing of VibeOS runs. */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/netlink.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

#define HIGHEST_STOP 89          /* never 90 or more, whatever the environment says */
#define DEFAULT_STOP 88
#define DEFAULT_GAP 5
#define SECONDS_PER_PERCENT 15   /* 2.4 C: no phone charges faster */
#define LOOK_MIN_S 15
#define LOOK_MAX_S 60            /* a gauge that goes by the voltage jumps 25 % as charging starts, and may say so a minute late */
#define LOOK_HELD_S 600          /* stopped, the cable in: is it still stopped, may it start again? */
#define LOOK_IDLE_S 300          /* no cable: only while the phone is awake anyway */
#define AGAIN_S 60               /* stopped is written again this often: a driver sets its registers up on a plug-in */
#define SLIPPED_S 5              /* and at the soonest after this, when it has not stayed */
#define LOW_S 60                 /* the lower level is one that lasts: POCO's gauge goes by the voltage, and a load dips it */
#define BLIND_S 300              /* a gauge that said the level and has not for this long: stopped */

enum how { HOW_NONE, HOW_BEHAVIOUR, HOW_THRESHOLD, HOW_SMBX, HOW_HELPER };

struct seen {
	int level;              /* the battery's, in per cent; -1: no gauge says */
	bool cable;             /* a supply that is not a battery is online */
	bool other_tells;       /* one other than the switch's own can say so */
	bool switch_online;     /* the switch's own supply is */
	enum how how;
	char path[300];         /* the switch's supply */
};

static const char *root = "/sys/class/power_supply";
static const char *helper;
static int stop_at = DEFAULT_STOP, start_at = DEFAULT_STOP - DEFAULT_GAP;

static bool read_attr(const char *dir, const char *name, char *out, size_t size)
{
	char path[400];
	int fd;
	ssize_t n;

	snprintf(path, sizeof path, "%s/%s", dir, name);
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	n = read(fd, out, size - 1);
	close(fd);
	if (n < 0)
		return false;
	while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == ' '))
		n--;
	out[n] = 0;
	return true;
}

static bool write_attr(const char *dir, const char *name, const char *value)
{
	char path[400];
	int fd;
	bool ok;

	snprintf(path, sizeof path, "%s/%s", dir, name);
	fd = open(path, O_WRONLY | O_TRUNC | O_CLOEXEC);
	if (fd < 0)
		return false;
	ok = write(fd, value, strlen(value)) == (ssize_t) strlen(value);
	close(fd);
	return ok;
}

/* an attribute the driver lets be written: by its mode, as root may open any */
static bool has_attr(const char *dir, const char *name, int mode)
{
	char path[400];
	struct stat st;

	snprintf(path, sizeof path, "%.299s/%s", dir, name);
	return stat(path, &st) == 0 && (mode != W_OK || (st.st_mode & 0200));
}

/* the driver of a supply's device: "qcom-smbx-charger" */
static void driver_of(const char *dir, char *out, size_t size)
{
	char path[400], link[400], *name;
	ssize_t n;

	snprintf(path, sizeof path, "%s/device/driver", dir);
	n = readlink(path, link, sizeof link - 1);
	link[n < 0 ? 0 : n] = 0;
	name = strrchr(link, '/');
	snprintf(out, size, "%.*s", (int) size - 1, name ? name + 1 : link);
}

static enum how how_of(const char *dir)
{
	char text[200];

	if (read_attr(dir, "charge_behaviour", text, sizeof text) && strstr(text, "inhibit-charge"))
		return HOW_BEHAVIOUR;
	if (has_attr(dir, "charge_control_end_threshold", W_OK))
		return HOW_THRESHOLD;
	driver_of(dir, text, sizeof text);
	if ((!strcmp(text, "qcom-smbx-charger") || !strcmp(text, "qcom-smb2-charger")) && has_attr(dir, "status", W_OK))
		return HOW_SMBX;
	return HOW_NONE;
}

#define MAX_SUPPLIES 32

static struct seen look(void)
{
	struct seen s = { .level = -1, .how = HOW_NONE };
	DIR *d = opendir(root);
	struct dirent *e;
	bool online[MAX_SUPPLIES], battery[MAX_SUPPLIES];
	static char paths[MAX_SUPPLIES][300];
	int n = 0;

	while (d && (e = readdir(d)) && n < MAX_SUPPLIES) {
		char type[40] = "", scope[40] = "", text[40];
		enum how how;

		if (e->d_name[0] == '.')
			continue;
		snprintf(paths[n], sizeof paths[n], "%s/%s", root, e->d_name);
		if (!read_attr(paths[n], "type", type, sizeof type))
			continue;
		/* a mouse's or a headset's battery is not ours to look after */
		if (read_attr(paths[n], "scope", scope, sizeof scope) && !strcmp(scope, "Device"))
			continue;
		battery[n] = !strcmp(type, "Battery");
		online[n] = !battery[n] && read_attr(paths[n], "online", text, sizeof text) && atoi(text) > 0;
		if (battery[n] && read_attr(paths[n], "capacity", text, sizeof text)) {
			int level = atoi(text);

			if (level >= 0 && level <= 100 && level > s.level)
				s.level = level;
		}
		how = how_of(paths[n]);
		if (how != HOW_NONE && (s.how == HOW_NONE || how < s.how)) {
			s.how = how;
			snprintf(s.path, sizeof s.path, "%s", paths[n]);
		}
		n++;
	}
	if (d)
		closedir(d);
	if (s.how == HOW_NONE && helper && *helper)
		s.how = HOW_HELPER;
	for (int i = 0; i < n; i++) {
		if (battery[i])
			continue;
		s.cable |= online[i];
		if (!strcmp(paths[i], s.path))
			s.switch_online = online[i];
		else if (has_attr(paths[i], "online", R_OK))
			s.other_tells = true;
	}
	return s;
}

/* Whether charging is to be held, from the level and whether it is held now. held: it stays so between the two levels.
 * low_s: for how long the level has been at the lower one or under it.
 * blind_s: for how long the gauge has not said the level; -1: none ever has (such a device charges as without us: it
 * would never charge at all otherwise). */
static bool want_held(int level, bool held, int blind_s, int low_s)
{
	if (level < 0)
		return blind_s >= 0 && (held || blind_s >= BLIND_S);
	if (level >= stop_at)
		return true;
	if (level <= start_at)
		return held && low_s < LOW_S;
	return held;
}

/* The cable, while charging is held: qcom_smbx's own supply is offline with its input off, whatever is plugged in, so
 * another supply has to say (the Type-C port's). Where none can, it is taken to be in: the level lets go. */
static bool cable_in(const struct seen *s, bool held)
{
	if (held && s->how == HOW_SMBX && !s->other_tells)
		return true;
	return s->cable;
}

/* seconds to the next look */
static int next_look(int level, bool held, bool cable)
{
	int s;

	if (!cable)
		return LOOK_IDLE_S;
	if (held)
		return level >= 0 && level <= start_at ? LOW_S : LOOK_HELD_S;
	if (level < 0)
		return LOOK_MIN_S;
	s = (stop_at - level) * SECONDS_PER_PERCENT;
	return s < LOOK_MIN_S ? LOOK_MIN_S : s > LOOK_MAX_S ? LOOK_MAX_S : s;
}

static bool run_helper(bool hold)
{
	char cmd[500];

	snprintf(cmd, sizeof cmd, "%s %s", helper, hold ? "off" : "on");
	return system(cmd) == 0;
}

static bool set_held(const struct seen *s, bool hold)
{
	char text[16];

	switch (s->how) {
	case HOW_BEHAVIOUR:
		return write_attr(s->path, "charge_behaviour", hold ? "inhibit-charge" : "auto");
	case HOW_SMBX:
		return write_attr(s->path, "status", hold ? "Unknown" : "Charging");
	case HOW_HELPER:
		return run_helper(hold);
	case HOW_THRESHOLD:
		/* the charger's own: the two levels, not a switch. Some take a start only under the end they have */
		snprintf(text, sizeof text, "%d", start_at);
		write_attr(s->path, "charge_control_start_threshold", text);
		snprintf(text, sizeof text, "%d", stop_at);
		if (!write_attr(s->path, "charge_control_end_threshold", text))
			return false;
		snprintf(text, sizeof text, "%d", start_at);
		write_attr(s->path, "charge_control_start_threshold", text);
		return true;
	default:
		return false;
	}
}

/* what can be read back says that the switch is not where it was put (a driver set its registers up again) */
static bool slipped(const struct seen *s, bool held)
{
	char text[200];

	switch (s->how) {
	case HOW_BEHAVIOUR:
		return read_attr(s->path, "charge_behaviour", text, sizeof text) &&
			!strstr(text, held ? "[inhibit-charge]" : "[auto]");
	case HOW_THRESHOLD:
		return read_attr(s->path, "charge_control_end_threshold", text, sizeof text) && atoi(text) != stop_at;
	case HOW_SMBX:
		return held && s->switch_online;
	default:
		return false;
	}
}

static void settings(void)
{
	const char *t = getenv("CHARGE_LIMIT_STOP");

	stop_at = t && *t ? atoi(t) : DEFAULT_STOP;
	if (stop_at < 50 || stop_at > HIGHEST_STOP) {
		fprintf(stderr, "vibeos-charge-limit: CHARGE_LIMIT_STOP=%s: 50 to %d, so %d\n", t, HIGHEST_STOP, DEFAULT_STOP);
		stop_at = DEFAULT_STOP;
	}
	t = getenv("CHARGE_LIMIT_START");
	start_at = t && *t ? atoi(t) : stop_at - DEFAULT_GAP;
	if (start_at < 10 || start_at >= stop_at)
		start_at = stop_at - DEFAULT_GAP;
	helper = getenv("CHARGE_LIMIT_HELPER");
}

#ifndef CHARGE_LIMIT_TEST
static const char *how_name(enum how how)
{
	static const char *names[] = { "nothing here can stop charging", "charge_behaviour",
		"charge_control_end_threshold", "the USB input (qcom_smbx)", "the device's helper" };

	return names[how];
}

static double now_s(void)
{
	struct timespec t;

	clock_gettime(CLOCK_BOOTTIME, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

static int uevent_socket(void)
{
	struct sockaddr_nl a = { .nl_family = AF_NETLINK, .nl_groups = 1 };
	int fd = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_KOBJECT_UEVENT);

	if (fd >= 0 && bind(fd, (struct sockaddr *) &a, sizeof a) < 0) {
		close(fd);
		fd = -1;
	}
	return fd;
}

/* reads all that is there; whether any of it is a power supply's */
static bool power_event(int fd)
{
	char b[8192];
	bool ours = false;
	ssize_t n;

	while ((n = recv(fd, b, sizeof b - 1, 0)) > 0 || (n < 0 && errno == ENOBUFS)) {
		if (n < 0) {
			ours = true;
			continue;
		}
		b[n] = 0;
		for (char *p = b; p < b + n; p += strlen(p) + 1)
			ours |= !strcmp(p, "SUBSYSTEM=power_supply");
	}
	return ours;
}

static void arm(int alarm_fd, int timer_fd, int seconds, bool wake)
{
	struct itimerspec on = { .it_value.tv_sec = seconds }, off = { 0 };

	/* the one that wakes the phone only with the cable in */
	if (alarm_fd >= 0)
		timerfd_settime(alarm_fd, 0, wake ? &on : &off, NULL);
	timerfd_settime(timer_fd, 0, wake && alarm_fd >= 0 ? &off : &on, NULL);
}

int main(int argc, char **argv)
{
	struct seen s;
	bool held = false, said_none = false, failed = false, cable_was = false;
	double wrote = -AGAIN_S, saw = -1, low = -1;
	int alarm_fd, timer_fd, event_fd, signal_fd;
	sigset_t signals;

	settings();
	setvbuf(stdout, NULL, _IOLBF, 0);
	s = look();
	if (argc > 1 && !strcmp(argv[1], "--check")) {
		printf("level %d %%, cable %s, stopped by: %s%s%s\ncharging stops at %d %% and starts again at %d %%: now it %s\n",
		       s.level, s.cable ? "in" : "out", how_name(s.how), *s.path ? ", " : "", s.path, stop_at, start_at,
		       want_held(s.level, false, 0, 0) ? "would be stopped" : "may charge");
		return s.how == HOW_NONE;
	}
	sigemptyset(&signals);
	sigaddset(&signals, SIGTERM);
	sigaddset(&signals, SIGINT);
	sigprocmask(SIG_BLOCK, &signals, NULL);
	signal_fd = signalfd(-1, &signals, SFD_CLOEXEC);
	event_fd = uevent_socket();
	timer_fd = timerfd_create(CLOCK_BOOTTIME, TFD_CLOEXEC | TFD_NONBLOCK);
	alarm_fd = timerfd_create(CLOCK_BOOTTIME_ALARM, TFD_CLOEXEC | TFD_NONBLOCK);
	if (alarm_fd < 0)
		printf("no timer that wakes the phone (%s): a phone that sleeps on the charger may pass the limit\n", strerror(errno));
	if (event_fd < 0)
		printf("no uevents (%s): a plug-in is seen at the next look\n", strerror(errno));
	printf("charging stops at %d %% and starts again at %d %%; by: %s; the battery is at %d %%\n", stop_at, start_at,
	       how_name(s.how), s.level);

	for (;;) {
		double now = now_s();
		bool cable, hold, slip = false;
		struct pollfd p[] = { { signal_fd, POLLIN, 0 }, { timer_fd, POLLIN, 0 }, { event_fd, POLLIN, 0 }, { alarm_fd, POLLIN, 0 } };

		s = look();
		if (s.level >= 0)
			saw = now;
		if (s.level < 0 || s.level > start_at)
			low = -1;
		else if (low < 0)
			low = now;
		if (s.how == HOW_NONE) {
			/* a charger's driver may still load */
			if (!said_none && now > 120) {
				printf("%s: no limit on this device\n", how_name(s.how));
				said_none = true;
			}
		} else {
			cable = cable_in(&s, held);
			/* with the cable out charging is allowed again: the next plug-in then shows, and is looked at at once */
			hold = cable && want_held(s.level, held, saw < 0 ? -1 : (int) (now - saw),
						   low < 0 ? 0 : (int) (now - low + 0.5));
			slip = slipped(&s, held);
			if (s.how == HOW_THRESHOLD ? slip && now - wrote >= SLIPPED_S :
			    hold != held || (slip && now - wrote >= SLIPPED_S) || (hold && now - wrote >= AGAIN_S)) {
				bool ok = set_held(&s, hold);

				wrote = now;
				if (!ok && !failed)
					printf("could not %s charging: %s\n", hold ? "stop" : "allow", strerror(errno));
				else if (ok && hold != held)
					printf("%d %%: charging %s\n", s.level, hold ? "stopped" : cable ? "goes on" : "allowed again (no cable)");
				failed = !ok;
				if (ok)
					held = hold;
			}
			if (cable != cable_was)
				printf("cable %s at %d %%\n", cable ? "in" : "out", s.level);
			cable_was = cable;
		}
		/* a stop that failed or did not stay is tried again soon */
		arm(alarm_fd, timer_fd, failed || slip ? LOOK_MIN_S : next_look(s.level, held, cable_in(&s, held)), cable_in(&s, held));
		for (;;) {
			unsigned long long fired;

			if (poll(p, 4, -1) < 0 && errno != EINTR)
				return 1;
			if (p[0].revents)
				goto end;
			if ((p[1].revents && read(timer_fd, &fired, sizeof fired) > 0) ||
			    (p[3].revents && read(alarm_fd, &fired, sizeof fired) > 0))
				break;
			if (p[2].revents && power_event(event_fd)) {
				usleep(300000);         /* a plug-in is a burst of them */
				power_event(event_fd);
				break;
			}
		}
	}
end:
	/* stopped by hand, or the phone ends: the charger as its driver has it */
	if (held && s.how != HOW_THRESHOLD)
		set_held(&s, false);
	return 0;
}
#endif
