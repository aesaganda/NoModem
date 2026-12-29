/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host test of the receive-only lte20 decoder on synthetic cells: 6/15/25/50/75/100 PRB, 1/2/4 ports, FDD
 * subframe 5 (SIB1-like SI-RNTI DCI 1A + QPSK PDSCH, CRC24A). Checks the whole chain: 40 MS/s resampler, 2048
 * FFT, CRS channel estimates, PCFICH, PDCCH search, PDSCH demap and turbo decode. Run with lte20.sh. */
#include <complex.h>
#include <errno.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <esp_sdr/esp_sdr_rx.h>

#include "lte_phy_internal.h"
#include "lte20.h"
#include "lte20_priv.h"
#include "pie_kernels.h"

#define l20_unpack_pie unpack
#define l20_resamp_pie resamp
#include "../../../common/nr/host/pie_model.h"
#undef l20_unpack_pie
#undef l20_resamp_pie

void l20_unpack_pie(uint32_t *w, int quads) { unpack(w, quads); }
const int16_t *l20_resamp_pie(const int16_t *x, int16_t *out, const int16_t *coef, const int32_t *step, int n,
			      int shift)
{
	return resamp(x, out, coef, step, n, shift);
}
void esp_sdr_rx_span_copy(const struct esp_sdr_rx_span *s, size_t from, size_t n, uint32_t *out)
{
	memcpy(out, s->seg[0].words + from, 4 * n);
}
int pusch_arena_init(void);

static int vit_sat(int v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }
void pie_vit_core(int16_t *m, const int16_t *y, int steps, uint8_t *trace, const int16_t *sign, int16_t *tmp)
{
	for (int s = 0; s < steps; s++, y += 3, trace += 64) {
		const int16_t *in = s & 1 ? tmp : m;
		int16_t *to = s & 1 ? m : tmp;
		for (int j = 0; j < 32; j++) {
			const int16_t *g = sign + 24 * (j / 8) + j % 8;
			const int bm = vit_sat(vit_sat(y[0] * g[0] + y[1] * g[8]) + y[2] * g[16]);
			const int low = vit_sat(in[2 * j] + bm), low_odd = vit_sat(in[2 * j + 1] - bm);
			const int high = vit_sat(in[2 * j] - bm), high_odd = vit_sat(in[2 * j + 1] + bm);
			trace[(j / 16) * 32 + j % 16] = low_odd > low ? 0xff : 0;
			trace[(j / 16) * 32 + j % 16 + 16] = high_odd > high ? 0xff : 0;
			to[j] = (int16_t)(low_odd > low ? low_odd : low);
			to[j + 32] = (int16_t)(high_odd > high ? high_odd : high);
		}
	}
}
#define VIT_SIGN(j, g) (__builtin_parity(2 * (j) & (g)) ? -1 : 1)
#define VIT_SIGN8(j, g) {VIT_SIGN(j, g), VIT_SIGN(j + 1, g), VIT_SIGN(j + 2, g), VIT_SIGN(j + 3, g), \
			 VIT_SIGN(j + 4, g), VIT_SIGN(j + 5, g), VIT_SIGN(j + 6, g), VIT_SIGN(j + 7, g)}
#define VIT_SIGN24(j) {VIT_SIGN8(j, 0133), VIT_SIGN8(j, 0171), VIT_SIGN8(j, 0165)}
const int16_t pie_vit_sign[4][3][8] __attribute__((aligned(16))) = {VIT_SIGN24(0), VIT_SIGN24(8), VIT_SIGN24(16),
								    VIT_SIGN24(24)};

#include "lte_synth.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); fails++; } } while (0)

