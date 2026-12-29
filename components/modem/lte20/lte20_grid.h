/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef LTE20_GRID_H_
#define LTE20_GRID_H_

#include <stdbool.h>

/* Data REs in one PRB for the two- or four-port FDD receiver. The central
 * 72 subcarriers can occupy half a PRB at either edge on odd bandwidths.
 */
static inline unsigned lte20_pdsch_re_mask(int nsc, int prb, bool centre, bool crs, int vs3)
{
	unsigned mask = 0xfffU;
	if (centre) {
		const int low = nsc / 2 - 36 - 12 * prb;
		const int high = low + 72;

		if (low < 12 && high > 0) {
			const int start = low > 0 ? low : 0;
			const int stop = high < 12 ? high : 12;

			mask &= ~((1U << stop) - (1U << start));
		}
	}
	if (crs) mask &= ~(0x249U << vs3);
	return mask;
}

/* Data REs in one PRB for a 1-port cell: CRS only on port 0 (two REs per PRB, not four). vshift = PCI mod 6;
 * lp4: the slot symbol is 4 (OFDM symbol 4 or 11), where port 0's comb shifts by 3 (36.211 6.10.1). */
static inline unsigned lte20_pdsch_re_mask_1p(int nsc, int prb, bool centre, bool crs, int vshift, bool lp4)
{
	unsigned mask = 0xfffU;
	if (centre) {
		const int low = nsc / 2 - 36 - 12 * prb;
		const int high = low + 72;

		if (low < 12 && high > 0) {
			const int start = low > 0 ? low : 0;
			const int stop = high < 12 ? high : 12;

			mask &= ~((1U << stop) - (1U << start));
		}
	}
	if (crs) {
		const int k0 = (vshift + (lp4 ? 3 : 0)) % 6;

		mask &= ~((1U << k0) | (1U << (k0 + 6)));
	}
	return mask;
}

#endif
