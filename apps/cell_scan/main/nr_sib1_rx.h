/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Receive-only 5G NR SIB1 reader for cell_scan: CORESET 0 of 48 PRB x 1 symbol, 15 kHz, decoded from one 16 MS/s
 * burst with components/common/nr (nr_dl.c/nr_front.c/nr_code.c) and nr_sib1_parse(). No uplink/transmit code. */
#ifndef NR_SIB1_RX_H_
#define NR_SIB1_RX_H_

#include <stdbool.h>

#include "nr_sib1.h"

struct nr_found;

enum nr_sib1_state {
	NR_SIB1_NOT_TRIED = 0,
	NR_SIB1_OK,
	NR_SIB1_UNSUPPORTED,	/* MIB configuration outside the 48 PRB x 1 symbol, 15 kHz path */
	NR_SIB1_NOMEM,		/* decoder buffers could not be allocated */
	NR_SIB1_FAILED,		/* supported, but no SIB1 was decoded in the tries made */
};

struct nr_sib1_result {
	enum nr_sib1_state state;
	struct nr_sib1 sib;
	int bytes;		/* decoded transport block bytes (0 if none) */
};

/* The MIB configurations this reader supports: 15 kHz SSB and SIB1, k_SSB <= 23, CORESET 0 index 6 or 7 (48 PRB, 1 symbol),
 * searchSpaceZero 0..7. u is the SSB subcarrier spacing / 15 kHz (1 for 15 kHz). Pure helper, also used by host tests. */
static inline bool nr_sib1_supported(int u, int sib1_scs, int kssb, int coreset0, int ss0)
{
	return u == 1 && sib1_scs == 15 && kssb <= 23 && (coreset0 == 6 || coreset0 == 7) && ss0 <= 7;
}

/* Try to read SIB1 of one found cell. Fills out (state and parsed fields); 0 on success (state NR_SIB1_OK), negative errno
 * otherwise (-ENOTSUP unsupported MIB, -ENOMEM, -ENOENT no SIB1 decoded). */
int nr_sib1_read(const struct nr_found *f, struct nr_sib1_result *out);

/* Result of the last nr_scan() for cell i (same order as nr_scan_found()), or NULL. In nr_scan.c. */
const struct nr_sib1_result *nr_scan_sib1(int i);
/* The whole parallel array of the last nr_scan() (same order as nr_scan_found()), or NULL before a scan. */
const struct nr_sib1_result *nr_scan_sib1_all(int *n);

#endif
