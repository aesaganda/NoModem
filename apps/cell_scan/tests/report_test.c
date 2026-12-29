/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host test for scan_report.c: table text, JSON lines, CSV, NR and summary formatting. Pure C, no radio. */
#include <assert.h>
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nr_sib1_rx.h"
#include "scan_report.h"

static char g_buf[65536];
static size_t g_len;

static void reset_buf(void)
{
	g_len = 0;
	g_buf[0] = 0;
}

static void sink(void *ctx, const char *s)
{
	(void)ctx;
	const size_t n = strlen(s);
	assert(g_len + n < sizeof(g_buf));
	memcpy(g_buf + g_len, s, n);
	g_len += n;
	g_buf[g_len] = 0;
}

static void file_sink(void *ctx, const char *s)
{
	fputs(s, (FILE *)ctx);
}

static bool has_ci(const char *s, const char *needle)
{
	const size_t n = strlen(needle);
	for (; *s; s++) {
		size_t i = 0;
		while (i < n && s[i] && tolower((unsigned char)s[i]) == tolower((unsigned char)needle[i])) i++;
		if (i == n) return true;
	}
	return false;
}

static void base_plmn(struct sib1_info *si, int i, int mcc, int mnc, int digits)
{
	si->plmn[i].mcc = mcc;
	si->plmn[i].mnc = mnc;
	si->plmn[i].mnc_digits = digits;
}

static struct cell make_full(void)
{
	struct cell c = {0};
	c.khz = 2140000;
	c.band = 1;
	c.pci = 37;
	c.layout = CS_FDD_NORMAL;
	c.signal_db = -12.3f;
	c.snr_db = 14.2f;
	c.cfo_hz = 1234.0f;
	c.sss = 0.75f;
	c.t_pss = 1234;
	c.nprb = 50;
	c.ports = 2;
	c.sfn = 123;
	c.ppb = -120;
	c.xtal_ok = true;
	c.sib1 = true;
	c.si.nplmn = 2;
	base_plmn(&c.si, 0, 262, 1, 2);
	base_plmn(&c.si, 1, 310, 260, 3);
	c.si.band = 3;
	c.si.tac = 1234;
	c.si.cell_id = 56789;
	c.si.barred = false;
	c.si.tdd = false;
	c.si.tdd_config = -1;
	c.si.tdd_ssp = -1;
	return c;
}

static struct nr_sib1_result make_nr_sib1(void)
{
	struct nr_sib1_result r = {0};
	r.state = NR_SIB1_OK;
	r.bytes = 48;
	r.sib.nplmn = 2;
	r.sib.plmns[0] = (struct nr_plmn_id){286, 1, 2};
	r.sib.plmns[1] = (struct nr_plmn_id){310, 260, 3};
	r.sib.tac = 1234;
	r.sib.nci = 56789;
	return r;
}

