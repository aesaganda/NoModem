/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Phase-aware 5 ms capture scheduler (scan_sched.h). Plain C. */
#include "scan_sched.h"

/* PSS useful part is 66.7 us (16000 cycles) and starts 71.35 us (17124 cycles) after the SSS useful start; a 16 MS/s
 * burst of 16380 raw words lasts 245700 cycles (1.024 ms). 10 us margin at both ends. */
enum {
	pss_span_cycles = 16000,
	sss_lead_cycles = 17124,
	margin_cycles = 2400,
	usable_start = sss_lead_cycles + margin_cycles,
	usable_end_margin = pss_span_cycles + margin_cycles,
	burst_cycles = 16380 * 15,	/* 15 cycles per 16 MS/s raw sample */
};

static uint64_t frame_mod(uint64_t v) { return v % CS_FRAME5_CYCLES; }

static unsigned bin_of(uint64_t bin_index) { return (unsigned)(bin_index % CS_SCHED_BINS); }

/* Bins whose whole 100 us interval lies inside the burst's PSS+SSS usable window. */
static void range(uint64_t t0, int words, uint64_t *first, uint64_t *last)
{
	const uint64_t dur = (uint64_t)words * 15U;
	const uint64_t ws = t0 + usable_start;
	*first = (ws + CS_SCHED_BIN_CYCLES - 1) / CS_SCHED_BIN_CYCLES;
	if (dur <= (uint64_t)(usable_start + usable_end_margin)) {
		*last = *first;
		return;
	}
	*last = (t0 + dur - usable_end_margin) / CS_SCHED_BIN_CYCLES;
}

int cs_sched_count(uint64_t cov)
{
	int n = 0;
	for (unsigned b = 0; b < CS_SCHED_BINS; b++) n += (int)((cov >> b) & 1U);
	return n;
}

void cs_sched_reset(uint64_t *cov) { *cov = 0; }

bool cs_sched_done(uint64_t cov) { return cov == ~0ULL; } /* CS_SCHED_BINS is 64 */

/* Capture start whose usable window begins exactly at bin boundary `bin` of the 5 ms frame:
 * t0 + usable_start == bin * bin_cycles (mod 5 ms). */
static uint64_t aligned_time(uint64_t earliest, unsigned bin)
{
	const uint64_t frame = CS_FRAME5_CYCLES;
	const uint64_t want = frame_mod((uint64_t)bin * CS_SCHED_BIN_CYCLES + frame - usable_start);
	const uint64_t cur = frame_mod(earliest);
	return earliest + frame_mod(want + frame - cur);
}

uint64_t cs_sched_next(uint64_t cov, uint64_t now, uint64_t lead)
{
	if (cs_sched_done(cov)) return 0;
	const uint64_t earliest = now + lead;
	uint64_t best_at = 0;
	int best_gain = -1;
	for (unsigned b = 0; b < CS_SCHED_BINS; b++) {
		if ((cov >> b) & 1U) continue;
		const uint64_t at = aligned_time(earliest, b);
		uint64_t first, last;
		range(at, 16380, &first, &last);
		int gain = 0;
		for (uint64_t k = first; k < last; k++) gain += !((cov >> bin_of(k)) & 1U);
		if (gain == 0) continue;
		/* A capture covering more new phases first (keeps the burst count near the six-burst optimum), then
		 * the earliest start. */
		if (gain > best_gain || (gain == best_gain && (!best_at || at < best_at))) {
			best_at = at;
			best_gain = gain;
		}
	}
	return best_at;
}

void cs_sched_mark(uint64_t *cov, uint64_t t0, int words)
{
	uint64_t first, last;
	range(t0, words, &first, &last);
	for (uint64_t k = first; k < last; k++) *cov |= 1ULL << bin_of(k);
}
