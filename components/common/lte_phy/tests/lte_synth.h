/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host-only synthetic LTE FDD downlink cell for tests: a subframe 5 with PCFICH (CFI), a common-space DCI 1A
 * for SI-RNTI in 4 CCEs, and its QPSK PDSCH (CRC24A), for any width 6..100 PRB and 1, 2 or 4 ports, normal CP.
 * The transmitted grid is made per 36.211/36.212 independently of the decoder's equalizers; the REG order of
 * PDCCH comes from lte_regs_make() (which cell_regs_extra.c checks).
 * Included by lte20_host.c (40 MS/s capture) and dl_rar_1p_host.c (16 MS/s capture). */
#ifndef LTE_SYNTH_H_
#define LTE_SYNTH_H_

#include <complex.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "esp_sdr/dl_decode.h"
#include "srsran.h"

#define SYNTH_MAX_NSC 1200
#define SYNTH_PI 3.14159265358979323846
#define SYNTH_MAX_BITS 32000

static float complex synth_grid[14][SYNTH_MAX_NSC];
static int synth_pci, synth_nprb, synth_ports, synth_cfi, synth_phich_res, synth_sf, synth_span, synth_nsc;
static int synth_alloc_start, synth_alloc_nprb;
static uint16_t synth_pdcch_regs[3][1000], synth_phich_regs[50][3], synth_pcfich_regs[4];
static struct lte_regs synth_regs;
static uint8_t synth_payload[7]; /* TBS 56 bits at I_TBS 1, N_PRB^1A 2 */
static int synth_itbs = 1;
static int synth_tpc_lsb; /* N_PRB^1A column: 0 -> 2, 1 -> 3 */

static inline float complex synth_qpsk(int b0, int b1)
{
	const float a = 0.70710678118654752440f;

	return (float complex)((b0 ? -a : a) + (b1 ? -a : a) * I);
}

static inline void synth_put(int l, int k, float complex v)
{
	if (l >= 0 && l < 14 && k >= 0 && k < synth_nsc) synth_grid[l][k] += v;
}

/* One pair of REs: 1 port carries d0 on a and d1 on b; 2 or 4 ports SFBC (sum of the two ports' signals, the same
 * channel on both ports in this test). */
static inline void synth_put_pair(int l, int ka, int kb, float complex d0, float complex d1)
{
	if (synth_ports == 1) {
		synth_put(l, ka, d0);
		synth_put(l, kb, d1);
	} else {
		synth_put(l, ka, d0 - conjf(d1));
		synth_put(l, kb, d1 + conjf(d0));
	}
}

static float complex synth_channel(int k)
{
	/* Slow amplitude ripple and phase ramp over the band (smooth across the 6-subcarrier pilot spacing). */
	const float amp = 0.8f * (1.0f + 0.12f * cosf(2.0f * (float)SYNTH_PI * (float)k / (float)synth_nsc));
	const float ph = 0.0004f * (float)k + 0.3f;

	return (float complex)(amp * cosf(ph) + amp * sinf(ph) * I);
}

static void synth_crs_port(int l, int port)
{
	const int ns = 2 * synth_sf + (l >= 7 ? 1 : 0), slot_sym = l % 7;
	const int ncr = 2 * synth_nprb, skip = 2 * (110 - synth_nprb);
	unsigned v;

	if (port < 2) {
		v = ((port == 0) == (slot_sym == 0)) ? 0U : 3U;
	} else {
		v = (3U * (unsigned)(port - 2) + 3U * (unsigned)(ns % 2)) % 6U;
	}
	const int k0 = (int)((v + (unsigned)(synth_pci % 6)) % 6U);
	float seq[2 * 110 + 2 * 100 + 8];
	srsran_sequence_state_t st;

	srsran_sequence_state_init(&st, 1024U * (7U * ((unsigned)ns + 1U) + (unsigned)slot_sym + 1U) *
						    (2U * (unsigned)synth_pci + 1U) +
					   2U * (unsigned)synth_pci + 1U);
	srsran_sequence_state_gen_f(&st, 0.7071067811865476f, seq, skip + 2 * ncr);
	for (int m = 0; m < ncr; m++) {
		synth_put(l, 6 * m + k0, (float complex)(seq[skip + 2 * m] + seq[skip + 2 * m + 1] * I));
	}
}