static void test_table(void)
{
	struct cell c = make_full();
	reset_buf();
	scan_report_table(&c, 1, NULL, sink, NULL);
	const char *expected =
		"\n   MHz   band  PCI  type  width   ports  signal (dB, relative)  SNR (dB)  details\n"
		"  2140.0    3   37  FDD   10 MHz      2                  -12.3      14.2  "
		"PLMN 262-01 310-260 TAC 1234 cell 56789\n"
		"\n";
	assert(strcmp(g_buf, expected) == 0);

	/* Redacted table: identifying details hidden, radio/signal columns kept. */
	const struct scan_report_opts redact = {.redact = true};
	reset_buf();
	scan_report_table(&c, 1, &redact, sink, NULL);
	assert(strstr(g_buf, "PLMN hidden TAC hidden cell hidden\n") != NULL);
	assert(strstr(g_buf, "262-01") == NULL && strstr(g_buf, "56789") == NULL);
	assert(strstr(g_buf, "2140.0") != NULL && strstr(g_buf, "10 MHz      2") != NULL);

	/* TDD SIB1 cell: 20 MHz, 4 ports, barred, TDD config. */
	struct cell t = make_full();
	t.khz = 2593000;
	t.pci = 211;
	t.layout = CS_TDD_NORMAL;
	t.nprb = 100;
	t.ports = 4;
	t.si.nplmn = 1;
	base_plmn(&t.si, 0, 310, 260, 3);
	t.si.band = 41;
	t.si.barred = true;
	t.si.tdd = true;
	t.si.tdd_config = 3;
	t.si.tdd_ssp = 2;
	t.signal_db = -20.5f;
	t.snr_db = 6.0f;
	t.cfo_hz = -500.0f;
	reset_buf();
	scan_report_table(&t, 1, NULL, sink, NULL);
	assert(strstr(g_buf, "  2593.0   41  211  TDD   20 MHz      4") != NULL);
	assert(strstr(g_buf, "PLMN 310-260 TAC 1234 cell 56789 barred TDD config 3/2\n") != NULL);

	/* Every details branch. */
	const struct {
		struct cell c;
		const char *details;
	} cases[] = {
		{.c = {.layout = CS_TDD_EXT}, .details = "TDD extended CP: not supported"},
		{.c = {.layout = CS_FDD_EXT}, .details = "extended CP: not supported"},
		{.c = {.layout = CS_FDD_NORMAL, .nprb = 0, .weak = true}, .details = "no MIB (weak?)"},
		{.c = {.layout = CS_TDD_NORMAL, .nprb = 50}, .details = "no SIB1 (weak?)"},
		{.c = {.layout = CS_FDD_NORMAL, .nprb = 25, .ports = 2, .sib1 = true, .si = {.nplmn = 1, .plmn[0] = {1, 1, 2}, .tac = 7, .cell_id = 9, .band = 1, .tdd_config = -1, .tdd_ssp = -1}},
		 .details = "PLMN 001-01 TAC 7 cell 9"},
		{.c = {.layout = CS_FDD_NORMAL, .nprb = 75, .ports = 2, .sib1_no_mem = true},
		 .details = "details: SIB1 needs more memory (15/20 MHz cells need PSRAM)"},
		{.c = {.layout = CS_FDD_NORMAL, .nprb = 50, .ports = 2}, .details = "no SIB1 (weak?)"},
	};
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		struct cell x = cases[i].c;
		x.khz = 2140000;
		x.pci = 3;
		reset_buf();
		scan_report_table(&x, 1, NULL, sink, NULL);
		assert(strstr(g_buf, cases[i].details) != NULL);
	}
	/* 6 PRB is labelled 1.4 MHz and no SIB1 with nprb 6 gets the "details" branch; bad cells vs 0. */
	struct cell six = {.khz = 1840000, .band = 3, .pci = 1, .layout = CS_FDD_NORMAL, .nprb = 6, .ports = 2};
	reset_buf();
	scan_report_table(&six, 1, NULL, sink, NULL);
	assert(strstr(g_buf, "1.4 MHz") != NULL);
	/* NaN/Inf are sanitized in the table too. */
	struct cell bad = {.khz = 2140000, .band = 1, .pci = 9, .layout = CS_FDD_NORMAL, .signal_db = NAN, .snr_db = INFINITY};
	reset_buf();
	scan_report_table(&bad, 1, NULL, sink, NULL);
	assert(!has_ci(g_buf, "nan") && !has_ci(g_buf, "inf"));
	assert(strstr(g_buf, "0.0       0.0") != NULL);
	/* Empty list: header and the closing blank line. */
	reset_buf();
	scan_report_table(NULL, 0, NULL, sink, NULL);
	assert(strcmp(g_buf, "\n   MHz   band  PCI  type  width   ports  signal (dB, relative)  SNR (dB)  details\n\n") == 0);
}

