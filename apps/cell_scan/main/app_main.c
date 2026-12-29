/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* cell_scan: receive only. Lists the LTE cells the board hears (scan.c) and measures the board's crystal against
 * them; console commands on the "scan" task (core 1). */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "esp_idf_version.h"
#include "esp_system.h"

#include <esp_sdr/esp_sdr.h>

#include "board_xtal.h"
#include "lte_phy_internal.h"   /* pusch_arena_init() */

#include "lab_shell.h"
#include "lte_phy_internal.h"
#include "bands.h"
#include "scan.h"
#include "scan_report.h"
#include "sdr_os.h"

#define SCAN_CORE 1
#define P sdr_console_printf

static const char build_stamp[] = LTE_BUILD_STAMP;
static struct cell g_cells[SCAN_CELLS_MAX];
static int g_n = -1;		/* cells of the last scan, -1: none yet */
static bool g_stored;		/* the crystal value came from NVS */
static int g_start_rc = -1;	/* scan_task's start: 0 once the radio and the scan buffers are up */

/* Every FDD band the radio reaches (1840-2780 MHz), as kHz ranges. */
static const int32_t all_ranges[][2] = {
	{1840000, 1880000}, {1930000, 2020000}, {2110000, 2200000}, {2350000, 2360000}, {2620000, 2690000},
};

/* A MHz argument into the 100 kHz raster; false on non-numeric, NaN/Inf or out-of-range input. */
static bool parse_khz(const char *s, int32_t *khz)
{
	char *end;
	const float v = strtof(s, &end);
	if (end == s || *end || !isfinite(v) || v < 0.0f || v > 6000.0f) return false;
	*khz = (int32_t)lroundf(v * 10.0f) * 100;
	return true;
}

static bool parse_long(const char *s, long lo, long hi, long *out)
{
	char *end;
	const long v = strtol(s, &end, 10);
	if (end == s || *end || v < lo || v > hi) return false;
	*out = v;
	return true;
}

/* After a scan: the crystal measured again on the strongest cell; stored when new or off by more than the tolerance
 * (cells drift a little). Flash is written here, with the radio idle. */
static void calibrate(void)
{
	enum { tolerance_ppb = 1000 };
	int32_t ppb, stored;
	int which;
	if (scan_xtal_measure(g_cells, g_n, &ppb, &which) != 0) {
		P("crystal: not measured (no cell with a precise CRS offset)\n");
		return;
	}
	if (labs(ppb) > SCAN_XTAL_MAX_PPB) {
		P("crystal: %ld ppb is beyond +-%d ppm: not used (check the board, or scan with `ppb` set near it)\n",
		  (long)ppb, SCAN_XTAL_MAX_PPB / 1000);
		(void)esp_sdr_set_freq_corr_ppb(0);
		return;
	}
	const bool have = board_xtal_load(&stored) == 0;
	const bool store = !have || labs(stored - ppb) > tolerance_ppb;
	P("crystal: %ld ppb (cell at %ld.%ld MHz, PCI %d)", (long)ppb, (long)(g_cells[which].khz / 1000),
	  (long)(g_cells[which].khz % 1000 / 100), g_cells[which].pci);
	if (!store) {
		P(", stored %ld ppb is within %d ppb: kept\n", (long)stored, tolerance_ppb);
		ppb = stored;
	} else {
		g_stored = board_xtal_store(ppb) == 0;
		P("%s\n", g_stored ? ", stored" : ", NOT stored (NVS error)");
	}
	(void)esp_sdr_set_freq_corr_ppb(ppb);
}

/* scan | scan <band> | scan <from MHz> <to MHz> */
static void cmd_scan(char **w, int n)
{
	int32_t r[1][2];
	const int32_t (*ranges)[2] = all_ranges;
	int count = sizeof(all_ranges) / sizeof(all_ranges[0]);
	if (n == 3) {
		if (!parse_khz(w[1], &r[0][0]) || !parse_khz(w[2], &r[0][1]) || r[0][0] > r[0][1]) {
			P("scan: give two frequencies in MHz, e.g. scan 2110 2170\n");
			return;
		}
		ranges = (const int32_t (*)[2])r, count = 1;
	} else if (n == 2) {
		char *end;
		const long band = strtol(w[1], &end, 10);
		if (end == w[1] || *end || band < 1) {
			P("scan: '%s' is not a band number (scan [band | from to], e.g. scan 1 or scan 2110 2170)\n", w[1]);
			return;
		}
		if (!scan_band_range(band, r[0])) {
			P("scan: band %ld is out of this radio's reach or not in the list; a range works too, e.g. scan 2496 2690\n",
			  band);
			return;
		}
		ranges = (const int32_t (*)[2])r, count = 1;
	}
	int shifts = g_stored ? 3 : CS_SHIFTS_WIDE;
	g_n = scan_run(ranges, count, 100, shifts, g_cells, SCAN_CELLS_MAX);
	if (g_n == 0 && g_stored) { /* a stale or wrong stored crystal can hide every cell in the narrow search */
		P("scan: no cell with the stored crystal; retrying with the wide offset search\n");
		g_n = scan_run(ranges, count, 100, CS_SHIFTS_WIDE, g_cells, SCAN_CELLS_MAX);
	}
	scan_print(g_cells, g_n);
	calibrate();
}

