/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* cell_scan: pure-C report formatting (human table, JSON lines, CSV, summary). No ESP-IDF dependencies.
 * The caller supplies a sink: void (*out)(void *ctx, const char *s). All functions are reentrant. */
#ifndef SCAN_REPORT_H_
#define SCAN_REPORT_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "scan.h"

/* Output callback: called with NUL-terminated text chunks (one line or less, except table headers). */
typedef void (*scan_report_out)(void *ctx, const char *s);

/* Formatting options shared by the human table and JSON lines. NULL means the defaults (full output).
 * redact: omit site-identifying data (operators/PLMN, TAC, cell identity/NCI) so a scan can be shared safely;
 *         JSON records carry "redacted":true and sensitive keys are absent, not zeroed. Frequencies, PCIs,
 *         bandwidth, signal and SNR stay. CSV output is never redacted. */
struct scan_report_opts {
	bool redact;
};

/* Buffer sink for scan_report_out: append to buf, always NUL-terminated, truncated at cap. */
struct scan_report_buf {
	char *buf;
	size_t cap, len;
};
void scan_report_buf_write(void *ctx, const char *s);

struct nr_sib1_result;

/* LTE cells (struct cell). */
/* The human table (same text scan.c's scan_print printed before its JSON lines). */
void scan_report_table(const struct cell *c, int n, const struct scan_report_opts *opts, scan_report_out out, void *ctx);
/* One JSON object per cell, valid JSONL. prefix: write "JSON " before each object (console mode); false: pure JSONL. */
void scan_report_json_lines(const struct cell *c, int n, bool prefix, const struct scan_report_opts *opts,
			    scan_report_out out, void *ctx);
/* Table then prefixed JSON lines: scan.c's scan_print() in one call. */
void scan_report_cells(const struct cell *c, int n, const struct scan_report_opts *opts, scan_report_out out, void *ctx);
/* RFC-4180 CSV: header and rows end in CRLF. Absent fields are empty. */
const char *scan_report_csv_header(void);
void scan_report_csv_rows(const struct cell *c, int n, scan_report_out out, void *ctx);
/* One RFC-4180 CSV field (quoted if it has a comma, quote, CR or LF). */
void scan_report_csv_field(const char *s, scan_report_out out, void *ctx);
/* One quoted JSON string, escaped and safe for JSONL (no raw control characters). */
void scan_report_json_string(const char *s, scan_report_out out, void *ctx);

/* 5G NR cells (struct nr_found). */
/* sib1: parallel array from nr_scan_sib1_all()/nr_scan_sib1(); may be NULL (treated as NOT_TRIED). */
void nr_report_table(const struct nr_found *f, const struct nr_sib1_result *sib1, int n,
		     const struct scan_report_opts *opts, scan_report_out out, void *ctx);
void nr_report_json_lines(const struct nr_found *f, const struct nr_sib1_result *sib1, int n, bool prefix,
			  const struct scan_report_opts *opts, scan_report_out out, void *ctx);
/* Table then prefixed JSON lines, like nr_scan's console output. */
void nr_report_cells(const struct nr_found *f, const struct nr_sib1_result *sib1, int n,
		     const struct scan_report_opts *opts, scan_report_out out, void *ctx);
const char *nr_report_csv_header(void);
void nr_report_csv_rows(const struct nr_found *f, const struct nr_sib1_result *sib1, int n, scan_report_out out,
			void *ctx);

/* Scan run summary: counts, wall time, crystal correction and optional per-stage totals (ms). */
struct scan_summary {
	int points, skipped, unreachable, uncaptured, cells;
	double seconds;
	bool has_xtal;		/* xtal_ppb is valid */
	int32_t xtal_ppb;
	bool has_stages;	/* the five stage totals below are valid */
	double capture_ms, search_ms, sss_ms, mib_ms, sib1_ms;
};
/* Human summary lines followed by a JSON summary line (type:"summary"); json_prefix adds "JSON ". */
void scan_report_summary(const struct scan_summary *s, bool json_prefix, scan_report_out out, void *ctx);
/* Only the JSON summary line (for JSONL output); json_prefix adds "JSON ". */
void scan_report_summary_json(const struct scan_summary *s, bool json_prefix, scan_report_out out, void *ctx);

#endif
