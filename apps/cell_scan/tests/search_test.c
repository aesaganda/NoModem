/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host test: PSS search, SSS identify and synthetic bursts (pss.c, sss.c, synth.c). Built with the host FFT models. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cell_search.h"

void cs_sss_values(int nid1, int nid2, int sf, int8_t d[62]);

/* Independent reference of 36.211 6.11.2, to check the generated table (sss_table.c). */
static void ref_sss(int nid1, int nid2, int sf, int8_t d[62])
{
	uint8_t xs[31] = {0, 0, 0, 0, 1}, xc[31] = {0, 0, 0, 0, 1}, xz[31] = {0, 0, 0, 0, 1};
	for (int i = 0; i < 26; i++) {
		xs[i + 5] = (uint8_t)((xs[i + 2] + xs[i]) & 1);
		xc[i + 5] = (uint8_t)((xc[i + 3] + xc[i]) & 1);
		xz[i + 5] = (uint8_t)((xz[i + 4] + xz[i + 2] + xz[i + 1] + xz[i]) & 1);
	}
	int8_t s[31], c[31], z[31];
	for (int i = 0; i < 31; i++) s[i] = (int8_t)(1 - 2 * xs[i]), c[i] = (int8_t)(1 - 2 * xc[i]), z[i] = (int8_t)(1 - 2 * xz[i]);
	const int q1 = nid1 / 30, q = (nid1 + q1 * (q1 + 1) / 2) / 30, m = nid1 + q * (q + 1) / 2;
	const int m0 = m % 31, m1 = (m0 + m / 31 + 1) % 31;
	for (int n = 0; n < 31; n++) {
		const int s0 = s[(n + m0) % 31], s1 = s[(n + m1) % 31];
		const int c0 = c[(n + nid2) % 31], c1 = c[(n + nid2 + 3) % 31];
		const int z0 = z[(n + m0 % 8) % 31], z1 = z[(n + m1 % 8) % 31];
		d[2 * n] = (int8_t)((sf ? s1 : s0) * c0);
		d[2 * n + 1] = (int8_t)(sf ? s0 * c1 * z1 : s1 * c1 * z0);
	}
}

static void test_sss_table(void)
{
	int bad = 0;
	for (int nid2 = 0; nid2 < 3; nid2++)
		for (int nid1 = 0; nid1 < 168; nid1++)
			for (int sf = 0; sf < 2; sf++) {
				int8_t a[62], b[62];
				cs_sss_values(nid1, nid2, sf, a);
				ref_sss(nid1, nid2, sf, b);
				for (int k = 0; k < 62; k++) bad += a[k] != b[k];
			}
	assert(bad == 0);
}

struct ctx {
	uint32_t *w;
	float *work, *p, *x0, *x1;
};

static void setup(struct ctx *c)
{
	enum { n = 16380 };
	c->w = aligned_alloc(16, sizeof(uint32_t) * n);
	c->work = aligned_alloc(16, sizeof(float) * CS_PSS_FLOATS);
	c->p = aligned_alloc(16, sizeof(float) * CS_PSS_REFS);
	c->x0 = aligned_alloc(16, sizeof(float) * 4 * 1024);
	c->x1 = c->x0 + 2048;
	assert(c->w && c->work && c->p && c->x0);
	pss_init((int16_t *)c->p, c->work);
}

static void free_ctx(struct ctx *c)
{
	free(c->w), free(c->work), free(c->p), free(c->x0);
}

static void test_cell(struct ctx *c, int pci, int sf, float cfo, float snr_db, uint32_t seed)
{
	enum { n = 16380 };
	const int at = 2000 + (int)(seed % 13000);
	const float amp = 150.0f, noise = amp / sqrtf(2.0f) * powf(10.0f, -snr_db / 20.0f);
	cs_synth_words(c->w, n, at, pci, sf, cfo, amp, noise, &seed);
	const int n0 = cs_decimate(c->w, n, 0, c->x0);
	struct pss_hit h;
	pss_search(c->x0, n0, CS_SHIFTS_WIDE, &h);
	assert(h.cand[h.best][0].metric > 0);
	const int n1 = cs_decimate(c->w, n, CS_DEC / 2, c->x1);
	struct cs_ident id;
	const int ok = cs_identify(c->x0, n0, c->x1, n1, h.cand[h.best], &id);
	assert(ok != 0);
	assert(id.pci == pci);
	assert(id.sss.sf == sf);
	assert(id.sss.layout == CS_FDD_NORMAL);
	assert(fabsf(id.pss.cfo_hz - cfo) < 1500.0f);
}

static void test_noise(struct ctx *c)
{
	enum { n = 16380 };
	uint32_t seed = 99;
	int phantoms = 0;
	for (int i = 0; i < 20; i++) {
		cs_synth_words(c->w, n, 0, 0, 0, 0, 0, 80.0f, &seed);
		const int n0 = cs_decimate(c->w, n, 0, c->x0), n1 = cs_decimate(c->w, n, CS_DEC / 2, c->x1);
		struct pss_hit h;
		pss_search(c->x0, n0, CS_SHIFTS_WIDE, &h);
		struct cs_ident id;
		phantoms += cs_identify(c->x0, n0, c->x1, n1, h.cand[h.best], &id) != 0;
	}
	assert(phantoms == 0);
}

int main(void)
{
	test_sss_table();
	struct ctx c;
	setup(&c);
	static const int pcis[] = {0, 1, 2, 37, 251, 502, 503};
	static const float cfos[] = {-45000, -12300, 0, 17400, 45000};
	for (int i = 0; i < (int)(sizeof(pcis) / sizeof(pcis[0])); i++) {
		const uint32_t seed = 1000U + (uint32_t)i * 77U;
		test_cell(&c, pcis[i], i % 2 ? 5 : 0, cfos[i % 5], 10.0f, seed);
	}
	/* Lower SNR: a few fixed cases at -3 dB. */
	test_cell(&c, 12, 0, 0, -3.0f, 7);
	test_cell(&c, 300, 5, 17400, -3.0f, 8);
	test_noise(&c);
	free_ctx(&c);
	puts("search passed");
	return 0;
}
