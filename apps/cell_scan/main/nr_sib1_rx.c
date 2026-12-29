/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Minimal receive-only NR SIB1 reader (see nr_sib1_rx.h). It captures one 16 MS/s burst that starts just before the
 * SIB1 slot (38.213 13, multiplexing pattern 1), runs nr_dl.c's control/PDSCH chain with RNTI 0xffff, kind NR_SI,
 * and parses the transport block with nr_sib1_parse_lenient(). */
#include <errno.h>
#include <math.h>
#include <string.h>

#include "esp_heap_caps.h"
#include <esp_sdr/esp_sdr.h>
#include "sdr_os.h"

#include "scan.h"
#include "nr_dl.h"
#include "nr_sib1_rx.h"

#define P sdr_console_printf

enum { cyc_per_raw = 15, cyc_ms = 240000, lead = 164 };
static const float cyc_sample = 15.625f;	/* 240 MHz cycles per 15.36 MS/s sample */

struct nr_work {
	uint8_t mem[NR_DL_MEM] __attribute__((aligned(16)));
	int8_t soft[NR_SOFT];
	int16_t tones[14][2 * NR_TONES] __attribute__((aligned(16)));
	int16_t room[NR_ROOM] __attribute__((aligned(16)));
};

static struct nr_work *g_work;