/* xtal: show stored crystal; xtal set <ppb>: store and apply; xtal clear: forget it. */
static void cmd_xtal(char **w, int n)
{
	int32_t ppb;
	if (n == 3 && !strcmp(w[1], "set")) {
		long v;
		if (!parse_long(w[2], -ESP_SDR_FREQ_CORR_MAX_PPB, ESP_SDR_FREQ_CORR_MAX_PPB, &v)) {
			P("xtal set: give the correction in ppb, within +-%d\n", ESP_SDR_FREQ_CORR_MAX_PPB);
			return;
		}
		ppb = (int32_t)v;
		const int stored = board_xtal_store(ppb);
		if (stored == 0) g_stored = true;
		P("xtal set: %ld ppb %s\n", (long)ppb, stored == 0 ? "stored and in use" : "in use, store failed");
		(void)esp_sdr_set_freq_corr_ppb(ppb);
	} else if (n == 2 && !strcmp(w[1], "clear")) {
		g_stored = false;
		(void)esp_sdr_set_freq_corr_ppb(0); /* a wrong value typed by hand must not spoil the next scan */
		P("xtal: %s\n", board_xtal_clear() == 0 ? "cleared; the next scan measures it again" : "clear failed");
	} else if (n == 1) {
		if (board_xtal_load(&ppb) == 0)
			P("xtal: %ld ppb (stored)\n", (long)ppb);
		else
			P("xtal: nothing stored yet; a scan that finds a cell measures it\n");
	} else {
		P("usage: xtal [set <ppb> | clear]\n");
	}
}

/* nr | nr <band> | nr <MHz> */
static void cmd_nr(char **w, int n)
{
	if (n == 2) {
		long band;
		if (parse_long(w[1], 1, 999, &band)) {
			nr_scan((int)band, 0, g_stored);
			return;
		}
		int32_t khz;
		if (!parse_khz(w[1], &khz)) {
			P("nr: give a band number or an SSB frequency in MHz, e.g. nr 1 or nr 2140\n");
			return;
		}
		nr_scan(0, khz, g_stored);
		return;
	}
	nr_scan(0, 0, g_stored);
}

/* The commands that need the radio or the scan buffers (scan_init). */
static bool needs_radio(const char *c)
{
	return !strcmp(c, "scan") || !strcmp(c, "nr") || !strcmp(c, "lock") || !strcmp(c, "selftest") ||
	       !strcmp(c, "diag") || !strcmp(c, "gain");
}

static void console_out(void *ctx, const char *s)
{
	(void)ctx;
	P("%s", s);
}

/* What the last LTE scan left behind, for `scan summary` (counts from scan_run, crystal from NVS/radio). */
static struct scan_summary last_scan_summary(void)
{
	const struct scan_stats *st = scan_last_stats();
	const int32_t corr = esp_sdr_get_freq_corr_ppb();
	return (struct scan_summary){.points = st->points, .skipped = st->skipped, .unreachable = st->unreachable,
				     .uncaptured = st->uncaptured, .cells = g_n, .seconds = st->seconds,
				     .has_xtal = g_stored || corr != 0, .xtal_ppb = corr};
}

