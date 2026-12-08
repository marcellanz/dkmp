/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * burn: keep one CPU busy for a number of seconds (default 30).
 * Not registered for distribution, so it loads the node it is started on.
 */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

int main(int argc, char **argv)
{
	int seconds = argc > 1 ? atoi(argv[1]) : 30;
	time_t end = time(NULL) + seconds;
	volatile unsigned long n = 0;

	while (time(NULL) < end)
		for (int i = 0; i < 1000000; i++)
			n++;
	return 0;
}