static struct nr_work *work_get(void)
{
	if (g_work) return g_work;
	size_t size = sizeof(*g_work);
	void *p = NULL;
	if (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0)
		p = heap_caps_aligned_alloc(16, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
	if (!p) p = heap_caps_aligned_alloc(16, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
	if (!p) return NULL;
	g_work = p;
	return g_work;
}

/* One capture at 16 MS/s whose slot starts near `start` (15.36 MS/s samples into the burst). Fills out on success. */
static int decode_slot(struct nr_work *w, const struct nr_found *f, const struct esp_sdr_rx_burst *b, int slot, float cfo,
		       int lo_khz, int tone0, int start, struct nr_sib1_result *out)
{
	struct nr_dl_slot s;
	memset(&s, 0, sizeof(s));
	s.tones = w->tones;
	s.first = 0;
	s.count = (int)b->count;
	s.pci = f->c.pci;
	s.slot = slot;
	s.lo_khz = lo_khz;
	s.tone0 = tone0;
	s.cfo_hz = cfo;
	s.first_pilot = f->c.dmrs;
	nr_front_level(&s, b->words, s.count);
	/* PSS timing is quantized to NR_DEC raw words (6 at 16 MS/s, ~5.8 samples at 15.36 MS/s). */
	static const int8_t near[] = {0, -8, 8, -16, 16, -24, 24};
	for (unsigned k = 0; k < sizeof(near) / sizeof(near[0]); k++) {
		s.start = start + near[k];
		if (s.start < 0) continue;
		memset(w->soft, 0, sizeof(w->soft));
		struct nr_run g = {.s = &s, .rnti = 0xffff, .kind = NR_SI, .soft = w->soft, .mem = w->mem, .arrived = 1};
		for (int l = 0; l < 14; l++) g.words[l] = b->words;
		while (nr_run_step(&g, w->room, false) == NR_DID) {
		}
		if (!g.found) continue;
		if (scan_diag)
			P("diag   NR SIB1 PCI %d: DCI %s, prb %d+%d symbols %d+%d mcs %d tbs %d, start %d (offset %+d)\n",
			  s.pci, g.d.strength > 0.5f ? "found" : "weak", g.d.prb, g.d.prbs, g.d.symbol, g.d.symbols, g.d.mcs, g.d.tbs,
			  s.start, near[k]);
		if (!g.d.tbs) return -ENOENT;
		g.arrived = 14;
		while (nr_run_step(&g, w->room, false) != NR_OVER) {
		}
		uint8_t block[NR_BLOCK];
		const int rounds = nr_run_block(&g, 12, block);
		if (scan_diag) P("diag   NR SIB1 PCI %d: block %d (rounds %d)\n", s.pci, rounds > 0, rounds);
		if (!rounds) continue;
		const int bytes = g.d.tbs / 8;
		if (bytes <= 0 || bytes > (int)sizeof(block)) return -ENOENT;
		const int prc = nr_sib1_parse_lenient(block, (size_t)bytes, &out->sib);
		if (scan_diag)
			P("diag   NR SIB1 PCI %d: %d bytes, parse %d, %d PLMN\n", s.pci, bytes, prc, out->sib.nplmn);
		if (prc) return -ENOENT;
		out->bytes = bytes;
		out->state = NR_SIB1_OK;
		return 0;
	}
	return -ENOENT;
}

int nr_sib1_read(const struct nr_found *f, struct nr_sib1_result *out)
{
	memset(out, 0, sizeof(*out));
	const struct nr_cell *c = &f->c;
	if (!c->mib || !nr_sib1_supported(f->u, c->scs, c->kssb, c->coreset0, c->ss0)) {
		out->state = NR_SIB1_UNSUPPORTED;
		if (scan_diag)
			P("diag   NR SIB1 PCI %d: not supported here (ssb u %d, sib1 scs %d, kssb %d, coreset0 %d, ss0 %d)\n", c->pci,
			  f->u, c->scs, c->kssb, c->coreset0, c->ss0);
		return -ENOTSUP;
	}
	struct nr_work *w = work_get();
	if (!w) {
		out->state = NR_SIB1_NOMEM;
		if (scan_diag) P("diag   NR SIB1 PCI %d: no memory for the decoder (%u bytes)\n", c->pci, (unsigned)sizeof(struct nr_work));
		return -ENOMEM;
	}
	if (scan_tune(f->khz) != 0) {
		out->state = NR_SIB1_FAILED;
		return -EIO;
	}
	const int ssb = c->ssb & 3, symbol = ssb % 2 ? 8 : 2;
	const int ssb_slot = 5 * c->half + ssb / 2;	/* 38.213 4.1, case A */
	const int body = 80 + 1096 * symbol + (symbol >= 7 ? 8 : 0);
	/* Frame sfn0's slot 0 in board cycles (same arithmetic as nr_air.c/nr_air_start()). */
	const uint64_t t0_frame = f->t_pss - (uint64_t)llroundf((float)body * cyc_sample) - (uint64_t)ssb_slot * cyc_ms;
	static const uint8_t first_slot[8] = {0, 0, 2, 2, 5, 5, 7, 7};
	const int sib1_slot = first_slot[c->ss0] + (c->ss0 % 2 ? c->ssb / 2 : c->ssb);
	const int below = c->coreset0 == 6 ? 12 : 16;
	const int tone0 = -120 - c->kssb - 12 * below;
	/* The decoded offset is relative to the LO used during nr_ssb(); after this retune use what the requested LO left:
	 * f->hz is cell minus requested frequency, the PLL leaves actual LO - requested = esp_sdr_get_lo_residual_hz(). */
	const float cfo = f->hz - (float)esp_sdr_get_lo_residual_hz();
	/* Cell milliseconds in board cycles. */
	const int32_t ppb = esp_sdr_get_freq_corr_ppb() - (int32_t)lroundf(f->hz * 1e6f / (float)f->khz);
	const uint64_t period = (uint64_t)((int64_t)(20 * cyc_ms) * (1000000000LL + ppb) / 1000000000LL);
	const uint64_t base_slot = (uint64_t)c->sfn * 10;
	const uint64_t lead_cycles = (uint64_t)llround((double)lead * cyc_sample);

	for (int look = 0; look < 2; look++) {
		const unsigned want = (unsigned)(sib1_slot + look) % 20U;
		if (sib1_slot + look > 9) break;
		const uint64_t n = (want + 20U - (unsigned)(base_slot % 20U)) % 20U;
		const uint64_t t_slot = t0_frame + (uint64_t)((int64_t)n * cyc_ms + (int64_t)n * cyc_ms * ppb / 1000000000LL);
		uint64_t due = t_slot > lead_cycles ? t_slot - lead_cycles : 0;
		while (due < sdr_cycles64() + 3U * cyc_ms) due += period;
		struct esp_sdr_rx_burst b;
		uint64_t t0 = 0;
		const int rc = scan_capture(ESP_SDR_RATE_16MSPS, due, 20, ppb, &b, &t0);
		if (scan_diag)
			P("diag   NR SIB1 PCI %d: look %d slot %d (n %llu), capture %d, %d words, behind %ld cycles\n", c->pci, look,
			  sib1_slot + look, (unsigned long long)n, rc, rc ? 0 : (int)b.count, rc ? 0L : (long)((int64_t)t0 - (int64_t)due));
		if (rc != 0) continue;
		int start = lead;
		const int64_t behind = (int64_t)t0 - (int64_t)due;
		if (behind) start -= (int)lroundf((float)behind / cyc_sample);
		if (start < 120) start = 120;
		if (start > 220) start = 220;
		const int drc = decode_slot(w, f, &b, (sib1_slot + look) % 10, cfo, f->khz, tone0, start, out);
		if (drc == 0) return 0;
		if (drc == -ENOMEM) return drc;
	}
	out->state = NR_SIB1_FAILED;
	return -ENOENT;
}