static void synth_crs(void)
{
	for (int l = 0; l < 14; l++) {
		const int slot_sym = l % 7;

		if (slot_sym == 0 || slot_sym == 4) {
			for (int port = 0; port < (synth_ports == 1 ? 1 : 2); port++) synth_crs_port(l, port);
		}
		if (synth_ports == 4 && slot_sym == 1 && (l == 1 || l == 8)) {
			synth_crs_port(l, 2);
			synth_crs_port(l, 3);
		}
	}
}

static void synth_pcfich(void)
{
	static const uint8_t pat[3][3] = {{0, 1, 1}, {1, 0, 1}, {1, 1, 0}};
	uint8_t bits[32];
	float c[32];
	srsran_sequence_state_t st;

	srsran_sequence_state_init(&st, (uint32_t)(synth_sf + 1) * (2U * (uint32_t)synth_pci + 1U) * 512U +
					   (uint32_t)synth_pci);
	srsran_sequence_state_gen_f(&st, 1.0f, c, 32);
	for (int i = 0; i < 32; i++) bits[i] = (uint8_t)(pat[synth_cfi - 1][i % 3] ^ (c[i] < 0.0f));
	for (int r = 0; r < 4; r++) {
		const int k0 = synth_regs.pcfich[r] % synth_nsc;
		int ks[4], n = 0;

		for (int j = 0; j < 6; j++) {
			const int k = k0 + j;

			if (k % 3 != synth_pci % 3) ks[n++] = k;
		}
		for (int p = 0; p < 2; p++) {
			const int b = 8 * r + 4 * p;

			synth_put_pair(0, ks[2 * p], ks[2 * p + 1], synth_qpsk(bits[b], bits[b + 1]),
				       synth_qpsk(bits[b + 2], bits[b + 3]));
		}
	}
}

static unsigned synth_crc16(const uint8_t *bits, int n)
{
	unsigned crc = 0;

	for (int i = 0; i < n; i++) {
		const unsigned fb = ((crc >> 15) & 1U) ^ bits[i];

		crc = ((crc << 1) & 0xffffU) ^ (fb ? 0x1021U : 0U);
	}
	return crc;
}

static unsigned synth_parity7(unsigned v)
{
	v &= 0x7fU;
	v ^= v >> 4;
	v ^= v >> 2;
	v ^= v >> 1;
	return v & 1U;
}

static void synth_conv_tb(const uint8_t *in, int n, uint8_t *c)
{
	unsigned state = 0;

	for (int i = n - 6; i < n; i++) state = (state >> 1) | ((unsigned)in[i] << 5);
	for (int i = 0; i < n; i++) {
		const unsigned reg = ((unsigned)in[i] << 6) | state;

		c[3 * i] = (uint8_t)synth_parity7(reg & 0133U);
		c[3 * i + 1] = (uint8_t)synth_parity7(reg & 0171U);
		c[3 * i + 2] = (uint8_t)synth_parity7(reg & 0165U);
		state = (state >> 1) | ((unsigned)in[i] << 5);
	}
}

static int synth_riv(int n, int rb_start, int len)
{
	if (len < 1 || rb_start < 0 || rb_start + len > n) return -1;
	return len - 1 <= n / 2 ? n * (len - 1) + rb_start : n * (n - len + 1) + (n - 1 - rb_start);
}

