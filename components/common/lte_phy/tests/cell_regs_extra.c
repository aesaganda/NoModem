/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host check of lte_regs_make() beyond the srsRAN reference rows (test_cell_regs.c): 6/15/25/50/75/100 PRB,
 * 1/2/4 ports, normal and extended PHICH, phich_m 1/2, against an independent enumeration of the REG positions of
 * 36.211 6.2.4 and table 6.2.4-1 (including a 6 PRB cell's 4-symbol control region for CFI 3: 36.212 5.3.4). */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cell_regs.h"
#include "esp_sdr/dl_decode.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL: "); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); fails++; } } while (0)

static int expected_regs(int nprb, int ports, uint16_t *out)
{
	const int nsc = 12 * nprb, four = ports == 4;
	int n = 0;

	for (int prb = 0; prb < nprb; prb++) {
		out[n++] = (uint16_t)(0 * nsc + 12 * prb + 0);
		out[n++] = (uint16_t)(0 * nsc + 12 * prb + 6);
		if (four) {
			out[n++] = (uint16_t)(1 * nsc + 12 * prb + 0);
			out[n++] = (uint16_t)(1 * nsc + 12 * prb + 6);
		} else {
			for (int j = 0; j < 3; j++) out[n++] = (uint16_t)(1 * nsc + 12 * prb + 4 * j);
		}
		for (int j = 0; j < 3; j++) out[n++] = (uint16_t)(2 * nsc + 12 * prb + 4 * j);
		if (nprb <= 10) {
			for (int j = 0; j < 3; j++) out[n++] = (uint16_t)(3 * nsc + 12 * prb + 4 * j);
		}
	}
	return n;
}

static int contains(const uint16_t *a, int n, uint16_t v)
{
	for (int i = 0; i < n; i++) {
		if (a[i] == v) return i;
	}
	return -1;
}

static int cmp16(const void *a, const void *b)
{
	return (int)*(const uint16_t *)a - (int)*(const uint16_t *)b;
}

static void check_tables(int pci, int nprb, int ports, int phich_res, bool phich_ext, int phich_m)
{
	uint16_t pdcch[3][1000], phich[50][3], all[1200], free_exp[1200];

	memset(pdcch, 0, sizeof(pdcch));
	memset(phich, 0, sizeof(phich));
	struct lte_regs r = {.phich = phich, .pdcch = {pdcch[0], pdcch[1], pdcch[2]}, .cap = 1000, .ports = (uint8_t)ports};
	const int nsc = 12 * nprb;
	uint64_t used[1200 / 64 + 1];

	CHECK(lte_regs_make_m(pci, nprb, phich_res, phich_ext, phich_m, &r) == 0, "pci %d %d PRB %d ports", pci, nprb,
	      ports);
	const int nregs = expected_regs(nprb, ports, all);

	CHECK(contains(all, nregs, 0) >= 0, "sanity");
	/* PCFICH: 4 REGs of symbol 0 at the 36.211 6.7.4 positions. */
	for (int i = 0; i < 4; i++) {
		const int k = (6 * (pci % (2 * nprb)) + i * nprb / 2 * 6) % nsc;

		CHECK(r.pcfich[i] == k, "pci %d %d PRB: pcfich[%d] %d want %d", pci, nprb, i, r.pcfich[i], k);
		CHECK(contains(all, nregs, r.pcfich[i]) >= 0, "%d PRB pcfich not a REG", nprb);
	}
	for (int i = 0; i < 4; i++) {
		for (int j = i + 1; j < 4; j++) CHECK(r.pcfich[i] != r.pcfich[j], "pcfich duplicate");
	}
	/* PHICH group count: ceil(Ng N_RB / 8) * phich_m. */
	static const int num[] = {1, 1, 1, 2}, den[] = {48, 16, 8, 8};
	const int groups = phich_m * ((num[phich_res] * nprb + den[phich_res] - 1) / den[phich_res]);

	CHECK(r.phich_groups == groups, "pci %d %d PRB Ng %d m %d: %d PHICH groups want %d", pci, nprb, phich_res,
	      phich_m, r.phich_groups, groups);
	memset(used, 0, sizeof(used));
	for (int i = 0; i < 4; i++) {
		const int at = contains(all, nregs, r.pcfich[i]);

		CHECK(at >= 0 && !(used[at / 64] & (1ULL << (at % 64))), "pcfich clash");
		if (at >= 0) used[at / 64] |= 1ULL << (at % 64);
	}
	for (int g = 0; g < groups; g++) {
		for (int i = 0; i < 3; i++) {
			const uint16_t e = phich[g][i];
			const int at = contains(all, nregs, e);

			CHECK(at >= 0, "pci %d %d PRB: phich %d/%d entry %d not a REG", pci, nprb, g, i, e);
			if (at < 0) continue;
			CHECK(!(used[at / 64] & (1ULL << (at % 64))), "pci %d %d PRB: phich %d/%d clashes", pci, nprb, g, i);
			used[at / 64] |= 1ULL << (at % 64);
			if (phich_ext) {
				CHECK(e / nsc == i, "pci %d %d PRB: extended PHICH %d/%d in symbol %d", pci, nprb, g, i,
				      e / nsc);
			} else {
				CHECK(e / nsc == 0, "pci %d %d PRB: normal PHICH %d/%d in symbol %d", pci, nprb, g, i,
				      e / nsc);
			}
		}
	}
	/* PDCCH: for each CFI its symbols' free REGs, each exactly once, nregs a multiple of 9. */
	for (int cfi = 1; cfi <= 3; cfi++) {
		const int ctrl = nprb <= 10 ? cfi + 1 : cfi;
		int nf = 0;

		for (int i = 0; i < nregs; i++) {
			if (all[i] / nsc < ctrl && !(used[i / 64] & (1ULL << (i % 64)))) free_exp[nf++] = all[i];
		}
		qsort(free_exp, (size_t)nf, sizeof(free_exp[0]), cmp16);
		{
			uint16_t tmp[1200];

			for (int i = 0; i < nf; i++) tmp[i] = pdcch[cfi - 1][i];
			qsort(tmp, (size_t)nf, sizeof(tmp[0]), cmp16);
			for (int i = 0; i < nf; i++) {
				CHECK(tmp[i] == free_exp[i], "pci %d %d PRB %d ports CFI %d: REGs differ at %d (%d vs %d)",
				      pci, nprb, ports, cfi, i, tmp[i], free_exp[i]);
			}
		}
		CHECK(r.nregs[cfi - 1] == (nf / 9) * 9, "pci %d %d PRB %d ports CFI %d: %d REGs want %d", pci, nprb,
		      ports, cfi, r.nregs[cfi - 1], (nf / 9) * 9);
	}
	/* 1 port has the same REG tables as 2 ports (36.211 6.2.4: quadruplets assume CRS on ports 0 and 1). */
	if (ports == 1) {
		uint16_t pdcch2[3][1000], phich2[50][3];

		memset(pdcch2, 0, sizeof(pdcch2));
		memset(phich2, 0, sizeof(phich2));
		struct lte_regs r2 = {.phich = phich2,
				      .pdcch = {pdcch2[0], pdcch2[1], pdcch2[2]},
				      .cap = 1000,
				      .ports = 2};

		CHECK(lte_regs_make_m(pci, nprb, phich_res, phich_ext, phich_m, &r2) == 0, "2 ports build");
		CHECK(r2.phich_groups == r.phich_groups, "1 vs 2 ports groups");
		CHECK(memcmp(r.pcfich, r2.pcfich, sizeof(r.pcfich)) == 0, "1 vs 2 ports pcfich");
		CHECK(memcmp(phich, phich2, sizeof(r2.phich[0]) * groups) == 0, "1 vs 2 ports phich");
		CHECK(memcmp(r.nregs, r2.nregs, sizeof(r.nregs)) == 0, "1 vs 2 ports nregs");
		for (int c = 0; c < 3; c++) {
			CHECK(memcmp(pdcch[c], pdcch2[c], sizeof(pdcch[c])) == 0, "1 vs 2 ports pdcch[%d]", c);
		}
	}
}

int main(void)
{
	static const int widths[] = {6, 15, 25, 50, 75, 100};
	static const int ports[] = {1, 2, 4};
	static const int pcis[] = {0, 1, 5, 42, 503};

	for (unsigned w = 0; w < sizeof(widths) / sizeof(widths[0]); w++) {
		for (unsigned p = 0; p < sizeof(ports) / sizeof(ports[0]); p++) {
			check_tables(pcis[w % 5], widths[w], ports[p], (int)(w % 4), (w & 1) != 0, 1);
		}
		check_tables(pcis[(w + 1) % 5], widths[w], 2, widths[w] == 6 ? 2 : 3, false, 2);
		check_tables(pcis[(w + 2) % 5], widths[w], 1, widths[w] == 6 ? 1 : 0, true, 2);
	}
	/* The 50 PRB tables of the legacy decoder: 1-port build equals the 2-port one; invalid ports rejected. */
	uint16_t ref[3][CELL_REGS_MAX], refph[13][3];
	uint16_t refn[3];

	esp_sdr_dl_set_ports(2);
	CHECK(esp_sdr_cell_regs_build(7, 2, false) == 0, "build 2 ports");
	memcpy(ref, cell_pdcch_regs, sizeof(ref));
	memcpy(refph, cell_phich_regs, sizeof(refph));
	memcpy(refn, cell_pdcch_nregs, sizeof(refn));
	esp_sdr_dl_set_ports(1);
	CHECK(esp_sdr_cell_regs_build(7, 2, false) == 0, "build 1 port");
	CHECK(memcmp(ref, cell_pdcch_regs, sizeof(ref)) == 0 && memcmp(refph, cell_phich_regs, sizeof(refph)) == 0 &&
	      memcmp(refn, cell_pdcch_nregs, sizeof(refn)) == 0,
	      "legacy 1-port tables differ from 2-port");
	esp_sdr_dl_set_ports(3);
	CHECK(esp_sdr_cell_regs_build(7, 2, false) == -1, "ports 3 accepted");
	esp_sdr_dl_set_ports(2);

	if (fails) printf("cell_regs_extra: %d checks FAILED\n", fails);
	else printf("cell_regs_extra: all checks passed\n");
	return fails != 0;
}
