/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* The 5G NR scan: every SSB frequency of a band (38.101-1 table 5.4.3.3-1), 8 raster groups of 1.2 MHz per tuning. 22
 * captures shifted through the SSB's 20 ms look for the PSS; each hit is captured whole and decoded (nr.c). Receive only. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_timer.h"

#include <esp_sdr/esp_sdr.h>
#include <esp_sdr/esp_sdr_rx.h>

#include "scan.h"
#include "nr_sib1_rx.h"
#include "plmn_names.h"
#include "sdr_os.h"

#define P sdr_console_printf

enum { bursts = 22, groups = 8, hits_max = 16, block_n = 1024, cyc_per_raw = 15 };
static const uint64_t cyc_ms = 240000U;
static const float pss_min = 0.1f;	/* noise: 0.7 % of the searches over it, none over 0.12 */
static const float sss_only = 0.25f;	/* a cell without MIB; false ones <= 0.1 on the PC */

/* Bands (partly) in reach: SSB subcarriers / 15 kHz, first and last GSCN, step. n1, n65 and n2 lie in n66 and n25. */
static const struct { uint8_t band, u, step; uint16_t first, last; } bands[] = {
	{3, 1, 1, 4600, 4693}, {39, 2, 1, 4712, 4789}, {25, 1, 1, 4829, 4981}, {70, 1, 1, 4993, 5044},
	{34, 2, 1, 5036, 5050}, {1, 1, 1, 5279, 5419}, {66, 1, 1, 5279, 5494}, {40, 2, 1, 5762, 5989},
	{30, 1, 1, 5879, 5893}, {41, 1, 3, 6246, 6717}, {41, 2, 3, 6252, 6714}, {38, 2, 1, 6437, 6538},
	{7, 1, 1, 6554, 6718},
};

struct hit {
	int32_t khz;
	int nid2;
	float metric, hz;
	uint64_t t;	/* the PSS's start (cycles) */
};
enum { found_max = 20 };	/* the heap has no room for more: the decoders' 27 KB must stay in one piece */
static struct nr_found g_found[found_max];
static struct nr_sib1_result g_sib1[found_max];
static int g_n;

static int32_t gscn_khz(int g)
{
	const int n = (g + 1) / 3;
	return 1200 * n + 50 * (3 + 2 * (g - 3 * n));
}

/* Into the list, best first; one entry per root, raster group and moment of the 20 ms (to 50 us). */
static int add_hit(struct hit *h, int n, struct hit x)
{
	int i = 0;
	while (i < n && !(h[i].nid2 == x.nid2 && labs(h[i].khz - x.khz) <= 300 &&
			  (x.t + 20U * cyc_ms + cyc_ms / 20U - h[i].t) % (20U * cyc_ms) < cyc_ms / 10U)) i++;
	if (i < n && h[i].metric >= x.metric) return n;
	if (i == n && n < hits_max) n++;
	else if (i == n && h[--i].metric >= x.metric) return n;
	for (; i > 0 && h[i - 1].metric < x.metric; i--) h[i] = h[i - 1];
	h[i] = x;
	return n;
}

/* The PSS on the points khz[0..n) (ascending, within +-5 MHz of the LO) in one capture. */
static int search(const struct esp_sdr_rx_burst *b, uint64_t t0, int32_t lo, const int32_t *khz, int n, int u, int shifts,
		  struct hit *hits, int nhits)
{
	float *x = scan_work[1];
	const int d = NR_DEC / u, len = (int)b->count;
	const float bin = NR_FS / block_n * (float)u;
	for (int i = 0, j; i < n; i = j) {
		for (j = i; j < n && khz[j] - khz[i] <= 200;) j++;	/* one group: one mix, up to three centres */
		const int32_t mid = khz[(i + j) / 2];
		for (int from = 0; from + 200 * d < len; from += (block_n - NR_PSS_LEN) * d) {
			const int m = nr_mix(b->words, len, from, d, (float)(mid - lo) * 1000.0f, x, block_n);
			for (int k = i; k < j; k++) {
				struct pss_hit h;
				const int center = (int)lroundf((float)(khz[k] - mid) * 1000.0f / bin);
				pss_search_at(x, m, center, 3, shifts, &h);
				for (int r = 0; r < 3; r++) {
					const struct pss_cand *c = &h.cand[r][0];
					if (c->metric > pss_min)
						nhits = add_hit(hits, nhits, (struct hit){khz[k], r, c->metric,
								c->cfo_hz * (float)u - (float)(khz[k] - mid) * 1000.0f,
								t0 + (uint64_t)(from + c->pos * d + d - 1) * cyc_per_raw});
				}
			}
		}
	}
	return nhits;
}

