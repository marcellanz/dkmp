/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * mandel: a CPU-bound job with visible output, the Mandelbrot set in ASCII.
 *
 *   mandel [-w COLS] [-h ROWS] [-i ITERATIONS] [-r REPEAT] [-q]
 *
 * -r repeats the computation to make it take longer; -q prints only the
 * summary line.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "dkminfo.h"

static double now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

int main(int argc, char **argv)
{
	static const char shades[] = " .:-=+*#%@";
	int w = 64, h = 20, max_iter = 2000, repeat = 1, quiet = 0;
	unsigned long sum = 0;
	struct dkminfo di;
	char *line;
	double t0;
	int i, x, y, r;

	for (i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-w") && i + 1 < argc)
			w = atoi(argv[++i]);
		else if (!strcmp(argv[i], "-h") && i + 1 < argc)
			h = atoi(argv[++i]);
		else if (!strcmp(argv[i], "-i") && i + 1 < argc)
			max_iter = atoi(argv[++i]);
		else if (!strcmp(argv[i], "-r") && i + 1 < argc)
			repeat = atoi(argv[++i]);
		else if (!strcmp(argv[i], "-q"))
			quiet = 1;
	}
	if (w < 1 || w > 200 || h < 1 || h > 100 || max_iter < 1 || repeat < 1) {
		fprintf(stderr, "mandel: bad size\n");
		return 2;
	}
	line = malloc(w + 2);
	dkminfo_read(&di);
	t0 = now();

	for (r = 0; r < repeat; r++) {
		sum = 0;
		for (y = 0; y < h; y++) {
			for (x = 0; x < w; x++) {
				double cr = -2.2 + 3.2 * x / w, ci = -1.2 + 2.4 * y / h;
				double zr = 0, zi = 0, t;
				int n = 0;

				while (zr * zr + zi * zi < 4.0 && n < max_iter) {
					t = zr * zr - zi * zi + cr;
					zi = 2 * zr * zi + ci;
					zr = t;
					n++;
				}
				sum += n;
				line[x] = n == max_iter ? ' ' : shades[1 + n % 9];
			}
			line[w] = '\n';
			line[w + 1] = '\0';
			if (!quiet && r == repeat - 1)
				fputs(line, stdout);
		}
	}
	printf("mandel: pid %d on %s (%s%s%s), checksum %lu, %.2f s\n", (int)getpid(),
	       di.node, di.role, di.o_node[0] ? " from " : "", di.o_node, sum, now() - t0);
	free(line);
	return 0;
}
