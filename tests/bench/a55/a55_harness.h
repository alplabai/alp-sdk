/*
 * Copyright 2026 Alp Lab AB
 * SPDX-License-Identifier: Apache-2.0
 *
 * Timing and result checking for the Cortex-A55 Linux benchmark.
 *
 * Method, per workload:
 *   1. setup(), one run(), read the output back and compare it with a
 *      reference computed on the build host (ok=1 / ok=0, err= is the
 *      largest difference found);
 *   2. one untimed sample to warm the caches;
 *   3. SAMPLES timed samples of `iters` runs each, on CLOCK_MONOTONIC_RAW
 *      (not slewed by NTP, unlike CLOCK_MONOTONIC);
 *   4. print the best (min) and the median sample, in ns per run.
 *
 * The process is pinned to one core, so it cannot migrate between a warm and
 * a cold L1 in the middle of a measurement.  Nothing is written except to
 * stdout and nothing needs root.
 */

#ifndef ALP_A55_HARNESS_H_
#define ALP_A55_HARNESS_H_

#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* sched_setaffinity, CPU_SET */
#endif

#include <math.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>
#include <time.h>

#include "a55_work.h"

#define SAMPLES 31

typedef struct {
	const char *name;
	unsigned    iters; /* runs per timed sample, fixed so builds compare */
	/* Allowed difference: relative to the largest reference value when
	 * `relative`, else in output units (integer LSB). */
	double tol;
	int    relative;
	void (*setup)(void);
	void (*run)(void);
	size_t (*result)(double *out);
} a55_work_t;

/* Generated on the host by build.sh. */
typedef struct {
	const char   *name;
	const double *v;
	size_t        n;
} a55_ref_t;

#ifndef A55_EMIT_REF
extern const a55_ref_t a55_refs[];
#endif

static inline uint64_t a55_now_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
	return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static inline int a55_cmp_double(const void *a, const void *b)
{
	const double x = *(const double *)a, y = *(const double *)b;
	return (x > y) - (x < y);
}

static inline void a55_print_ref(const char *name, const double *v, size_t n)
{
	printf("static const double ref_%s[] = {\n", name);
	for (size_t i = 0; i < n; i++) {
		printf("%.17g,\n", v[i]);
	}
	printf("};\n");
}

#ifndef A55_EMIT_REF

/* The frequency governor decides what every number below means, so it is
 * printed before and after the run.  "n/a" where the kernel has no cpufreq. */
static inline void a55_print_cpufreq(const char *when, int cpu)
{
	static const char *const node[] = { "scaling_governor", "scaling_cur_freq" };
	char                     val[2][64];

	for (int i = 0; i < 2; i++) {
		char path[128];
		snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpufreq/%s", cpu, node[i]);
		strcpy(val[i], "n/a");
		FILE *f = fopen(path, "r");
		if (f != NULL) {
			if (fscanf(f, "%63s", val[i]) != 1) {
				strcpy(val[i], "n/a");
			}
			fclose(f);
		}
	}
	printf("BENCH-HW when=%s cpu=%d governor=%s cur_freq_khz=%s\n", when, cpu, val[0], val[1]);
}

/* Returns 1 when the workload's output matches its reference. */
static inline int a55_check(const a55_work_t *w, double *worst)
{
	static double out[MAX_OUT];
	const size_t  n = w->result(out);

	*worst = 0.0;
	for (const a55_ref_t *r = a55_refs; r->name != NULL; r++) {
		if (strcmp(r->name, w->name) != 0) {
			continue;
		}
		double scale = 0.0;
		for (size_t i = 0; i < r->n; i++) {
			scale = fmax(scale, fabs(r->v[i]));
		}
		for (size_t i = 0; i < r->n && i < n; i++) {
			const double d = fabs(out[i] - r->v[i]);
			/* A NaN fails: it must not vanish in fmax(). */
			*worst = (isnan(d) || isnan(*worst)) ? NAN : fmax(*worst, d);
		}
		if (w->relative && scale > 0.0) {
			*worst /= scale;
		}
		return n == r->n && *worst <= w->tol;
	}
	return 0; /* no reference is a failure, not a pass */
}

#endif /* A55_EMIT_REF */

/*
 * Program body shared by a55_dsp.c and a55_sdk.c.  Arguments:
 *   [cpu]        core to pin to (default 1; core 0 takes most interrupts)
 *   --emit-ref   host build only: print the outputs as C arrays and exit
 */
static inline int
a55_main(int argc, char **argv, const char *suite, const a55_work_t *work, size_t n_work)
{
#ifdef A55_EMIT_REF
	static double out[MAX_OUT];
	(void)argc;
	(void)argv;
	(void)suite;
	for (size_t i = 0; i < n_work; i++) {
		work[i].setup();
		work[i].run();
		a55_print_ref(work[i].name, out, work[i].result(out));
	}
	return 0;
#else
	const int cpu = (argc > 1) ? atoi(argv[1]) : 1;
	cpu_set_t set;
	CPU_ZERO(&set);
	CPU_SET(cpu, &set);
	if (sched_setaffinity(0, sizeof(set), &set) != 0) {
		perror("sched_setaffinity");
		printf("RESULT FAIL\n");
		return 1;
	}

	struct utsname u;
	uname(&u);
	printf("BENCH-CFG suite=%s build=%s compiler=\"%s\" samples=%d clock=CLOCK_MONOTONIC_RAW\n",
	       suite,
	       A55_BUILD,
	       __VERSION__,
	       SAMPLES);
	printf("BENCH-HW kernel=%s machine=%s\n", u.release, u.machine);
	/* Keep the core busy for a moment first: a governor that lowers the clock
	 * of an idle core would otherwise print the idle speed as the start. */
	for (const uint64_t until = a55_now_ns() + 200000000ull; a55_now_ns() < until;) {
	}
	a55_print_cpufreq("start", cpu);

	int fails = 0;
	for (size_t i = 0; i < n_work; i++) {
		const a55_work_t *w = &work[i];
		double            t[SAMPLES], err;

		w->setup();
		w->run();
		const int ok = a55_check(w, &err);
		fails += !ok;

		for (int s = -1; s < SAMPLES; s++) { /* sample -1 is the warm-up */
			const uint64_t t0 = a55_now_ns();
			for (unsigned k = 0; k < w->iters; k++) {
				w->run();
			}
			const uint64_t t1 = a55_now_ns();
			if (s >= 0) {
				t[s] = (double)(t1 - t0) / w->iters;
			}
		}
		qsort(t, SAMPLES, sizeof(t[0]), a55_cmp_double);
		printf("BENCH name=%s iters=%u min_ns=%.1f med_ns=%.1f err=%.2g ok=%d\n",
		       w->name,
		       w->iters,
		       t[0],
		       t[SAMPLES / 2],
		       err,
		       ok);
		fflush(stdout);
	}

	a55_print_cpufreq("end", cpu);
	printf("RESULT %s\n", fails == 0 ? "PASS" : "FAIL");
	return fails != 0;
#endif
}

#endif /* ALP_A55_HARNESS_H_ */