/* 16 MS/s folds everything 16, 32 or 48 MHz from the LO onto the SSB. At 40 MS/s those images sit at -24/-8/+8 MHz and
 * the decimation by 15 (to NR's 2.666 MS/s) nulls them; the real cell stays. One short 40 MS/s capture on the PSS. */
static bool nr_real_cell(const struct nr_found *f)
{
	static bool warned;
	for (int try = 0; try < 2; try++) {
		const uint32_t period_ms = try ? 40 : 20;	/* SSB periods 5/10/20 ms, or 40 ms */
		struct esp_sdr_rx_burst b;
		uint64_t t0;
		const int rc = scan_capture(ESP_SDR_RATE_40MSPS, f->t_pss - 150U * cyc_ms / 1000U, period_ms, f->ppb, &b, &t0);
		float m = 0;
		if (rc == 0) {
			const int n = cs_decimate_by(b.words, (int)b.count, 15, 0, scan_work[0]);
			if (n > 0) m = cs_pss_peak(scan_work[0], n, f->c.pci % 3, f->c.cfo_hz);
		}
		if (scan_diag)
			P("diag   NR PCI %d at 40 MS/s (%lu ms period): capture %d, pss %.3f\n", f->c.pci, (unsigned long)period_ms, rc, m);
		if (m >= 0.25f) return true;
		if (rc != 0) {
			if (!warned) {
				warned = true;
				P("nr: no 40 MS/s capture (%d): images 16-48 MHz away are not removed\n", rc);
			}
			return true;
		}
	}
	return false;
}

/* The whole block of a hit, up to 4 periods: into g_found unless known. */
static void decode(const struct hit *h, int band, int u)
{
	struct nr_found f = {.khz = h->khz, .band = band, .u = u};
	/* The cell's clock against this board's: a search takes seconds, 20 ppm of them are 100 us. */
	const int32_t ppb = esp_sdr_get_freq_corr_ppb() - (int32_t)lroundf(h->hz * 1e6f / (float)h->khz);
	if (scan_tune(h->khz) != 0) return;
	for (int k = 0; k < 4 && !f.c.mib; k++) {
		enum { lead = 5600 };	/* the PSS 350 us into the capture */
		struct esp_sdr_rx_burst b;
		struct nr_cell c;
		uint64_t t0;
		if (scan_capture(ESP_SDR_RATE_16MSPS, h->t - lead * cyc_per_raw, 20, ppb, &b, &t0) != 0) continue;
		if (!nr_ssb(b.words, (int)b.count, lead - NR_DEC / u, h->nid2, h->hz, u, scan_work, &c)) continue;
		if (c.mib || c.sss > f.c.sss) f.c = c, f.t_pss = t0 + (uint64_t)c.at * cyc_per_raw, f.ppb = ppb;
	}
	if (!f.c.mib && f.c.sss < sss_only) return;
	/* The PSS alone is some 100 Hz off. The SSS follows it by two symbols; each starts with phase 0 at the RF (38.211 5.4), so that
	 * their turn tells the frequency itself, modulo 7 (14) kHz. */
	const float apart = 2192.0f / (15.36e6f * (float)u);
	const float x = f.c.turn + (float)((int64_t)f.khz * 2192 % (15360 * u)) / (float)(15360 * u);
	f.c.cfo_hz += h->hz + (x - roundf(x)) / apart;
	f.hz = f.c.cfo_hz + (float)esp_sdr_get_lo_residual_hz();
	for (int i = 0; i < g_n; i++) {	/* again, or another beam: the strongest stays */
		if (g_found[i].c.pci != f.c.pci || g_found[i].u != u || labs(g_found[i].khz - f.khz) > 300) continue;
		if (g_found[i].c.signal_db < f.c.signal_db) g_found[i] = f;
		return;
	}
	if (g_n == found_max) return;
	/* The 40 MS/s check's reference is the 15 kHz PSS (NR_FS, decimated by 15 from 40 MS/s); keep 30 kHz cells as found. */
	if (u == 1 && !nr_real_cell(&f)) {
		if (scan_diag) P("diag   NR PCI %d is a 16/32/48 MHz image\n", f.c.pci);
		return;
	}
	g_found[g_n++] = f;
	P("nr: cell at %ld.%02ld MHz PCI %d%s\n", (long)(f.khz / 1000), (long)(f.khz % 1000 / 10), f.c.pci,
	  f.c.mib ? "" : " (no MIB)");
}

static void plmns_text(const struct nr_sib1 *s, char *out, size_t size)
{
	size_t at = 0;
	out[0] = 0;
	for (int i = 0; i < s->nplmn && at + 16 < size; i++)
		at += (size_t)snprintf(out + at, size - at, "%s%03d/%0*d", i ? " " : "", s->plmns[i].mcc, s->plmns[i].mnc_digits,
				       s->plmns[i].mnc);
}