static void test_json_lte(void)
{
	struct cell c = make_full();
	reset_buf();
	scan_report_json_lines(&c, 1, false, NULL, sink, NULL);
	const char *expected =
		"{\"type\":\"lte\",\"mhz\":2140.0,\"band\":3,\"pci\":37,\"duplex\":\"FDD\",\"cp\":\"normal\","
		"\"signal_db\":-12.3,\"snr_db\":14.2,\"sib1\":true,\"weak\":false,\"sss\":0.750,\"prb\":50,\"ports\":2,"
		"\"offset_hz\":1234,\"xtal_ppb\":-120,\"plmn\":[\"262-01\",\"310-260\"],\"tac\":1234,\"cell_id\":56789,"
		"\"barred\":false}\n";
	assert(strcmp(g_buf, expected) == 0);

	/* Redacted JSON: plmn/tac/cell_id absent, barred and TDD settings kept, explicit marker. */
	const struct scan_report_opts redact = {.redact = true};
	struct cell tdd = make_full();
	tdd.layout = CS_TDD_NORMAL;
	tdd.si.band = 41;
	tdd.si.tdd = true;
	tdd.si.tdd_config = 3;
	tdd.si.tdd_ssp = 2;
	reset_buf();
	scan_report_json_lines(&tdd, 1, false, &redact, sink, NULL);
	assert(strstr(g_buf, "\"redacted\":true") != NULL);
	assert(strstr(g_buf, "\"plmn\"") == NULL && strstr(g_buf, "\"tac\"") == NULL);
	assert(strstr(g_buf, "\"cell_id\"") == NULL && strstr(g_buf, "56789") == NULL);
	assert(strstr(g_buf, "\"barred\":false") != NULL);
	assert(strstr(g_buf, "\"tdd_config\":3,\"tdd_ssp\":2,\"tdd_special\":2") != NULL);

	/* Prefixed mode keeps the scanner's old "JSON " line prefix. */
	reset_buf();
	scan_report_json_lines(&c, 1, true, NULL, sink, NULL);
	assert(strncmp(g_buf, "JSON {", 6) == 0);
	assert(strstr(g_buf, "\nJSON {") == NULL);
	reset_buf();
	scan_report_cells(&c, 1, NULL, sink, NULL);
	assert(strstr(g_buf, "   MHz   band") != NULL);
	assert(strstr(g_buf, "\nJSON {") != NULL);
	assert(strstr(g_buf, "\"tdd_config\"") == NULL);

	/* TDD config combinations: only when SIB1 decoded and tdd_config >= 0. */
	const int cfgs[][2] = {{0, 0}, {3, 2}, {6, 8}};
	for (size_t i = 0; i < sizeof(cfgs) / sizeof(cfgs[0]); i++) {
		struct cell t = make_full();
		t.layout = CS_TDD_NORMAL;
		t.si.band = 41;
		t.si.tdd = true;
		t.si.tdd_config = cfgs[i][0];
		t.si.tdd_ssp = cfgs[i][1];
		reset_buf();
		scan_report_json_lines(&t, 1, false, NULL, sink, NULL);
		char want[128];
		snprintf(want, sizeof(want), "\"tdd_config\":%d,\"tdd_ssp\":%d,\"tdd_special\":%d",
			 cfgs[i][0], cfgs[i][1], cfgs[i][1]);
		assert(strstr(g_buf, want) != NULL);
		assert(strstr(g_buf, "\"duplex\":\"TDD\"") != NULL);
	}
	struct cell no_sib1_tdd = make_full();
	no_sib1_tdd.khz = 2593000;
	no_sib1_tdd.layout = CS_TDD_NORMAL;
	no_sib1_tdd.sib1 = false;
	no_sib1_tdd.si.tdd_config = 3;
	no_sib1_tdd.si.tdd_ssp = 2;
	reset_buf();
	scan_report_json_lines(&no_sib1_tdd, 1, false, NULL, sink, NULL);
	assert(strstr(g_buf, "\"tdd_config\"") == NULL);
	assert(strstr(g_buf, "\"plmn\"") == NULL);
	assert(strstr(g_buf, "\"barred\"") == NULL);
	/* Band fallback from frequency for a TDD cell without SIB1: 2593 MHz is band 38 (inside 41, named first). */
	assert(strstr(g_buf, "\"band\":38") != NULL);

	/* No MIB: no prb/ports/offset_hz/xtal_ppb; weak and sss always present. */
	struct cell weak = {.khz = 2175000, .pci = 7, .band = 1, .layout = CS_FDD_NORMAL, .signal_db = -30.0f,
			    .snr_db = 1.5f, .sss = 0.21f, .weak = true};
	reset_buf();
	scan_report_json_lines(&weak, 1, false, NULL, sink, NULL);
	assert(strstr(g_buf, "\"sib1\":false,\"weak\":true,\"sss\":0.210") != NULL);
	assert(strstr(g_buf, "\"prb\"") == NULL && strstr(g_buf, "\"ports\"") == NULL);
	assert(strstr(g_buf, "\"offset_hz\"") == NULL && strstr(g_buf, "\"xtal_ppb\"") == NULL);
	assert(strstr(g_buf, "\"plmn\"") == NULL && strstr(g_buf, "\"tac\"") == NULL);

	/* SIB1 with zero PLMNs is an empty array; six PLMNs all fit. */
	struct cell zero = make_full();
	zero.si.nplmn = 0;
	reset_buf();
	scan_report_json_lines(&zero, 1, false, NULL, sink, NULL);
	assert(strstr(g_buf, "\"plmn\":[],") != NULL);
	struct cell many = make_full();
	many.si.nplmn = 6;
	for (int i = 0; i < 6; i++) base_plmn(&many.si, i, 262, 1 + i, 2);
	reset_buf();
	scan_report_json_lines(&many, 1, false, NULL, sink, NULL);
	assert(strstr(g_buf, "\"plmn\":[\"262-01\",\"262-02\",\"262-03\",\"262-04\",\"262-05\",\"262-06\"]") != NULL);

	/* NaN/Inf must never appear as JSON tokens. */
	struct cell bad = make_full();
	bad.signal_db = NAN;
	bad.snr_db = INFINITY;
	bad.cfo_hz = -INFINITY;
	bad.sss = NAN;
	reset_buf();
	scan_report_json_lines(&bad, 1, false, NULL, sink, NULL);
	assert(!has_ci(g_buf, "nan") && !has_ci(g_buf, "inf"));
	assert(strstr(g_buf, "\"signal_db\":0.0,\"snr_db\":0.0,\"sib1\":true") != NULL);
	assert(strstr(g_buf, "\"sss\":0.000") != NULL);
	assert(strstr(g_buf, "\"offset_hz\":0,\"xtal_ppb\":-120") != NULL);

	/* Empty list emits nothing. */
	reset_buf();
	scan_report_json_lines(NULL, 0, false, NULL, sink, NULL);
	assert(g_len == 0);
}

