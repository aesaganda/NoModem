/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The control-region REG tables of a cell on the chip (36.211 6.2.4, 6.7, 6.9, 6.8.5), as srsRAN's srsran_regs_init:
 * any PCI, bandwidth 6..100 PRB, PHICH resource and duration; 1, 2 or 4 ports, normal CP, FDD. Cells of 10 PRB or
 * less have CFIs 1..3 standing for 2..4 control OFDM symbols (36.212 5.3.4). */
#include <stdbool.h>
#include <stdlib.h>

#include "esp_sdr/dl_decode.h"

int lte_regs_make(int pci, int nprb, int phich_res, bool phich_ext, struct lte_regs *out)
{
	return lte_regs_make_m(pci, nprb, phich_res, phich_ext, 1, out);
}

/* phich_m: 36.211 table 6.9-1's m_i, the PHICH groups of this subframe over N_group (FDD: 1; TDD: 0, 1 or 2 by the
 * UL/DL configuration). The mapping units then run 0 .. m_i N_group - 1 through the same formula (6.9.3). A 1-port
 * cell gets the same tables as 2 ports: symbol-quadruplets are mapped assuming CRS on ports 0 and 1 (36.211 6.2.4). */
int lte_regs_make_m(int pci, int nprb, int phich_res, bool phich_ext, int phich_m, struct lte_regs *out)
{
	static const uint8_t perm[32] = {1, 17, 9, 25, 5, 21, 13, 29, 3, 19, 11, 27, 7, 23, 15, 31,
					 0, 16, 8, 24, 4, 20, 12, 28, 2, 18, 10, 26, 6, 22, 14, 30};
	static const uint8_t ng[4][2] = {{1, 6}, {1, 2}, {1, 1}, {2, 1}}; /* Ng = 1/6, 1/2, 1, 2 */
	/* N_RB <= 10: CFI 1, 2, 3 mean 2, 3 or 4 control OFDM symbols (36.212 5.3.4); wider cells: 1..3 symbols. */
	const int max_ctrl = nprb <= 10 ? 4 : 3;
	const bool four = out->ports == 4;
	/* Per PRB: symbol 0 has 2 REGs (6 REs, 2 CRS), symbols 1..3 have 3 (4 REs); with 4 ports symbol 1 has 2 like
	 * symbol 0. 36.211 table 6.2.4-1. A 1-port cell uses the same REGs: symbol-quadruplets are mapped assuming
	 * CRS on ports 0 and 1 (36.211 6.2.4). */
	const int nsym[4] = {2, four ? 2 : 3, 3, 3};
	int nregs = 0;
	if (pci < 0 || pci > 503 || nprb < 6 || nprb > 100 || phich_res < 0 || phich_res > 3 || phich_m < 0 ||
	    phich_m > 2)
		return -1;
	for (int l = 0; l < max_ctrl; l++) nregs += nprb * nsym[l];
	const int nsc = 12 * nprb;
	/* Work: the REGs, their use, the free ones per symbol, a CFI's list (~6 KB at 100 PRB). */
	uint16_t *reg = malloc(sizeof(uint16_t) * (size_t)(nregs + 4 * 3 * nprb + nregs));
	bool *used = calloc((size_t)nregs, sizeof(bool));
	if (!reg || !used) {
		free(reg), free(used);
		return -1;
	}
	uint16_t *list[4] = {reg + nregs, reg + nregs + 3 * nprb, reg + nregs + 6 * nprb, reg + nregs + 9 * nprb};
	uint16_t *tmp = reg + nregs + 12 * nprb;
	int n = 0, count[4] = {0, 0, 0, 0};
	/* The same order as srsRAN's srsran_regs_init: per PRB sweeps of 3, symbols in increasing l, the two-REG symbols
	 * (0, and 1 with 4 ports) at the first and third sweep. This is increasing k, then symbol. */
	for (int prb = 0; prb < nprb; prb++) {
		int taken[4] = {0, 0, 0, 0};
		for (int sweep = 0; sweep < 3; sweep++) {
			for (int l = 0; l < max_ctrl; l++) {
				if (!(nsym[l] == 3 || (nsym[l] == 2 && sweep != 1))) continue;
				const int j = taken[l]++;
				reg[n++] = (uint16_t)(nsc * l + 12 * prb + j * (nsym[l] == 2 ? 6 : 4));
			}
		}
	}
	/* PCFICH: 4 REGs of symbol 0 from k = 6 (PCI mod 2 N_RB), a quarter of the band apart. */
	for (int i = 0; i < 4; i++) {
		const int k = (6 * (pci % (2 * nprb)) + i * nprb / 2 * 6) % nsc;
		for (int r = 0; r < n; r++) {
			if (reg[r] == k) used[r] = true, out->pcfich[i] = reg[r];
		}
	}
	/* PHICH: mapping units of 3 REGs over the REGs left in symbols 0..2 (extended duration: one per symbol). */
	for (int r = 0; r < n; r++) {
		const int l = reg[r] / nsc;
		if (!used[r] && l < 3) list[l][count[l]++] = (uint16_t)r;
	}
	out->phich_groups = (uint8_t)(phich_m * ((ng[phich_res][0] * nprb + 8 * ng[phich_res][1] - 1) /
						 (8 * ng[phich_res][1])));
	for (int m = 0; m < out->phich_groups; m++) {
		for (int i = 0; i < 3; i++) {
			const int l = phich_ext ? i : 0, nl = count[l], r = list[l][(pci * nl / count[0] + m + i * nl / 3) % nl];
			used[r] = true;
			out->phich[m][i] = reg[r];
		}
	}
	/* PDCCH per CFI: the free REGs of its symbols, through the 32-column interleaver, turned by the PCI. */
	for (int cfi = 1; cfi <= 3; cfi++) {
		const int ctrl = nprb <= 10 ? cfi + 1 : cfi; /* OFDM symbols the CFI stands for */
		int m = 0;
		for (int r = 0; r < n; r++) {
			if (!used[r] && reg[r] / nsc < ctrl) tmp[m++] = reg[r];
		}
		if (m > out->cap) m = out->cap;
		const int rows = (m - 1) / 32 + 1, dummy = 32 * rows - m;
		int k = 0;
		for (int j = 0; j < 32; j++) {
			for (int i = 0; i < rows; i++) {
				const int at = i * 32 + perm[j];
				if (at < dummy) continue;
				const int kp = k < pci ? (m + k - pci % m) % m : (k - pci) % m;
				out->pdcch[cfi - 1][at - dummy] = tmp[kp];
				k++;
			}
		}
		out->nregs[cfi - 1] = (uint16_t)(m / 9 * 9);
	}
	free(reg), free(used);
	return 0;
}

/* The 50 PRB tables (unused ones are dropped at link). */
#include "cell_regs.h"

uint16_t cell_pdcch_regs[3][CELL_REGS_MAX];
uint16_t cell_pdcch_nregs[3], cell_phich_regs[13][3];
int cell_regs_pci = -1, cell_ports = 2;
void esp_sdr_dl_set_ports(int ports) { cell_ports = ports; }

int esp_sdr_cell_regs_build(int pci, int phich_res, bool phich_ext)
{
	if (cell_ports != 1 && cell_ports != 2 && cell_ports != 4) return -1;
	struct lte_regs r = {.phich = cell_phich_regs, .pdcch = {cell_pdcch_regs[0], cell_pdcch_regs[1], cell_pdcch_regs[2]},
			     .cap = CELL_REGS_MAX, .ports = (uint8_t)cell_ports};
	if (lte_regs_make(pci, 50, phich_res, phich_ext, &r) != 0) return -1;
	for (int c = 0; c < 3; c++) cell_pdcch_nregs[c] = r.nregs[c];
	cell_regs_pci = pci;
	return 0;
}