static const char *sib1_operator(const struct nr_sib1 *s)
{
	for (int i = 0; i < s->nplmn; i++) {
		const char *name = plmn_operator_name(s->plmns[i].mcc, s->plmns[i].mnc, s->plmns[i].mnc_digits);
		if (name) return name;
	}
	return NULL;
}

static const char *sib1_state_name(enum nr_sib1_state s)
{
	switch (s) {
	case NR_SIB1_OK: return "ok";
	case NR_SIB1_UNSUPPORTED: return "unsupported";
	case NR_SIB1_NOMEM: return "no_memory";
	case NR_SIB1_FAILED: return "not_read";
	default: return "not_tried";
	}
}

static void print(void)
{
	P("\n    SSB MHz  band  PCI  SCS  beam  signal (dB, relative)  SNR (dB)  offset (Hz)  MIB\n");
	for (int i = 0; i < g_n; i++) {
		const struct nr_found *f = &g_found[i];
		const struct nr_cell *c = &f->c;
		const struct nr_sib1_result *r = &g_sib1[i];
		P("%7ld.%03ld  %4d %4d  %3d  %4d  %21.1f  %8.1f  %11.0f  ", (long)(f->khz / 1000), (long)(f->khz % 1000),
		  f->band, c->pci, 15 * f->u, c->mib ? c->ssb : -1, c->signal_db, c->snr_db, c->cfo_hz);
		if (c->mib) {
			P("SFN %d, SIB1 %s, k_SSB %d, CORESET0 %d, SS0 %d%s", c->sfn, c->kssb > 23 ? "none" :
			  c->scs == 30 ? "30 kHz" : "15 kHz", c->kssb, c->coreset0, c->ss0, c->barred ? ", barred" : "");
			if (r->state == NR_SIB1_OK) {
				char p[128];
				plmns_text(&r->sib, p, sizeof(p));
				P(", PLMN %s, TAC %u, NCI %llu", p, (unsigned)r->sib.tac, (unsigned long long)r->sib.nci);
				const char *op = sib1_operator(&r->sib);
				if (op) P(", operator %s", op);
				if (r->sib.reserved_other) P(", reserved for other use");
				if (r->sib.reserved) P(", reserved for operator");
			} else if (r->state == NR_SIB1_UNSUPPORTED) P(", SIB1: not supported here");
			else if (r->state == NR_SIB1_NOMEM) P(", SIB1: no memory");
			else if (r->state == NR_SIB1_FAILED) P(", SIB1: not read");
		} else {
			P("none (weak?)");
		}
		for (int j = 0; j < g_n; j++)	/* the capture at 16 MS/s folds a strong cell 48 MHz away onto a raster point */
			if (labs(g_found[j].khz - f->khz) == 48000 && g_found[j].c.pci == c->pci && g_found[j].c.signal_db > c->signal_db)
				P("; a copy of %ld MHz?", (long)(g_found[j].khz / 1000));
		P("\n");
	}
	for (int i = 0; i < g_n; i++) {	/* one JSON line per NR cell */
		const struct nr_found *f = &g_found[i];
		const struct nr_cell *c = &f->c;
		const struct nr_sib1_result *r = &g_sib1[i];
		P("JSON {\"type\":\"nr\",\"mhz\":%ld.%03ld,\"band\":%d,\"u\":%d,\"scs_khz\":%d,\"pci\":%d,\"mib\":%s",
		  (long)(f->khz / 1000), (long)(f->khz % 1000), f->band, f->u, 15 * f->u, c->pci,
		  c->mib ? "true" : "false");
		if (c->mib)
			P(",\"ssb\":%d,\"sfn\":%d,\"half\":%d,\"kssb\":%d,\"sib1_present\":%s,\"sib1_scs\":%d,\"dmrs\":%d,"
			  "\"coreset0\":%d,\"ss0\":%d,\"barred\":%s", c->ssb, c->sfn, c->half, c->kssb,
			  c->kssb <= 23 ? "true" : "false", c->scs, c->dmrs, c->coreset0, c->ss0,
			  c->barred ? "true" : "false");
		if (c->mib && r->state != NR_SIB1_NOT_TRIED)
			P(",\"sib1_state\":\"%s\"", sib1_state_name(r->state));
		if (r->state == NR_SIB1_OK) {
			char p[160] = "";
			size_t at = 0;
			for (int j = 0; j < r->sib.nplmn; j++)
				at += (size_t)snprintf(p + at, sizeof(p) - at, "%s\"%03d-%0*d\"", j ? "," : "", r->sib.plmns[j].mcc,
						       r->sib.plmns[j].mnc_digits, r->sib.plmns[j].mnc);
			P(",\"sib1_bytes\":%d,\"plmn\":[%s],\"tac\":%u,\"nci\":%llu,\"operator_reserved\":%s,\"reserved_other\":%s",
			  r->bytes, p, (unsigned)r->sib.tac, (unsigned long long)r->sib.nci, r->sib.reserved ? "true" : "false",
			  r->sib.reserved_other ? "true" : "false");
			const char *op = sib1_operator(&r->sib);
			if (op) P(",\"operator\":\"%s\"", op);
		}
		P(",\"sss\":%.3f,\"signal_db\":%.1f,\"snr_db\":%.1f,\"offset_hz\":%.0f,\"xtal_ppb\":%ld,\"hz\":%.1f}\n",
		  c->sss, c->signal_db, c->snr_db, c->cfo_hz, (long)f->ppb, f->hz);
	}
}