static void synth_dci_pdcch(void)
{
	static const uint8_t perm[32] = {1, 17, 9, 25, 5, 21, 13, 29, 3, 19, 11, 27, 7, 23, 15, 31,
					 0, 16, 8, 24, 4, 20, 12, 28, 2, 18, 10, 26, 6, 22, 14, 30};
	const int riv_bits = ({ unsigned v = (unsigned)synth_nprb * (unsigned)(synth_nprb + 1) / 2U; int b = 0;
			       while ((1U << b) < v) b++; b; });
	int payload = 15 + riv_bits;

	if (payload == 12 || payload == 14 || payload == 16 || payload == 20 || payload == 24 || payload == 26 ||
	    payload == 32 || payload == 40 || payload == 44 || payload == 56)
		payload++;
	uint8_t dci[64] = {0}, coded[3 * 64], order[3 * 64], tx[8 * 9 * 8];
	const int riv = synth_riv(synth_nprb, synth_alloc_start, synth_alloc_nprb);
	const int nbits = payload + 16, coded_bits = 3 * nbits, agg = 4, e = agg * 72;
	const int rows = (nbits + 31) / 32, dummy = rows * 32 - nbits;
	int used = 0;

	dci[0] = 1; /* format 1A */
	dci[1] = 0; /* localized */
	for (int i = 0; i < riv_bits; i++) dci[2 + i] = (uint8_t)(((unsigned)riv >> (riv_bits - 1 - i)) & 1U);
	for (int i = 0; i < 5; i++) dci[2 + riv_bits + i] = (uint8_t)(((unsigned)synth_itbs >> (4 - i)) & 1U);
	/* HARQ (3), NDI, RV (2): 0. TPC (2): LSB selects N_PRB^1A = 2 or 3 (36.212 5.3.3.1.3). */
	dci[14 + riv_bits] = (uint8_t)synth_tpc_lsb;
	{
		const unsigned crc = synth_crc16(dci, payload) ^ 0xffffU; /* SI-RNTI */

		for (int i = 0; i < 16; i++) dci[payload + i] = (uint8_t)((crc >> (15 - i)) & 1U);
	}
	synth_conv_tb(dci, nbits, coded);
	for (int s = 0; s < 3; s++) {
		for (int col = 0; col < 32; col++) {
			for (int row = 0; row < rows; row++) {
				const int at = row * 32 + perm[col] - dummy;

				if (at >= 0) order[used++] = (uint8_t)(3 * at + s);
			}
		}
	}
	if (used != coded_bits) abort();
	for (int i = 0; i < e; i++) tx[i] = coded[order[i % coded_bits]];
	{
		float scr[8 * 9 * 8];
		srsran_sequence_state_t st;

		srsran_sequence_state_init(&st, (uint32_t)synth_sf * 512U + (uint32_t)synth_pci);
		srsran_sequence_state_gen_f(&st, 1.0f, scr, (uint32_t)e);
		for (int i = 0; i < e; i++) tx[i] ^= (uint8_t)(scr[i] < 0.0f);
	}
	/* The REGs of CCE 0..3: lte_regs_make's PDCCH order, 8 bits per REG. */
	const uint16_t *regs = synth_regs.pdcch[synth_cfi - 1];

	for (int j = 0; j < e / 8; j++) {
		const int reg = regs[j], l = reg / synth_nsc, k0 = reg % synth_nsc;
		int ks[4], n = 0;

		if (l == 0 || (synth_ports == 4 && l == 1)) {
			for (int t = 0; t < 6; t++) {
				const int k = k0 + t;

				if (k % 3 != synth_pci % 3) ks[n++] = k;
			}
		} else {
			for (int t = 0; t < 4; t++) ks[n++] = k0 + t;
		}
		if (n != 4) abort();
		for (int p = 0; p < 2; p++) {
			const int b = 8 * j + 4 * p;

			synth_put_pair(l, ks[2 * p], ks[2 * p + 1], synth_qpsk(tx[b], tx[b + 1]),
				       synth_qpsk(tx[b + 2], tx[b + 3]));
		}
	}
}

static void synth_crc24a(uint8_t *bits, int n)
{
	unsigned crc = 0;

	for (int i = 0; i < n; i++) {
		const unsigned fb = ((crc >> 23) & 1U) ^ bits[i];

		crc = (crc << 1) & 0xffffffU;
		if (fb) crc ^= 0x864cfbU;
	}
	for (int i = 0; i < 24; i++) bits[n + i] = (uint8_t)((crc >> (23 - i)) & 1U);
}

extern const uint32_t f1_list[], f2_list[];

static void synth_turbo_encode(const uint8_t *in, int K, uint8_t *out)
{
	const int index = srsran_cbsegm_cbindex((uint32_t)K);
	const int F1 = (int)f1_list[index], F2 = (int)f2_list[index];
	int pi = 0, step = (F1 + F2) % K, k = 0;
	uint8_t r1_0 = 0, r1_1 = 0, r1_2 = 0, r2_0 = 0, r2_1 = 0, r2_2 = 0;

	for (int i = 0; i < K; i++) {
		uint8_t bit = in[i];
		uint8_t fb;

		out[k++] = bit;
		fb = bit ^ (r1_2 ^ r1_1);
		out[k++] = r1_2 ^ (r1_0 ^ fb);
		r1_2 = r1_1, r1_1 = r1_0, r1_0 = fb;
		bit = in[pi];
		pi = (pi + step) % K;
		step = (step + 2 * F2) % K;
		fb = bit ^ (r2_2 ^ r2_1);
		out[k++] = r2_2 ^ (r2_0 ^ fb);
		r2_2 = r2_1, r2_1 = r2_0, r2_0 = fb;
	}
	for (int j = 0; j < 3; j++) {
		const uint8_t bit = r1_2 ^ r1_1;
		const uint8_t fb = bit ^ (r1_2 ^ r1_1);

		out[k++] = bit;
		out[k++] = r1_2 ^ (r1_0 ^ fb);
		r1_2 = r1_1, r1_1 = r1_0, r1_0 = fb;
	}
	for (int j = 0; j < 3; j++) {
		const uint8_t bit = r2_2 ^ r2_1;
		const uint8_t fb = bit ^ (r2_2 ^ r2_1);

		out[k++] = bit;
		out[k++] = r2_2 ^ (r2_0 ^ fb);
		r2_2 = r2_1, r2_1 = r2_0, r2_0 = fb;
	}
}