static bool run(char **w, int n)
{
	/* Report formats of the last scan: `scan json` (prefixed JSON lines as printed), `scan jsonl` (pure JSONL),
	 * `scan csv`, `scan summary` (counts, crystal) and `scan share [json|jsonl]` (redacted for posting).
	 * None needs the radio, so they stay available even when the start failed. */
	if (!strcmp(w[0], "scan") && n >= 2 && !strcmp(w[1], "share")) {
		if (n > 3 || (n == 3 && strcmp(w[2], "json") && strcmp(w[2], "jsonl"))) {
			P("scan share: usage: scan share [json | jsonl]\n");
			return true;
		}
		if (g_n < 0) {
			P("scan share: no scan yet\n");
			return true;
		}
		const struct scan_report_opts o = {.redact = true};
		if (n == 2) scan_report_table(g_cells, g_n, &o, console_out, NULL);
		else if (!strcmp(w[2], "json")) scan_report_json_lines(g_cells, g_n, true, &o, console_out, NULL);
		else scan_report_json_lines(g_cells, g_n, false, &o, console_out, NULL);
		return true;
	}
	if (!strcmp(w[0], "scan") && n == 2 && !strcmp(w[1], "json")) {
		if (g_n < 0) P("scan json: no scan yet\n");
		else scan_report_json_lines(g_cells, g_n, true, NULL, console_out, NULL);
		return true;
	}
	if (!strcmp(w[0], "scan") && n == 2 && !strcmp(w[1], "jsonl")) {
		if (g_n < 0) P("scan jsonl: no scan yet\n");
		else scan_report_json_lines(g_cells, g_n, false, NULL, console_out, NULL);
		return true;
	}
	if (!strcmp(w[0], "scan") && n == 2 && !strcmp(w[1], "csv")) {
		P("%s", scan_report_csv_header());
		if (g_n > 0) scan_report_csv_rows(g_cells, g_n, console_out, NULL);
		return true;
	}
	if (!strcmp(w[0], "scan") && n == 2 && !strcmp(w[1], "summary")) {
		if (g_n < 0) {
			P("scan summary: no scan yet\n");
			return true;
		}
		const struct scan_summary s = last_scan_summary();
		scan_report_summary(&s, false, console_out, NULL);
		return true;
	}
	if (!strcmp(w[0], "nr") && n >= 2 && !strcmp(w[1], "share")) {
		if (n > 3 || (n == 3 && strcmp(w[2], "json") && strcmp(w[2], "jsonl"))) {
			P("nr share: usage: nr share [json | jsonl]\n");
			return true;
		}
		int nn = 0;
		const struct nr_found *f = nr_scan_found(&nn);
		const struct nr_sib1_result *sib1 = nr_scan_sib1_all(&nn);
		if (nn <= 0) {
			P("nr share: no cells in the last scan (run `nr` first)\n");
			return true;
		}
		const struct scan_report_opts o = {.redact = true};
		if (n == 2) nr_report_table(f, sib1, nn, &o, console_out, NULL);
		else if (!strcmp(w[2], "json")) nr_report_json_lines(f, sib1, nn, true, &o, console_out, NULL);
		else nr_report_json_lines(f, sib1, nn, false, &o, console_out, NULL);
		return true;
	}
	/* The last NR scan in the same report formats as LTE (`nr` itself prints table + prefixed JSON). */
	if (!strcmp(w[0], "nr") && n == 2 && (!strcmp(w[1], "json") || !strcmp(w[1], "jsonl"))) {
		int nn = 0;
		const struct nr_found *f = nr_scan_found(&nn);
		const struct nr_sib1_result *sib1 = nr_scan_sib1_all(&nn);
		if (nn > 0)
			nr_report_json_lines(f, sib1, nn, !strcmp(w[1], "json"), NULL, console_out, NULL);
		else
			P("nr %s: no cells in the last scan (run `nr` first)\n", w[1]);
		return true;
	}
	if (!strcmp(w[0], "nr") && n == 2 && !strcmp(w[1], "csv")) {
		P("%s", nr_report_csv_header());
		int nn = 0;
		const struct nr_found *f = nr_scan_found(&nn);
		const struct nr_sib1_result *sib1 = nr_scan_sib1_all(&nn);
		if (nn > 0) nr_report_csv_rows(f, sib1, nn, console_out, NULL);
		return true;
	}
	if (g_start_rc != 0 && needs_radio(w[0])) { /* a failed start leaves the buffers NULL: say so, don't crash */
		P("%s: not available, the start failed (%d); see the lines printed after reset\n", w[0], g_start_rc);
		return true;
	}
	if (!strcmp(w[0], "scan") && n <= 3) cmd_scan(w, n);
	else if (!strcmp(w[0], "lock") && (n == 2 || n == 3)) {
		int32_t khz;
		long pci = -1;
		if (!parse_khz(w[1], &khz) || (n == 3 && !parse_long(w[2], 0, 503, &pci))) {
			P("lock: give a frequency in MHz and an optional PCI 0..503, e.g. lock 2140 37\n");
			return true;
		}
		scan_lock(khz, (int)pci, g_stored ? 3 : CS_SHIFTS_WIDE);
	}
	else if (!strcmp(w[0], "nr") && n <= 2) cmd_nr(w, n);
	else if (!strcmp(w[0], "xtal")) cmd_xtal(w, n);
	else if (!strcmp(w[0], "selftest")) scan_selftest();
	else if (!strcmp(w[0], "diag") && n == 2) { /* one raster point, every step printed; the crystal is not stored */
		int32_t k;
		if (!parse_khz(w[1], &k)) {
			P("diag: give a frequency in MHz, e.g. diag 2140\n");
			return true;
		}
		const int32_t r[1][2] = {{k, k}};
		scan_diag = 1;
		P("diag: ppb %ld\n", (long)esp_sdr_get_freq_corr_ppb());
		g_n = scan_run(r, 1, 100, CS_SHIFTS_WIDE, g_cells, SCAN_CELLS_MAX);
		scan_diag = 0;
		scan_print(g_cells, g_n);
	}
	else if (!strcmp(w[0], "gain") && n == 2) {
		long v;
		if (!parse_long(w[1], ESP_SDR_RX_GAIN_AUTO, 1000, &v)) {
			P("gain: give an index into the radio's gain table, or -1 for AGC\n");
			return true;
		}
		P("gain %s: %d\n", w[1], esp_sdr_rx_set_gain((int)v));
	}
	else if (!strcmp(w[0], "ppb") && n == 2) {
		long v;
		if (!parse_long(w[1], -ESP_SDR_FREQ_CORR_MAX_PPB, ESP_SDR_FREQ_CORR_MAX_PPB, &v)) {
			P("ppb: give a correction in ppb, within +-%d\n", ESP_SDR_FREQ_CORR_MAX_PPB);
			return true;
		}
		P("ppb %s: %d\n", w[1], esp_sdr_set_freq_corr_ppb((int)v));
	}
	else if (!strcmp(w[0], "heap"))
		P("heap int_free=%u int_min=%u int_largest=%u psram_free=%u stack_unused=%u\n",
		  (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
		  (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
		  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
		  (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM), (unsigned)uxTaskGetStackHighWaterMark(NULL));
	else return false;
	return true;
}

static int no_sim(const char *hex, size_t len) { (void)hex; (void)len; return -1; }
static bool sim_none(void) { return false; }
static const char *sim_clear(void) { return "no SIM in this firmware"; }

static void scan_task(void *arg)
{
	(void)arg;
	P("cell_scan %s idf %s reset=%d (receive only)\n", build_stamp, IDF_VER, (int)esp_reset_reason());
	int32_t ppb = 0;
	g_stored = board_xtal_load(&ppb) == 0;
	/* Reserve the 27 KB PUSCH/MIB arena now, on the fresh heap: the S3's internal DRAM fragments after
	 * esp_sdr_init() and the arena's lazy init (first MIB decode) would then fail to find a contiguous block. */
	int rc = pusch_arena_init();
	if (rc != 0) P("cell_scan: MIB arena reserve failed\n");
	if (rc == 0) rc = esp_sdr_set_freq_corr_ppb(ppb);
	if (rc == 0) rc = esp_sdr_init();
	/* About 21 MHz wide: a 20 MHz cell passes. At 0 (69 MHz) carriers 16 and 32 MHz away fold onto the PBCH. */
	if (rc == 0) rc = esp_sdr_rx_set_lpf(32);
	if (rc == 0) rc = esp_sdr_rx_set_gain(75); /* 40 misses weak cells on a PCB antenna; with a strong or cabled cell use `gain 40` */
	if (rc == 0) rc = scan_init(NULL);
	g_start_rc = rc;
	if (rc != 0) P("cell_scan: start failed (%d)\n", rc);
	else P("cell_scan: ready; crystal %ld ppb (%s). Commands: scan [band | from to], nr [band | MHz], lock <MHz> [PCI], "
	       "xtal [set <ppb> | clear], selftest, diag <MHz>; reports: scan json|jsonl|csv|summary|share, "
	       "nr json|jsonl|csv|share\n",
	       (long)ppb, g_stored ? "stored" : "not measured yet");
	static const struct lab_shell shell = {build_stamp, no_sim, sim_none, sim_clear, run};
	lab_shell_run(&shell);
}

void app_main(void)
{
	sdr_os_init();
	esp_log_set_vprintf(sdr_console_vprintf);
	if (xTaskCreatePinnedToCore(scan_task, "scan", 16384, NULL, 5, NULL, SCAN_CORE) != pdPASS)
		P("cell_scan: no memory for the task\n");
}