static int run_case(int pci, int nprb, int ports, int cfi, int phich_res, int alloc_start, int alloc_nprb,
		    bool want_dl)
{
	static uint32_t words[42000];
	static const uint8_t payload[7] = {0x40, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06};
	const int S0 = 400;
	int off[14], cp[14];

	memcpy(synth_payload, payload, sizeof(payload));
	synth_build(pci, nprb, ports, cfi, phich_res, 5, alloc_start, alloc_nprb);
	for (int l = 0; l < 14; l++) {
		off[l] = l20_symbol_offset(l);
		cp[l] = (l % 7) == 0 ? 160 : 144;
	}
	synth_time(42000, words, 40e6, 30720000.0, S0, off, cp, 2048);
	int rc = lte20_cell_set(pci, ports, phich_res, false, nprb);

	CHECK(rc == 0, "cell_set(%d,%d,%d) -> %d", pci, ports, nprb, rc);
	if (rc != 0) return -1;
	struct esp_sdr_rx_span span = {.segs = 1, .count = 42000, .seg[0] = {words, 42000}};
	struct lte20_request req = {.rnti = 0xffff, .want = want_dl ? LTE20_WANT_DL : 0};
	struct lte20_control ctl;

	memset(&ctl, 0, sizeof(ctl));
	rc = lte20_control(&span, S0, 5, &req, &ctl);
	CHECK(rc == 0, "width %d ports %d cfi %d: control -> %d", nprb, ports, cfi, rc);
	if (rc != 0) return -1;
	const int span_syms = cfi + (nprb <= 10 ? 1 : 0);

	CHECK(ctl.cfi == cfi && ctl.nctrl == span_syms, "width %d ports %d: CFI %d/%d, want %d/%d", nprb, ports,
	      ctl.cfi, ctl.nctrl, cfi, span_syms);
	CHECK(ctl.pcfich_quality >= 0.3f, "width %d ports %d: PCFICH quality %.2f", nprb, ports, ctl.pcfich_quality);
	if (!want_dl) return 0;
	CHECK(ctl.dl_found, "width %d ports %d: no DCI 1A", nprb, ports);
	if (!ctl.dl_found) return -1;
	CHECK(ctl.dl.rb_start == alloc_start && ctl.dl.nprb == alloc_nprb && ctl.dl.mcs == 1 && ctl.dl.tbs == 56 &&
	      ctl.dl.rnti == 0xffff,
	      "width %d ports %d: grant rb %d/%d mcs %d tbs %d", nprb, ports, ctl.dl.rb_start, ctl.dl.nprb,
	      ctl.dl.mcs, ctl.dl.tbs);
	uint8_t out[64] = {0};
	rc = lte20_pdsch(&span, S0, 5, &ctl, &ctl.dl, out, sizeof(out));
	CHECK(rc == 7 && memcmp(out, payload, 7) == 0, "width %d ports %d: PDSCH -> %d, first %02x", nprb, ports, rc,
	      out[0]);
	return 0;
}

int main(void)
{
	if (pusch_arena_init() != 0 || lte20_init() != 0) return 2;
	static const int widths[] = {6, 15, 25, 50, 75, 100};
	static const int ports[] = {1, 2, 4};

	for (unsigned w = 0; w < sizeof(widths) / sizeof(widths[0]); w++) {
		const int nprb = widths[w];
		const int cfi = nprb == 6 ? 3 : 2;

		for (unsigned p = 0; p < sizeof(ports) / sizeof(ports[0]); p++) {
			run_case(42, nprb, ports[p], cfi, 1, 0, nprb, true);
			printf("ok: %3d PRB %d ports CFI %d\n", nprb, ports[p], cfi);
		}
	}
	/* 6 PRB CFI 2 (3 control symbols) and CFI 1 (2 symbols, PCFICH only: no 4-CCE candidate fits). */
	run_case(42, 6, 1, 2, 1, 0, 6, true);
	run_case(42, 6, 2, 2, 1, 0, 6, true);
	run_case(42, 6, 1, 1, 1, 0, 6, false);
	run_case(42, 6, 4, 1, 1, 0, 6, false);
	printf("ok: 6 PRB CFI 2 (3 symbols) and CFI 1 (2 symbols)\n");
	/* Partial allocations, odd widths, both port classes. */
	run_case(1, 15, 1, 2, 0, 2, 4, true);
	run_case(7, 25, 1, 2, 3, 5, 7, true);
	run_case(5, 25, 2, 2, 2, 10, 3, true);
	run_case(3, 50, 1, 2, 2, 0, 25, true);
	printf("ok: partial allocations\n");
	/* DCI field widths. */
	static const struct { int nprb, riv, fdd, tdd; } sizes[] = {
		{6, 5, 21, 23}, {15, 7, 22, 25}, {25, 9, 25, 27},
		{50, 11, 27, 29}, {75, 12, 27, 30}, {100, 13, 28, 31},
	};

	for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
		CHECK(lte20_riv_bits(sizes[i].nprb) == sizes[i].riv, "%d PRB RIV bits", sizes[i].nprb);
		CHECK(lte20_dci_1a_bits(sizes[i].nprb, false) == sizes[i].fdd, "%d PRB FDD DCI 1A bits", sizes[i].nprb);
		CHECK(lte20_dci_1a_bits(sizes[i].nprb, true) == sizes[i].tdd, "%d PRB TDD DCI 1A bits", sizes[i].nprb);
	}
	puts("ok: DCI 1A sizes");
	if (fails) printf("lte20 host: %d checks FAILED\n", fails);
	else printf("lte20 host: all checks passed\n");
	return fails != 0;
}
