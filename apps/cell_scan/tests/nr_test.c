/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host tests: NR sequences/mix (nr.c), PLMN lookup, and SIB1 parsing (nr_l3/nr_rrc.c) with the scanner's extensions. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "cell_search.h"
#include "nr_sib1.h"
#include "nr_sib1_rx.h"
#include "plmn_names.h"

static void unhex(const char *s, uint8_t *out, size_t *len)
{
	size_t n = 0;
	for (; s[0] && s[1]; s += 2) {
		unsigned v = 0;
		assert(sscanf(s, "%2x", &v) == 1);
		out[n++] = (uint8_t)v;
	}
	*len = n;
}

/* Bit writer for the handcrafted SIB1s (only what this test builds). */
struct bw {
	uint8_t bits[1024];
	int n;
};
static void w(struct bw *b, uint64_t v, int n)
{
	for (int i = n - 1; i >= 0; i--) {
		assert(b->n < (int)sizeof(b->bits));
		b->bits[b->n++] = (uint8_t)(v >> i & 1U);
	}
}
static void w_copy(struct bw *b, const uint8_t *bytes, int from_bit, int to_bit)
{
	for (int i = from_bit; i < to_bit; i++) {
		assert(b->n < (int)sizeof(b->bits));
		b->bits[b->n++] = (uint8_t)(bytes[i / 8] >> (7 - i % 8) & 1U);
	}
}
static int bw_bytes(const struct bw *b, uint8_t *out, size_t cap)
{
	const int bytes = (b->n + 7) / 8;
	assert(bytes <= (int)cap);
	memset(out, 0, (size_t)bytes);
	for (int i = 0; i < b->n; i++) out[i / 8] |= (uint8_t)(b->bits[i] << (7 - i % 8));
	return bytes;
}

struct test_plmn {
	int mcc, mnc, digits;
};

static void plmn_info(struct bw *b, const struct test_plmn *p, int n, uint32_t tac, uint64_t nci, bool not_reserved)
{
	w(b, 0, 1);		/* extension bit */
	w(b, 1, 1);		/* trackingAreaCode present */
	w(b, 0, 1);		/* ranac absent */
	w(b, (uint64_t)(n - 1), 4);	/* plmn-IdentityList count */
	for (int i = 0; i < n; i++) {
		w(b, 1, 1);	/* MCC present */
		w(b, (uint64_t)(p[i].mcc / 100 % 10), 4);
		w(b, (uint64_t)(p[i].mcc / 10 % 10), 4);
		w(b, (uint64_t)(p[i].mcc % 10), 4);
		w(b, (uint64_t)(p[i].digits == 3), 1);
		if (p[i].digits == 3) w(b, (uint64_t)(p[i].mnc / 100 % 10), 4);
		w(b, (uint64_t)(p[i].mnc / 10 % 10), 4);
		w(b, (uint64_t)(p[i].mnc % 10), 4);
	}
	w(b, tac, 24);
	w(b, nci, 36);
	w(b, not_reserved ? 1 : 0, 1);
}