static void synth_scramble_bits(uint8_t *bits, int n, uint32_t c_init)
{
	float c[128];
	srsran_sequence_state_t st;

	srsran_sequence_state_init(&st, c_init);
	for (int i = 0; i < n; i += 128) {
		const int m = n - i < 128 ? n - i : 128;

		srsran_sequence_state_gen_f(&st, 1.0f, c, (uint32_t)m);
		for (int j = 0; j < m; j++) bits[i + j] ^= (uint8_t)(c[j] < 0.0f);
	}
}

/* Data REs of PRB p in symbol l, in increasing k: the 12-bit mask (bit k). */
static unsigned synth_pdsch_mask(int l, int p)
{
	unsigned mask = 0xfffU;
	const int kbase = p * 12;

	for (int k = 0; k < 12; k++) {
		const int kabs = kbase + k;
		const bool centre = (l == 5 || l == 6) && kabs >= synth_nsc / 2 - 36 && kabs < synth_nsc / 2 + 36;

		if (centre) {
			mask &= ~(1U << k);
			continue;
		}
		if (synth_ports == 1) {
			if (l == 0 || l == 4 || l == 7 || l == 11) {
				const int comb = (synth_pci % 6 + ((l % 7) == 4 ? 3 : 0)) % 6;

				if (k % 6 == comb) mask &= ~(1U << k);
			}
		} else {
			const bool crs = l == 0 || l == 4 || l == 7 || l == 11 || (synth_ports == 4 && (l == 1 || l == 8));

			if (crs && k % 3 == synth_pci % 3) mask &= ~(1U << k);
		}
	}
	return mask;
}

static void synth_pdsch(void)
{
	static uint8_t tb[256], cw[1024], wbuf[4096], bits[SYNTH_MAX_BITS];
	const int tbs = 56, K = tbs + 24; /* I_TBS 1, N_PRB^1A 2 */

	memset(tb, 0, sizeof(tb));
	for (int i = 0; i < tbs; i++) tb[i] = (uint8_t)(synth_payload[i / 8] >> (7 - (i % 8)) & 1U);
	synth_crc24a(tb, tbs);
	synth_turbo_encode(tb, K, cw);
	int E = 0;

	for (int l = synth_span; l < 14; l++) {
		for (int p = synth_alloc_start; p < synth_alloc_start + synth_alloc_nprb; p++) {
			E += 2 * __builtin_popcount(synth_pdsch_mask(l, p));
		}
	}
	if (srsran_rm_turbo_tx(wbuf, sizeof(wbuf), cw, (uint32_t)(3 * K + 12), bits, (uint32_t)E, 0) != 0) abort();
	synth_scramble_bits(bits, E, 0xffffU * 16384U + (uint32_t)synth_sf * 512U + (uint32_t)synth_pci);
	int bit = 0;

	for (int l = synth_span; l < 14; l++) {
		for (int p = synth_alloc_start; p < synth_alloc_start + synth_alloc_nprb; p++) {
			const unsigned mask = synth_pdsch_mask(l, p);
			int ks[12], n = 0;

			for (int k = 0; k < 12; k++) {
				if (mask & (1U << k)) ks[n++] = p * 12 + k;
			}
			if (n % 2 != 0) abort();
			for (int i = 0; i < n; i += 2) {
				if (bit + 4 > E) abort();
				synth_put_pair(l, ks[i], ks[i + 1], synth_qpsk(bits[bit], bits[bit + 1]),
					       synth_qpsk(bits[bit + 2], bits[bit + 3]));
				bit += 4;
			}
		}
	}
	if (bit != E) abort();
}

