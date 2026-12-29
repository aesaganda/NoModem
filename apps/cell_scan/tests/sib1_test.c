/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host test: SIB1 UPER field parser (sib1.c), valid and malformed payloads. Built with ASan/UBSan in CI. */
#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "scan.h"

struct bw {
	uint8_t b[128];
	int n;
};
static void put(struct bw *w, unsigned v, int bits)
{
	for (int i = bits - 1; i >= 0; i--, w->n++) {
		if (v >> i & 1U) w->b[w->n / 8] |= (uint8_t)(0x80 >> (w->n % 8));
	}
}
static void digits(struct bw *w, int v, int n)
{
	/* leading zeros kept */
	char s[8];
	snprintf(s, sizeof(s), "%0*d", n, v);
	for (int i = 0; i < n; i++) put(w, (unsigned)(s[i] - '0'), 4);
}

struct spec {
	int nplmn;
	struct { int mcc, mnc, digits, mcc_absent; } plmn[6];
	unsigned tac, cell_id;
	int barred, tdd, csg, p_max, lvl, band;
};

static int pack(const struct spec *s, struct bw *w)
{
	memset(w, 0, sizeof(*w));
	put(w, 1, 2);				/* BCCH-DL-SCH, c1, SIB1 */
	put(w, (unsigned)((s->p_max ? 4 : 0) | (s->tdd ? 2 : 0)), 3); /* p-Max, tdd-Config, nonCriticalExtension */
	put(w, (unsigned)s->csg, 1);
	put(w, (unsigned)(s->nplmn - 1), 3);
	for (int i = 0; i < s->nplmn; i++) {
		put(w, (unsigned)s->plmn[i].mcc_absent, 1);
		if (s->plmn[i].mcc_absent) digits(w, s->plmn[i].mcc, 3);
		put(w, (unsigned)(s->plmn[i].digits - 2), 1);
		digits(w, s->plmn[i].mnc, s->plmn[i].digits);
		put(w, 0, 1); /* cellReservedForOperatorUse */
	}
	put(w, s->tac, 16);
	put(w, s->cell_id, 28);
	put(w, (unsigned)(!s->barred), 1);
	put(w, 0, 2); /* intraFreqReselection, csg-Indication */
	if (s->csg) put(w, 0, 27);
	put(w, (unsigned)s->lvl, 1);
	put(w, 4, 6); /* q-RxLevMin */
	if (s->lvl) put(w, 0, 3);
	if (s->p_max) put(w, 23, 6); /* p-Max */
	put(w, (unsigned)(s->band - 1), 6);
	return (w->n + 7) / 8;
}