static void test_csv(void)
{
	struct cell c = make_full();
	const char *hdr = scan_report_csv_header();
	assert(strcmp(hdr, "type,mhz,band,pci,duplex,cp,prb,ports,signal_db,snr_db,offset_hz,xtal_ppb,"
			   "sib1,weak,sss,plmn,tac,cell_id,barred,tdd_config,tdd_ssp,tdd_special\r\n") == 0);
	reset_buf();
	scan_report_csv_rows(&c, 1, sink, NULL);
	assert(strcmp(g_buf, "lte,2140.0,3,37,FDD,normal,50,2,-12.3,14.2,1234,-120,true,false,0.750,"
			    "262-01 310-260,1234,56789,false,,,\r\n") == 0);

	struct cell weak = {.khz = 2593000, .pci = 7, .band = 1, .layout = CS_TDD_NORMAL, .signal_db = -30.0f,
			    .snr_db = 1.5f, .sss = 0.21f, .weak = true, .si = {.tdd_config = 4}};
	reset_buf();
	scan_report_csv_rows(&weak, 1, sink, NULL);
	assert(strcmp(g_buf, "lte,2593.0,38,7,TDD,normal,,,-30.0,1.5,,,false,true,0.210,,,,,,,\r\n") == 0);
	/* tdd_config in si without sib1 must stay empty; sample above has layout TDD fallback band 38. */

	/* RFC-4180 quoting helper. */
	reset_buf();
	scan_report_csv_field("plain", sink, NULL);
	assert(strcmp(g_buf, "plain") == 0);
	reset_buf();
	scan_report_csv_field("a,b", sink, NULL);
	assert(strcmp(g_buf, "\"a,b\"") == 0);
	reset_buf();
	scan_report_csv_field("a\"b", sink, NULL);
	assert(strcmp(g_buf, "\"a\"\"b\"") == 0);
	reset_buf();
	scan_report_csv_field("a\nb\rc", sink, NULL);
	assert(strcmp(g_buf, "\"a\nb\rc\"") == 0);
	reset_buf();
	scan_report_csv_rows(NULL, 0, sink, NULL);
	assert(g_len == 0);
}

static void test_json_string(void)
{
	reset_buf();
	scan_report_json_string("A\"B\\C\n\t\x01\x1f\x7f", sink, NULL);
	assert(strcmp(g_buf, "\"A\\\"B\\\\C\\n\\t\\u0001\\u001f\\u007f\"") == 0);
	for (const char *p = g_buf; *p; p++) assert((unsigned char)*p >= 0x20);
	reset_buf();
	scan_report_json_string(NULL, sink, NULL);
	assert(strcmp(g_buf, "\"\"") == 0);
}

static void test_buffer_sink(void)
{
	char small[8];
	struct scan_report_buf b = {.buf = small, .cap = sizeof(small), .len = 0};
	struct cell c = make_full();
	scan_report_json_lines(&c, 1, false, NULL, scan_report_buf_write, &b);
	assert(b.len == 7 && b.buf[7] == 0);
	assert(strcmp(small, "{\"type\"") == 0);
}

