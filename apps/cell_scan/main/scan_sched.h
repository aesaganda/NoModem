/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Phase-aware capture scheduler for the LTE PSS search: plain C, also built on the PC.
 *
 * A cell's PSS+SSS pair repeats every 5 ms and spans 138 us; a 16 MS/s burst holds 1.024 ms. The old fixed
 * schedule (six bursts 0.85 ms apart modulo 5 ms) waits a whole 5 ms frame whenever processing a burst takes
 * longer than 0.85 ms. This tracks which PSS-start phases of the 5 ms period have had a whole PSS+SSS pair inside a
 * burst, and picks the earliest future capture that covers an uncovered phase. */
#ifndef SCAN_SCHED_H_
#define SCAN_SCHED_H_

#include <stdbool.h>
#include <stdint.h>

#define CS_MS_CYCLES 240000U	/* 240 MHz cycles per ms */
#define CS_FRAME5_CYCLES (5U * CS_MS_CYCLES)
#define CS_SCHED_BINS 64U	/* 78.125 us bins over the 5 ms period, one bit each */
#define CS_SCHED_BIN_CYCLES (CS_FRAME5_CYCLES / CS_SCHED_BINS)

/* Reset the covered-phase set. */
void cs_sched_reset(uint64_t *cov);
/* True when every 78.125 us phase of the 5 ms period has had a full PSS+SSS pair inside some capture. */
bool cs_sched_done(uint64_t cov);
/* Earliest capture start (cycles) at or after `now + lead` whose PSS+SSS usable window covers at least one
 * uncovered bin; 0 when cov is already full. */
uint64_t cs_sched_next(uint64_t cov, uint64_t now, uint64_t lead);
/* Mark the phases covered by a burst of `words` raw 16 MS/s samples starting at cycle t0. */
void cs_sched_mark(uint64_t *cov, uint64_t t0, int words);
/* Number of covered bins (diagnostics and tests). */
int cs_sched_count(uint64_t cov);

#endif