static void test_valid(void)
{
	struct spec s = {.nplmn = 2, .tac = 4321, .cell_id = 0x1234567u, .barred = 1, .band = 1};
	s.plmn[0].mcc = 1, s.plmn[0].mnc = 1, s.plmn[0].digits = 2, s.plmn[0].mcc_absent = 1;
	s.plmn[1].mcc = 286, s.plmn[1].mnc = 2, s.plmn[1].digits = 2, s.plmn[1].mcc_absent = 1;
	struct bw w;
	int len = pack(&s, &w);
	struct sib1_info out;
	assert(sib1_cell(w.b, len, &out) == 0);
	assert(out.nplmn == 2 && out.tac == 4321 && out.cell_id == 0x1234567u);
	assert(out.barred && !out.tdd && out.band == 1);
	assert(out.plmn[0].mcc == 1 && out.plmn[0].mnc == 1 && out.plmn[0].mnc_digits == 2);
	assert(out.plmn[1].mcc == 286 && out.plmn[1].mnc == 2 && out.plmn[1].mnc_digits == 2);

	/* MCC reuse, 3-digit MNC, 6 PLMNs, tdd + pMax + csg + level offset, max fields. */
	struct spec m = {.nplmn = 6, .tac = 0xffff, .cell_id = 0xfffffffU, .tdd = 1, .p_max = 1, .csg = 1, .lvl = 1, .band = 64};
	m.plmn[0].mcc = 999, m.plmn[0].mnc = 70, m.plmn[0].digits = 2, m.plmn[0].mcc_absent = 1;
	for (int i = 1; i < 6; i++) m.plmn[i].mnc = 100 + i, m.plmn[i].digits = 3, m.plmn[i].mcc_absent = 0;
	len = pack(&m, &w);
	assert(sib1_cell(w.b, len, &out) == 0);
	assert(out.nplmn == 6 && out.tac == 0xffff && out.cell_id == 0xfffffffU);
	assert(!out.barred && out.tdd && out.band == 64);
	for (int i = 0; i < 6; i++) assert(out.plmn[i].mcc == 999);
	assert(out.plmn[1].mnc == 101 && out.plmn[1].mnc_digits == 3);
	assert(out.plmn[5].mnc == 105 && out.plmn[5].mnc_digits == 3);

	/* The first PLMN's MCC is mandatory; an absent flag there has no previous value to reuse. */
	{
		struct spec bad = {.nplmn = 1, .band = 1};
		bad.plmn[0].mcc = 0, bad.plmn[0].mnc = 1, bad.plmn[0].digits = 2, bad.plmn[0].mcc_absent = 0;
		struct bw bw2;
		const int blen = pack(&bad, &bw2);
		assert(sib1_cell(bw2.b, blen, &out) == -1);
	}
	/* A PLMN digit above 9 is not valid BCD and must be rejected. */
	{
		struct spec bad = {.nplmn = 1, .band = 1};
		bad.plmn[0].mcc = 1, bad.plmn[0].mnc = 1, bad.plmn[0].digits = 2, bad.plmn[0].mcc_absent = 1;
		struct bw bw2;
		const int blen = pack(&bad, &bw2);
		/* MCC's first digit starts at bit 10 (2 prefix + 3 optional + 1 csg + 3 nplmn + 1 present):
		 * byte 1 bits 5..2. Set that nibble to 15 (invalid BCD). */
		bw2.b[1] = (uint8_t)((bw2.b[1] & ~0x3c) | 0x3c);
		assert(sib1_cell(bw2.b, blen, &out) == -1);
	}
	/* Every PLMN count 1..6, plus MCC omitted after the first. */
	for (int n = 1; n <= 6; n++) {
		struct spec t = {.nplmn = n, .band = 3};
		for (int i = 0; i < n; i++)
			t.plmn[i].mcc = 310 + (i == 0), t.plmn[i].mnc = 20 + i, t.plmn[i].digits = 2, t.plmn[i].mcc_absent = i == 0;
		len = pack(&t, &w);
		assert(sib1_cell(w.b, len, &out) == 0 && out.nplmn == n && out.band == 3);
	}
}

static void test_invalid(void)
{
	struct spec s = {.nplmn = 1, .tac = 1, .cell_id = 2, .band = 7};
	s.plmn[0].mcc = 1, s.plmn[0].mnc = 1, s.plmn[0].digits = 2, s.plmn[0].mcc_absent = 1;
	struct bw w;
	int len = pack(&s, &w);
	struct sib1_info out;
	/* Every truncated length and zero/negative size must fail cleanly. */
	for (int n = 0; n < len; n++) assert(sib1_cell(w.b, n, &out) == -1);
	assert(sib1_cell(w.b, 0, &out) == -1);
	assert(sib1_cell(w.b, -5, &out) == -1);
	/* Wrong BCCH/c1 prefix. */
	uint8_t bad[128];
	memcpy(bad, w.b, (size_t)len);
	bad[0] &= 0xbf; /* first 2 bits 00: not c1 */
	assert(sib1_cell(bad, len, &out) == -1);
}

int main(void)
{
	test_valid();
	test_invalid();
	puts("SIB1 parser passed");
	return 0;
}
