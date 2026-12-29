/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host test: phase-aware 5 ms capture scheduler (scan_sched.c). */
#include <assert.h>
#include <stdio.h>

#include "scan_sched.h"

static void run_sim(int proc_ms, int max_bursts, int *bursts_out, double *ms_out)
{
	uint64_t cov = 0x5555555555555555ULL; /* dirty input must be reset */
	cs_sched_reset(&cov);
	assert(cs_sched_count(cov) == 0 && !cs_sched_done(cov));
	uint64_t now = 1234567ULL;
	const uint64_t lead = 5U * CS_MS_CYCLES / 2U;
	int k = 0;
	while (!cs_sched_done(cov) && k < max_bursts) {
		const uint64_t at = cs_sched_next(cov, now, lead);
		assert(at != 0 && at >= now + lead);
		cs_sched_mark(&cov, at, 16380);
		now = at + 16380ULL * 15U + (uint64_t)proc_ms * CS_MS_CYCLES;
		k++;
	}
	assert(cs_sched_done(cov));
	assert(cs_sched_count(cov) == (int)CS_SCHED_BINS);
	assert(cs_sched_next(cov, now, lead) == 0);
	*bursts_out = k;
	*ms_out = (double)(now - 1234567ULL) / CS_MS_CYCLES;
}

int main(void)
{
	/* Every processing time from fast to slow must cover the whole 5 ms phase without stalling. */
	for (int p = 0; p <= 12; p++) {
		int k;
		double ms;
		run_sim(p, 12, &k, &ms);
		assert(k >= 6 && k <= 7);
		assert(ms < 6.0 * 6 + 16380 * 15 / 240000.0 + 6 * p + 25.0);
	}
	/* A short capture (too short for a PSS+SSS pair) covers nothing. */
	uint64_t cov;
	cs_sched_reset(&cov);
	cs_sched_mark(&cov, 0, 1000);
	assert(cs_sched_count(cov) == 0);
	/* Wrapping mid-burst across the 5 ms boundary still marks bins on both sides. */
	cs_sched_reset(&cov);
	cs_sched_mark(&cov, CS_FRAME5_CYCLES - 120000, 16380);
	assert(cs_sched_count(cov) >= 10);
	assert((cov & 1ULL) && (cov >> 63));
	/* Two captures 5 ms apart mark identical bins. */
	uint64_t a = 0, b = 0;
	cs_sched_mark(&a, 400000, 16380);
	cs_sched_mark(&b, 400000 + CS_FRAME5_CYCLES, 16380);
	assert(a == b);
	puts("scan scheduler passed");
	return 0;
}