/* Build the whole subframe-5 grid (FDD). Returns E (the PDSCH coded bits). */
static void synth_build(int pci, int nprb, int ports, int cfi, int phich_res, int sf, int alloc_start,
			int alloc_nprb)
{
	synth_pci = pci;
	synth_nprb = nprb;
	synth_ports = ports;
	synth_cfi = cfi;
	synth_phich_res = phich_res;
	synth_sf = sf;
	synth_nsc = 12 * nprb;
	synth_span = cfi + (nprb <= 10 ? 1 : 0);
	synth_alloc_start = alloc_start;
	synth_alloc_nprb = alloc_nprb;
	memset(synth_grid, 0, sizeof(synth_grid));
	memset(&synth_regs, 0, sizeof(synth_regs));
	synth_regs.phich = synth_phich_regs;
	synth_regs.pdcch[0] = synth_pdcch_regs[0];
	synth_regs.pdcch[1] = synth_pdcch_regs[1];
	synth_regs.pdcch[2] = synth_pdcch_regs[2];
	synth_regs.cap = 1000;
	synth_regs.ports = (uint8_t)ports;
	if (lte_regs_make(pci, nprb, phich_res, false, &synth_regs) != 0) abort();
	for (int i = 0; i < 4; i++) synth_pcfich_regs[i] = synth_regs.pcfich[i];
	synth_crs();
	synth_pcfich();
	synth_dci_pdcch();
	synth_pdsch();
	for (int l = 0; l < 14; l++) {
		for (int k = 0; k < synth_nsc; k++) synth_grid[l][k] *= synth_channel(k);
	}
}

/* Synthesize the subframe into 10-bit receive words at fs (40 MS/s for lte20, 16 MS/s for dl_rar). off[l] is the
 * useful-part start of symbol l in samples at fs_dec (30.72 or 15.36 MS/s), cp[l] its cyclic prefix, nfft the
 * FFT size; the subframe starts at capture sample S0. */
static void synth_time(int ncap, uint32_t *words, double fs, double fs_dec, int S0, const int *off, const int *cp,
		       int nfft)
{
	static float complex x[50000];

	if (ncap > (int)(sizeof(x) / sizeof(x[0]))) abort();
	memset(x, 0, sizeof(float complex) * (size_t)ncap);
	for (int l = 0; l < 14; l++) {
		const double t0 = (double)(off[l] - cp[l]) * fs / fs_dec; /* sample offset from S0, CP start */
		const double t1 = (double)(off[l] + nfft) * fs / fs_dec;
		const int n0 = (int)ceil((double)S0 + t0 - 1e-7), n1 = (int)ceil((double)S0 + t1 - 1e-7);

		for (int i = 0; i < synth_nsc; i++) {
			const float complex X = synth_grid[l][i];

			if (X == 0.0f) continue;
			const int fidx = i - synth_nsc / 2 + (i >= synth_nsc / 2 ? 1 : 0);
			const double f = (double)fidx * 15000.0;
			const double u0 = (double)((n0 - S0) / fs) - (double)off[l] / fs_dec;
			const float complex w = cexpf((float)(2.0 * SYNTH_PI * f / fs) * I);
			float complex p = cexpf((float)(2.0 * SYNTH_PI * f * u0) * I);

			for (int n = n0; n < n1; n++) {
				if (n >= 0 && n < ncap) x[n] += X * p;
				p *= w;
			}
		}
	}
	/* Scale to a healthy ADC level (rms of a component a little over 100 counts, peaks inside +-511). */
	const float amp = 160.0f / sqrtf(0.5f * (float)synth_nsc);

	for (int n = 0; n < ncap; n++) {
		float re = crealf(x[n]) * amp, im = cimagf(x[n]) * amp;

		if (re > 511.0f) re = 511.0f;
		if (re < -512.0f) re = -512.0f;
		if (im > 511.0f) im = 511.0f;
		if (im < -512.0f) im = -512.0f;
		const uint32_t qi = (uint32_t)((int32_t)lroundf(im) & 0x3ff);
		const uint32_t ii = (uint32_t)((int32_t)lroundf(re) & 0x3ff);

		words[n] = (ii << 10) | qi;
	}
}

#endif /* LTE_SYNTH_H_ */