const struct nr_found *nr_scan_found(int *n)
{
	*n = g_n;
	return g_found;
}

const struct nr_sib1_result *nr_scan_sib1(int i)
{
	return i >= 0 && i < g_n ? &g_sib1[i] : NULL;
}

void nr_scan(int band, int32_t khz, bool xtal_known)
{
	const int64_t start = esp_timer_get_time();
	const int shifts = !xtal_known ? 6 : khz ? 1 : 0;	/* +-51, +-11.7 (two boards that warm up drift 10 apart) or +-3.9 kHz; 30 kHz subcarriers: x 2 */
	int points = 0, done = 0;
	bool stopped = false, band_known = false;
	g_n = 0;
	memset(g_sib1, 0, sizeof(g_sib1));
	if (!xtal_known) P("nr: the crystal is not measured yet: 10 x slower than after a `scan` that finds an LTE cell\n");
	if (band) {
		for (size_t i = 0; i < sizeof(bands) / sizeof(bands[0]); i++) band_known |= bands[i].band == band;
		if (!band_known) {
			P("nr: band %d is not a 5G band this radio reaches\n", band);
			return;
		}
	}
	while (sdr_console_getc() >= 0) { /* what is left of the command line */
	}
	pss_refs(true);
	for (size_t i = 0; i < sizeof(bands) / sizeof(bands[0]) && !stopped; i++) {
		const int u = bands[i].u;
		int g = bands[i].first;
		if (band ? bands[i].band != band : khz ? labs(gscn_khz(g) - khz) > 200000 : bands[i].band == 1) continue;
		if (khz && (done & u)) continue;	/* in a band above already */
		while (g <= bands[i].last && !stopped) {
			if (sdr_console_getc() >= 0) {
				P("nr: stopped (key pressed)\n");
				stopped = true;
				break;
			}
			int32_t p[3 * groups];
			int n = 0;
			for (; g <= bands[i].last && n < 3 * groups; g += bands[i].step) {
				const int32_t f = gscn_khz(g);
				if (khz && labs(f - khz) > 200) continue; /* a whole-MHz request can be up to 150 kHz from a GSCN */
				if (n && f - p[0] >= 1200 * groups - 100) break;
				p[n++] = f;
			}
			if (!n) break;
			done |= u;
			const int32_t lo = (p[0] + p[n - 1]) / 2;
			if (scan_tune(lo) != 0) continue;
			points += n;
			struct hit hits[hits_max];
			int nhits = 0;
			const uint64_t t = sdr_cycles64();
			for (int k = 0; k < bursts; k++) {
				struct esp_sdr_rx_burst b;
				uint64_t t0;
				if (scan_capture(ESP_SDR_RATE_16MSPS, t + (uint64_t)k * (cyc_ms * 94U / 100U), 20, 0, &b, &t0) != 0)
					continue;
				nhits = search(&b, t0, lo, p, n, u, shifts, hits, nhits);
			}
			for (int k = 0; k < nhits && !stopped; k++) decode(&hits[k], bands[i].band, u);
		}
	}
	/* SIB1 for the cells whose MIB fits the receive-only 48 PRB x 1 symbol, 15 kHz reader. */
	for (int i = 0; i < g_n && !stopped; i++) {
		if (!g_found[i].c.mib) continue;
		if (sdr_console_getc() >= 0) {
			P("nr: stopped (key pressed)\n");
			stopped = true;
			break;
		}
		(void)nr_sib1_read(&g_found[i], &g_sib1[i]);
	}
	print();
	P("nr: %d points, %d cells, %.0f s\n", points, g_n, (double)(esp_timer_get_time() - start) / 1e6);
	pss_refs(false);
}