static void test_nr(void)
{
	struct nr_found f[2] = {{0}};
	f[0].khz = 2140000;
	f[0].band = 1;
	f[0].u = 1;
	f[0].c.pci = 123;
	f[0].c.ssb = 2;
	f[0].c.sfn = 456;
	f[0].c.half = 1;
	f[0].c.kssb = 0;
	f[0].c.scs = 15;
	f[0].c.dmrs = 2;
	f[0].c.coreset0 = 0;
	f[0].c.ss0 = 0;
	f[0].c.mib = true;
	f[0].c.sss = 0.85f;
	f[0].c.cfo_hz = 1234.0f;
	f[0].c.signal_db = -10.5f;
	f[0].c.snr_db = 12.3f;
	f[0].t_pss = 999;
	f[0].ppb = -120;
	f[0].hz = 345.0f;
	f[1].khz = 2188000;
	f[1].band = 1;
	f[1].u = 2;
	f[1].c.pci = 77;
	f[1].c.mib = false;
	f[1].c.sss = 0.3f;
	f[1].c.signal_db = -20.0f;
	f[1].c.snr_db = 2.0f;
	f[1].c.cfo_hz = 10.0f;
	f[1].ppb = -120;
	f[1].hz = 5.0f;
	struct nr_sib1_result sr[2] = {{0}};
	sr[0] = make_nr_sib1();

	reset_buf();
	nr_report_table(f, sr, 2, NULL, sink, NULL);
	const char *hdr = "\n    SSB MHz  band  PCI  SCS  beam  signal (dB, relative)  SNR (dB)  offset (Hz)  MIB\n";
	assert(strncmp(g_buf, hdr, strlen(hdr)) == 0);
	assert(strstr(g_buf, "   2140.000     1  123   15     2                  -10.5      12.3         1234  "
			    "SFN 456, SIB1 15 kHz, k_SSB 0, CORESET0 0, SS0 0, PLMN 286/01 310/260, "
			    "TAC 1234, NCI 56789, operator Turkcell\n") != NULL);
	assert(strstr(g_buf, "   2188.000     1   77   30    -1                  -20.0       2.0           10  "
			    "none (weak?)\n") != NULL);

	/* Copy warning: a weaker cell 48 MHz from a stronger one with the same PCI. */
	struct nr_found same[2] = {f[0], f[0]};
	same[0].khz = 2140000;
	same[0].c.signal_db = -25.0f;
	same[1].khz = 2188000;
	same[1].c.signal_db = -5.0f;
	reset_buf();
	nr_report_table(same, sr, 2, NULL, sink, NULL);
	assert(strstr(g_buf, "; a copy of 2188 MHz?\n") != NULL);
	/* The stronger cell must not get a copy note for the weaker one. */
	const char *last = strstr(g_buf, "2188.000");
	assert(last != NULL && strstr(last, "copy of") == NULL);

	/* JSON: MIB fields only when mib; no-MIB has no MIB-derived keys. */
	reset_buf();
	nr_report_json_lines(f, sr, 2, false, NULL, sink, NULL);
	assert(strstr(g_buf, "{\"type\":\"nr\",\"mhz\":2140.000,\"band\":1,\"u\":1,\"scs_khz\":15,\"pci\":123,"
			    "\"mib\":true,\"ssb\":2,\"sfn\":456,\"half\":1,\"kssb\":0,\"sib1_present\":true,"
			    "\"sib1_scs\":15,\"dmrs\":2,\"coreset0\":0,\"ss0\":0,\"barred\":false,"
			    "\"sib1_state\":\"ok\",\"sib1_bytes\":48,\"plmn\":[\"286-01\",\"310-260\"],"
			    "\"tac\":1234,\"nci\":56789,\"operator_reserved\":false,\"reserved_other\":false,"
			    "\"operator\":\"Turkcell\",\"sss\":0.850,"
			    "\"signal_db\":-10.5,\"snr_db\":12.3,\"offset_hz\":1234,\"xtal_ppb\":-120,\"hz\":345.0}\n") != NULL);
	const char *nomib = strstr(g_buf, "{\"type\":\"nr\",\"mhz\":2188.000");
	assert(nomib != NULL);
	assert(strstr(nomib, "\"mib\":false") != NULL);
	assert(strstr(nomib, "\"sfn\"") == NULL && strstr(nomib, "\"kssb\"") == NULL);
	assert(strstr(nomib, "\"sib1_present\"") == NULL && strstr(nomib, "\"ssb\"") == NULL);
	assert(strstr(nomib, "\"sib1_state\"") == NULL && strstr(nomib, "\"plmn\"") == NULL);
	reset_buf();
	nr_report_json_lines(f, sr, 2, true, NULL, sink, NULL);
	assert(strncmp(g_buf, "JSON {", 6) == 0);

	/* SIB1 states other than ok: state reported, no SIB1 fields. */
	struct nr_sib1_result unsupported = {.state = NR_SIB1_UNSUPPORTED};
	reset_buf();
	nr_report_table(f, &unsupported, 1, NULL, sink, NULL);
	assert(strstr(g_buf, "SS0 0, SIB1: not supported here\n") != NULL);
	reset_buf();
	nr_report_json_lines(f, &unsupported, 1, false, NULL, sink, NULL);
	assert(strstr(g_buf, "\"sib1_state\":\"unsupported\"") != NULL);
	assert(strstr(g_buf, "\"sib1_bytes\"") == NULL && strstr(g_buf, "\"plmn\"") == NULL);
	/* NULL SIB1 array means not tried: no state, no fields. */
	reset_buf();
	nr_report_json_lines(f, NULL, 1, false, NULL, sink, NULL);
	assert(strstr(g_buf, "\"sib1_state\"") == NULL && strstr(g_buf, "\"plmn\"") == NULL);

	/* Redacted NR: site-identifying fields absent, MIB and SIB1 size kept, explicit marker. */
	const struct scan_report_opts redact = {.redact = true};
	reset_buf();
	nr_report_table(f, sr, 1, &redact, sink, NULL);
	assert(strstr(g_buf, "SS0 0, PLMN hidden, TAC hidden, NCI hidden\n") != NULL);
	assert(strstr(g_buf, "Turkcell") == NULL && strstr(g_buf, "286/01") == NULL && strstr(g_buf, "56789") == NULL);
	reset_buf();
	nr_report_json_lines(f, sr, 1, false, &redact, sink, NULL);
	assert(strstr(g_buf, "\"sib1_state\":\"ok\",\"sib1_bytes\":48") != NULL);
	assert(strstr(g_buf, "\"plmn\"") == NULL && strstr(g_buf, "\"tac\"") == NULL && strstr(g_buf, "\"nci\"") == NULL);
	assert(strstr(g_buf, "\"operator\"") == NULL && strstr(g_buf, "operator_reserved") == NULL);
	assert(strstr(g_buf, "reserved_other") == NULL && strstr(g_buf, "286-01") == NULL);
	assert(strstr(g_buf, "\"redacted\":true") != NULL);

	/* kssb >= 24: no SIB1 PDCCH config; no SIB1 attempt is made for such a cell. */
	f[0].c.kssb = 24;
	reset_buf();
	nr_report_json_lines(f, NULL, 1, false, NULL, sink, NULL);
	assert(strstr(g_buf, "\"kssb\":24,\"sib1_present\":false") != NULL);
	assert(strstr(g_buf, "\"sib1_scs\":15") != NULL);
	f[0].c.kssb = 0;

	/* NR CSV: MIB fields empty when no MIB. */
	const char *nh = nr_report_csv_header();
	assert(strcmp(nh, "type,mhz,band,u,scs_khz,pci,mib,ssb,sfn,half,kssb,sib1_present,sib1_scs,"
			  "dmrs,coreset0,ss0,barred,sib1_state,sib1_bytes,plmn,tac,nci,operator,operator_reserved,"
			  "reserved_other,sss,signal_db,snr_db,offset_hz,xtal_ppb,hz\r\n") == 0);
	reset_buf();
	nr_report_csv_rows(f, sr, 2, sink, NULL);
	assert(strstr(g_buf, "nr,2140.000,1,1,15,123,true,2,456,1,0,true,15,2,0,0,false,ok,48,"
			    "286-01 310-260,1234,56789,Turkcell,false,false,0.850,"
			    "-10.5,12.3,1234,-120,345.0\r\n") != NULL);
	assert(strstr(g_buf, "nr,2188.000,1,2,30,77,false,,,,,,,,,,,,,,,,,,,0.300,-20.0,2.0,10,-120,5.0\r\n") != NULL);

	/* NaN/Inf sanitized, empty list emits only table header / nothing. */
	struct nr_found bad = f[0];
	bad.c.signal_db = NAN;
	bad.c.snr_db = -INFINITY;
	bad.hz = INFINITY;
	reset_buf();
	nr_report_json_lines(&bad, sr, 1, false, NULL, sink, NULL);
	assert(!has_ci(g_buf, "nan") && !has_ci(g_buf, "inf"));
	reset_buf();
	nr_report_table(NULL, NULL, 0, NULL, sink, NULL);
	assert(strcmp(g_buf, "\n    SSB MHz  band  PCI  SCS  beam  signal (dB, relative)  SNR (dB)  offset (Hz)  MIB\n") == 0);
	reset_buf();
	nr_report_json_lines(NULL, NULL, 0, false, NULL, sink, NULL);
	assert(g_len == 0);
}

