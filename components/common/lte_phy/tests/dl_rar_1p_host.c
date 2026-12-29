/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host test of the legacy 50 PRB (10 MHz) decoder on a synthetic 16 MS/s cell: 1, 2 and 4 ports, SI-RNTI
 * DCI 1A + PDSCH (CRC24A) through esp_sdr_cell_regs_build() / esp_sdr_si_from_capture(). Run with lte20.sh. */
#include <complex.h>
#include <errno.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <esp_sdr/esp_sdr_rx.h>
#include "esp_sdr/dl_decode.h"
#include "srsran.h"
#include "lte_phy_internal.h"

#include "lte_synth.h"

int pusch_arena_init(void);

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); fails++; } } while (0)

static void legacy_offsets(int off[14], int cp[14])
{
	for (int sl = 0; sl < 2; sl++) {
		int p = 0;

		for (int s = 0; s < 7; s++) {
			cp[sl * 7 + s] = s == 0 ? 80 : 72;
			p += cp[sl * 7 + s];
			off[sl * 7 + s] = sl * 7680 + p;
			p += 1024;
		}
	}
}

static void run_case(int pci, int ports)
{
	static uint32_t words[17000];
	static const uint8_t payload[7] = {0x40, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06};
	const int S0 = 300, start = 288; /* S0 * 24 / 25 */
	int off[14], cp[14];

	memcpy(synth_payload, payload, sizeof(payload));
	synth_build(pci, 50, ports, 2, 1, 5, 0, 50);
	legacy_offsets(off, cp);
	synth_time(17000, words, 16e6, 15360000.0, S0, off, cp, 1024);
	esp_sdr_dl_set_pci(pci);
	esp_sdr_dl_set_cfo(0.0f);
	esp_sdr_dl_set_ports(ports);
	CHECK(esp_sdr_cell_regs_build(pci, 1, false) == 0, "cell_regs_build");
	int cfi = 0;
	float metric = 0;

	CHECK(esp_sdr_pcfich(words, 17000, start, 5, &cfi, &metric) == 0 && cfi == 2 && metric >= 0.8f,
	      "ports %d PCFICH: CFI %d metric %.2f", ports, cfi, metric);
	uint8_t out[64] = {0};
	const int n = esp_sdr_si_from_capture(words, 17000, start, 5, out, sizeof(out));

	CHECK(n == 7 && memcmp(out, payload, 7) == 0, "ports %d SIB1 PDSCH -> %d, got %02x %02x %02x %02x %02x %02x %02x", ports, n, out[0],out[1],out[2],out[3],out[4],out[5],out[6]);
}

int main(void)
{
	if (pusch_arena_init() != 0) return 2;
	run_case(42, 1);
	run_case(42, 2);
	run_case(42, 4);
	run_case(1, 1);
	if (fails) printf("dl_rar 50 PRB 1/2/4 ports: %d checks FAILED\n", fails);
	else printf("dl_rar 50 PRB 1/2/4 ports: all checks passed\n");
	return fails != 0;
}
