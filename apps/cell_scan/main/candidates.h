/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef SCAN_CANDIDATES_H_
#define SCAN_CANDIDATES_H_

#include <math.h>

#include "scan.h"

/* Precise CRS timing alone can survive a failed MIB attempt. Keep a decoded
 * cell even with coarse timing, but only use a precise one for the crystal. */
static inline bool scan_mib_result(struct cell *c, int rc, bool precise)
{
	if (rc != 1 || c->nprb <= 0) c->nprb = 0;
	c->xtal_ok = c->nprb > 0 && precise;
	return c->nprb > 0;
}

/* One PSS round spans several bursts. Weak hits still need a MIB, so don't
 * let them fill every slot before a later burst gives a definite hit. */
static inline int scan_keep(struct cell *found, int n, int max, const struct cell *c)
{
	int i = 0;
	while (i < n && found[i].pci != c->pci) i++;
	if (i < n) {
		if (found[i].sss >= c->sss) return n;
	} else if (n == max) {
		if (c->weak) return n;
		for (int j = 0; j < n; j++)
			if (found[j].weak && (i == n || found[j].sss < found[i].sss)) i = j;
		if (i == n) return n;
	}
	found[i] = *c;
	return i == n ? n + 1 : n;
}

/* True when khz is inside the occupied spectrum of a cell already identified with a MIB: no other carrier can
 * be centred there, so the scan can skip those raster points. 200 kHz guard against edge rounding and adjacent
 * cells; the centre is the raster point plus the cell's measured offset (cfo_hz: cell - LO). */
static inline bool scan_inside_band(const struct cell *out, int n, int32_t khz)
{
	for (int j = 0; j < n; j++) {
		const struct cell *c = &out[j];
		if (!c->nprb || c->layout != CS_FDD_NORMAL) continue;
		const float center_khz = (float)c->khz + c->cfo_hz / 1000.0f;
		const float half_khz = (float)c->nprb * 90.0f - 200.0f; /* nprb * 180 kHz / 2 */
		if (half_khz > 0.0f && fabsf((float)khz - center_khz) < half_khz) return true;
	}
	return false;
}
#endif