static void test_summary(void)
{
	struct scan_summary s = {.points = 340, .skipped = 88, .unreachable = 1, .uncaptured = 2, .cells = 12,
				 .seconds = 41.25, .has_xtal = true, .xtal_ppb = 1234, .has_stages = true,
				 .capture_ms = 123.0, .search_ms = 456.0, .sss_ms = 78.0, .mib_ms = 90.0, .sib1_ms = 12.0};
	reset_buf();
	scan_report_summary(&s, false, sink, NULL);
	const char *expected =
		"scan: 12 cells, 340 points (88 skipped, 1 unreachable, 2 uncaptured), 41.2 s, crystal 1234 ppb\n"
		"scan: stages (ms): capture 123.0, search 456.0, sss 78.0, mib 90.0, sib1 12.0\n"
		"{\"type\":\"summary\",\"points\":340,\"skipped\":88,\"unreachable\":1,\"uncaptured\":2,"
		"\"cells\":12,\"seconds\":41.25,\"xtal_ppb\":1234,\"stages\":{\"capture_ms\":123.0,"
		"\"search_ms\":456.0,\"sss_ms\":78.0,\"mib_ms\":90.0,\"sib1_ms\":12.0}}\n";
	assert(strcmp(g_buf, expected) == 0);

	/* Optional xtal/stages omitted; NaN sanitized; prefix mode. */
	struct scan_summary bare = {.points = 0, .cells = 0, .seconds = NAN, .has_stages = true,
				    .capture_ms = NAN, .search_ms = INFINITY};
	reset_buf();
	scan_report_summary_json(&bare, true, sink, NULL);
	assert(strcmp(g_buf, "JSON {\"type\":\"summary\",\"points\":0,\"skipped\":0,\"unreachable\":0,"
			    "\"uncaptured\":0,\"cells\":0,\"seconds\":0.00,\"stages\":{\"capture_ms\":0.0,"
			    "\"search_ms\":0.0,\"sss_ms\":0.0,\"mib_ms\":0.0,\"sib1_ms\":0.0}}\n") == 0);
	assert(!has_ci(g_buf, "nan") && !has_ci(g_buf, "inf"));
	struct scan_summary plain = {.points = 5, .cells = 1, .seconds = 1.0};
	reset_buf();
	scan_report_summary(&plain, false, sink, NULL);
	assert(strstr(g_buf, "crystal not measured\n") != NULL);
	assert(strstr(g_buf, "\"xtal_ppb\"") == NULL && strstr(g_buf, "\"stages\"") == NULL);
	assert(strstr(g_buf, "\"seconds\":1.00") != NULL);
}