int main(void)
{
	int8_t x[127];
	nr_mseq(x, 4, 0x76);
	for (int i = 0; i < 127; i++) assert(x[i] == 1 || x[i] == -1);
	for (int nid2 = 0; nid2 < 3; nid2++)
		for (int n = 0; n < 127; n++) {
			const int v = nr_pss_value(nid2, n);
			assert(v == 1 || v == -1);
			assert(v == x[(n + 43 * nid2) % 127]);
		}

	/* nr_mix: a raw complex tone at +100 kHz, shifted by hz: output phase step should match (f-hz)*d/Fs. */
	enum { N = 1200, D = 6 };
	uint32_t wv[1200];
	float out[2 * 300];
	const double f = 100e3, two_pi = 6.283185307179586;
	for (int k = 0; k < N; k++) {
		double ph = two_pi * f * k / 16e6;
		int qi = (int)lround(300 * cos(ph)), qq = (int)lround(300 * sin(ph));
		wv[k] = ((uint32_t)(qi & 0x3ff) << 10) | (uint32_t)(qq & 0x3ff);
	}
	int m = nr_mix(wv, N, 0, D, 0.0f, out, 300);
	assert(m > 100);
	double sr = 0, si = 0;
	int cnt = 0;
	for (int k = 1; k < m; k++) {
		double ph = two_pi * f * (k * D) / 16e6;
		sr += out[2 * k] * cos(ph) + out[2 * k + 1] * sin(ph);
		si += out[2 * k + 1] * cos(ph) - out[2 * k] * sin(ph);
		cnt++;
	}
	double mag = sqrt(sr * sr + si * si) / cnt;
	printf("nr_mix tone mag %.1f\n", mag);
	assert(mag > 50.0);

	/* Built-in PLMN lookup: operator names and unknown / digit-length fallbacks. */
	assert(!strcmp(plmn_operator_name(286, 1, 2), "Turkcell"));
	assert(!strcmp(plmn_operator_name(286, 2, 2), "Vodafone TR"));
	assert(!strcmp(plmn_operator_name(286, 3, 2), "Türk Telekom"));
	assert(!strcmp(plmn_operator_name(234, 15, 2), "Vodafone UK"));
	assert(!strcmp(plmn_operator_name(234, 30, 2), "EE"));
	assert(!strcmp(plmn_operator_name(262, 1, 2), "Telekom"));
	assert(!strcmp(plmn_operator_name(310, 260, 3), "T-Mobile US"));
	assert(!strcmp(plmn_operator_name(460, 0, 2), "China Mobile"));
	assert(plmn_operator_name(999, 99, 2) == NULL);
	assert(plmn_operator_name(286, 1, 3) == NULL);	/* 286-001 is not the table's 286-01 */
	assert(plmn_operator_name(286, 100, 2) == NULL);	/* invalid for 2 digits */
	assert(!strcmp(plmn_country_name(286), "Turkey"));
	assert(plmn_country_name(999) == NULL);

	/* The supported MIB/reader configuration helper. */
	assert(nr_sib1_supported(1, 15, 0, 6, 6));
	assert(nr_sib1_supported(1, 15, 23, 7, 7));
	assert(!nr_sib1_supported(1, 15, 24, 6, 6));
	assert(!nr_sib1_supported(1, 30, 0, 6, 6));
	assert(!nr_sib1_supported(1, 15, 0, 8, 6));
	assert(!nr_sib1_supported(1, 15, 0, 6, 8));
	assert(!nr_sib1_supported(2, 15, 0, 6, 6));

	/* Existing golden SIB1s from tower/nr/nr_gnb_sib1.c: 001-01 (2-digit MNC) and 999-070 (3-digit). Both carry TAC 1,
	 * cellIdentity 1 and cellReservedForOperatorUse = reserved (0). */
	static const char hex_00101[] =
		"64802c0208008040000040000000048080000f0000033636c915db31b82010000088400020d11a8b0109c20005efc80000033a1c6d922c0100098cccc0d871004e9106e28dc61b8e37206ebf57066e804c96dcc5";
	static const char hex_999070[] =
		"64802c020cccc1c00000040000000048080000f0000033636c915db31b82010000088400020d11a8b0109c20005efc80000033a1c6d922c0100098cccc0d871004e9106e28dc61b8e37206ebf57066e804c96dcc50";
	static uint8_t g1[128], g2[128];
	size_t g1len = 0, g2len = 0;
	unhex(hex_00101, g1, &g1len);
	unhex(hex_999070, g2, &g2len);
	assert(g1len == 84 && g2len == 85);
	struct nr_sib1 s;
	assert(nr_sib1_parse(g1, g1len, &s) == 0);
	assert(s.mcc == 1 && s.mnc == 1 && s.mnc_digits == 2);
	assert(s.nplmn == 1 && s.plmns[0].mcc == 1 && s.plmns[0].mnc == 1 && s.plmns[0].mnc_digits == 2);
	assert(s.networks == 1 && s.tac == 1);
	assert(s.nci_valid && s.nci == 1);
	assert(s.reserved && !s.reserved_other);
	assert(s.down.prbs == 52);

	assert(nr_sib1_parse(g2, g2len, &s) == 0);
	assert(s.mcc == 999 && s.mnc == 70 && s.mnc_digits == 3);
	assert(s.nplmn == 1 && s.plmns[0].mcc == 999 && s.plmns[0].mnc == 70 && s.plmns[0].mnc_digits == 3);
	assert(s.tac == 1 && s.nci_valid && s.nci == 1 && s.reserved && !s.reserved_other);

	/* Handcrafted SIB1: two PLMN-IdentityInfo entries, three PLMNs, cellReservedForOtherUse present, 36-bit NCI using
	 * the top bits, different TAC/reserved values; reuses the golden suffix from bit 119 (after cellAccessRelatedInfo). */
	static const struct test_plmn p1[] = {{286, 1, 2}, {286, 2, 2}}, p2[] = {{286, 3, 2}};
	struct bw b = {0};
	w_copy(&b, g1, 0, 23);		/* c1, cellSelectionInfo, connEstFailureControl up to cellAccessRelatedInfo */
	w(&b, 0, 1);			/* cellAccessRelatedInfo extension */
	w(&b, 1, 1);			/* cellReservedForOtherUse present (ENUMERATED {true}: 0 value bits) */
	w(&b, 1, 4);			/* two PLMN-IdentityInfo entries */
	plmn_info(&b, p1, 2, 0x123456, 0x123456789ULL, false);	/* reserved for operator use */
	plmn_info(&b, p2, 1, 0x654321, 0x987654321ULL, true);	/* not reserved */
	w_copy(&b, g1, 119, (int)g1len * 8);	/* servingCellConfigCommon and the rest */
	uint8_t multi[256];
	const int mlen = bw_bytes(&b, multi, sizeof(multi));
	assert(nr_sib1_parse_lenient(multi, (size_t)mlen, &s) == 0);
	assert(nr_sib1_parse(multi, (size_t)mlen, &s) == 0);	/* no unsupported phone field is set in it */
	assert(s.nplmn == 3 && s.networks == 3);
	assert(s.plmns[0].mcc == 286 && s.plmns[0].mnc == 1 && s.plmns[0].mnc_digits == 2);
	assert(s.plmns[1].mcc == 286 && s.plmns[1].mnc == 2 && s.plmns[1].mnc_digits == 2);
	assert(s.plmns[2].mcc == 286 && s.plmns[2].mnc == 3 && s.plmns[2].mnc_digits == 2);
	assert(s.mcc == 286 && s.mnc == 1 && s.mnc_digits == 2);
	assert(s.tac == 0x123456);
	assert(s.nci_valid && s.nci == 0x123456789ULL);
	assert(s.reserved && s.reserved_other);
	assert(!strcmp(plmn_operator_name(s.plmns[0].mcc, s.plmns[0].mnc, s.plmns[0].mnc_digits), "Turkcell"));
	assert(!strcmp(plmn_operator_name(s.plmns[1].mcc, s.plmns[1].mnc, s.plmns[1].mnc_digits), "Vodafone TR"));
	assert(!strcmp(plmn_operator_name(s.plmns[2].mcc, s.plmns[2].mnc, s.plmns[2].mnc_digits), "Türk Telekom"));

	/* Not SIB1 / cut messages. */
	uint8_t junk[4] = {0, 0, 0, 0};
	assert(nr_sib1_parse(junk, sizeof(junk), &s) == -1);
	assert(nr_sib1_parse_lenient(junk, sizeof(junk), &s) == -1);
	for (size_t n = 0; n < 32; n++) assert(nr_sib1_parse(g1, n, &s) == -1);
	for (size_t n = 0; n < 32; n++) assert(nr_sib1_parse_lenient(g1, n, &s) == -1);
	assert(nr_sib1_parse(NULL, 0, &s) == -1);
	puts("nr passed");
	return 0;
}
