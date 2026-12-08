/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * matrix: falling symbols on the terminal, as a screen saver.
 *
 *   matrix [-r ROWS] [-c COLS] [-t SECONDS] [-k green|blue|red] [-d MSEC]
 *
 * Registered for distribution: the symbols are computed on whatever node
 * the arbiter picks and drawn on the terminal it was started from, one
 * write() per frame through the shadow task. It asks the terminal for its
 * size (an ioctl that is forwarded, too) and runs until Ctrl-C, which
 * arrives as a forwarded SIGINT; the handler puts the terminal back in
 * order before the program exits.
 */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include "dkminfo.h"

#define MAX_COLS 200

static volatile sig_atomic_t stop;

static void on_signal(int sig)
{
	(void)sig;
	stop = 1;
}

static unsigned int seed;

static unsigned int rnd(void)
{
	seed = seed * 1103515245u + 12345u;
	return (seed >> 16) & 0x7fff;
}

static char symbol(void)
{
	static const char set[] =
		"0123456789abcdefghijklmnopqrstuvwxyz<>[]{}/\\|=+-*#%&$@:;";

	return set[rnd() % (sizeof(set) - 1)];
}

int main(int argc, char **argv)
{
	int rows = 0, cols = 0, seconds = 0, delay = 90, colour = 32;
	int head[MAX_COLS], len[MAX_COLS], i, n;
	struct sigaction sa;
	struct dkminfo di;
	struct winsize ws;
	static char frame[MAX_COLS * 64 + 256];
	time_t end = 0;
	char *p;

	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-r") && i + 1 < argc)
			rows = atoi(argv[++i]);
		else if (!strcmp(argv[i], "-c") && i + 1 < argc)
			cols = atoi(argv[++i]);
		else if (!strcmp(argv[i], "-t") && i + 1 < argc)
			seconds = atoi(argv[++i]);
		else if (!strcmp(argv[i], "-d") && i + 1 < argc)
			delay = atoi(argv[++i]);
		else if (!strcmp(argv[i], "-k") && i + 1 < argc) {
			i++;
			colour = !strcmp(argv[i], "blue") ? 34 : !strcmp(argv[i], "red") ? 31 : 32;
		}
	}
	/* the size of the terminal on the node we were started on */
	memset(&ws, 0, sizeof(ws));
	if (ioctl(1, TIOCGWINSZ, &ws) == 0) {
		if (!rows)
			rows = ws.ws_row;
		if (!cols)
			cols = ws.ws_col;
	}
	if (rows < 4)
		rows = 24;
	if (cols < 4)
		cols = 80;
	if (cols > MAX_COLS)
		cols = MAX_COLS;
	if (delay < 10)
		delay = 10;
	rows--;			/* the last line tells where this runs */

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal;
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);

	dkminfo_read(&di);
	seed = (unsigned int)time(NULL) ^ (unsigned int)getpid() << 8;
	for (i = 0; i < cols; i++) {
		head[i] = -(int)(rnd() % (rows * 2));
		len[i] = 4 + rnd() % (rows > 8 ? rows - 4 : 4);
	}
	if (seconds > 0)
		end = time(NULL) + seconds;

	n = snprintf(frame, sizeof(frame),
		     "\033[?25l\033[2J\033[%d;1H\033[0;%dmmatrix: pid %d on %s (%s%s%s), Ctrl-C ends it\033[0m",
		     rows + 1, colour, (int)getpid(), di.node, di.role,
		     di.o_node[0] ? " from " : "", di.o_node);
	if (write(1, frame, n) < 0)
		return 1;

	while (!stop && (!end || time(NULL) < end)) {
		p = frame;
		for (i = 0; i < cols; i += 2) {		/* every other column */
			int h = head[i], tail = h - len[i];

			/* the symbol that was the head becomes part of the trail */
			if (h - 1 >= 0 && h - 1 < rows)
				p += sprintf(p, "\033[%d;%dH\033[0;%dm%c", h, i + 1, colour, symbol());
			if (h >= 0 && h < rows)
				p += sprintf(p, "\033[%d;%dH\033[1;37m%c", h + 1, i + 1, symbol());
			if (tail >= 0 && tail < rows)
				p += sprintf(p, "\033[%d;%dH ", tail + 1, i + 1);
			head[i]++;
			if (tail > rows) {
				head[i] = -(int)(rnd() % rows);
				len[i] = 4 + rnd() % (rows > 8 ? rows - 4 : 4);
			}
		}
		if (p > frame && write(1, frame, p - frame) < 0)
			break;
		usleep(delay * 1000);
	}

	/* leave the terminal as we found it */
	n = snprintf(frame, sizeof(frame), "\033[0m\033[2J\033[H\033[?25h");
	if (write(1, frame, n) < 0)
		return 1;
	return 0;
}