static void write_outputs(const char *dir)
{
	enum { ncells = 10 };
	struct cell cells[ncells];
	for (int i = 0; i < ncells; i++) cells[i] = make_full();
	cells[0].layout = CS_TDD_NORMAL;
	cells[0].khz = 2593000;
	cells[0].si.band = 41;
	cells[0].si.tdd = true;
	cells[0].si.tdd_config = 0;
	cells[0].si.tdd_ssp = 0;
	cells[0].si.barred = true;
	cells[1].si.tdd = true;
	cells[1].si.tdd_config = 6;
	cells[1].si.tdd_ssp = 8;
	cells[2].nprb = 0;
	cells[2].sib1 = false;
	cells[2].weak = true;
	cells[2].sss = 0.21f;
	cells[3].si.tdd_config = 3;
	cells[3].si.tdd_ssp = 2;
	cells[4].sib1 = false;
	cells[4].si.tdd_config = 3;
	cells[5].si.nplmn = 0;
	cells[6].si.nplmn = 6;
	for (int i = 0; i < 6; i++) base_plmn(&cells[6].si, i, 262, 1 + i, 2);
	cells[7].signal_db = NAN;
	cells[7].snr_db = INFINITY;
	cells[7].cfo_hz = -INFINITY;
	cells[7].sss = NAN;
	cells[8].layout = CS_TDD_NORMAL;
	cells[8].khz = 2140000;
	cells[8].sib1 = false;
	cells[8].nprb = 50;
	cells[9].khz = 1840000;
	cells[9].nprb = 6;
	cells[9].ports = 2;
	cells[9].band = 3;
	cells[9].layout = CS_FDD_EXT;
	cells[9].sib1 = false;

	char path[512];
	FILE *fp;
	snprintf(path, sizeof(path), "%s/report_lte.jsonl", dir);
	fp = fopen(path, "w");
	assert(fp && (scan_report_json_lines(cells, ncells, false, NULL, file_sink, fp), fclose(fp) == 0));
	snprintf(path, sizeof(path), "%s/report_lte_prefixed.txt", dir);
	fp = fopen(path, "w");
	assert(fp && (scan_report_json_lines(cells, ncells, true, NULL, file_sink, fp), fclose(fp) == 0));
	const struct scan_report_opts redact = {.redact = true};
	snprintf(path, sizeof(path), "%s/report_lte_redacted.jsonl", dir);
	fp = fopen(path, "w");
	assert(fp && (scan_report_json_lines(cells, ncells, false, &redact, file_sink, fp), fclose(fp) == 0));

	struct nr_found nr[3] = {{0}};
	nr[0].khz = 2140000;
	nr[0].band = 1;
	nr[0].u = 1;
	nr[0].c.pci = 123;
	nr[0].c.ssb = 2;
	nr[0].c.sfn = 456;
	nr[0].c.half = 1;
	nr[0].c.kssb = 0;
	nr[0].c.scs = 15;
	nr[0].c.dmrs = 2;
	nr[0].c.mib = true;
	nr[0].c.sss = 0.85f;
	nr[0].c.signal_db = -10.5f;
	nr[0].c.snr_db = 12.3f;
	nr[0].c.cfo_hz = 1234.0f;
	nr[0].ppb = -120;
	nr[0].hz = 345.0f;
	nr[1] = nr[0];
	nr[1].khz = 2188000;
	nr[1].c.pci = 123;
	nr[1].c.mib = false;
	nr[1].c.signal_db = -25.0f;
	nr[1].c.snr_db = 1.0f;
	nr[2] = nr[0];
	nr[2].khz = 1949500;
	nr[2].band = 25;
	nr[2].u = 2;
	nr[2].c.pci = 504;
	nr[2].c.kssb = 24;
	nr[2].c.scs = 30;
	nr[2].c.signal_db = NAN;
	nr[2].c.snr_db = INFINITY;
	nr[2].hz = -INFINITY;
	struct nr_sib1_result nrs[3] = {{0}};
	nrs[0] = make_nr_sib1();
	nrs[2].state = NR_SIB1_UNSUPPORTED;
	snprintf(path, sizeof(path), "%s/report_nr.jsonl", dir);
	fp = fopen(path, "w");
	assert(fp && (nr_report_json_lines(nr, nrs, 3, false, NULL, file_sink, fp), fclose(fp) == 0));
	snprintf(path, sizeof(path), "%s/report_nr_redacted.jsonl", dir);
	fp = fopen(path, "w");
	assert(fp && (nr_report_json_lines(nr, nrs, 3, false, &redact, file_sink, fp), fclose(fp) == 0));

	struct scan_summary s = {.points = 340, .skipped = 88, .unreachable = 1, .uncaptured = 2, .cells = 12,
				 .seconds = 41.25, .has_xtal = true, .xtal_ppb = 1234, .has_stages = true,
				 .capture_ms = 123.0, .search_ms = 456.0, .sss_ms = 78.0, .mib_ms = 90.0, .sib1_ms = 12.0};
	snprintf(path, sizeof(path), "%s/report_summary.jsonl", dir);
	fp = fopen(path, "w");
	assert(fp && (scan_report_summary_json(&s, false, file_sink, fp), fclose(fp) == 0));
}

int main(int argc, char **argv)
{
	test_table();
	test_json_lte();
	test_csv();
	test_json_string();
	test_buffer_sink();
	test_nr();
	test_summary();
	if (argc > 1) write_outputs(argv[1]);
	puts("scan report formatting passed");
	return 0;
}
