/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* cell_scan: pure-C scan report formatting (human table, JSON lines, CSV, summary). No ESP-IDF dependencies.
 * signal_db is a relative dBFS-like level and snr_db is post-correlation; neither is dBm. */
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "bands.h"
#include "nr_sib1_rx.h"
#include "plmn_names.h"
#include "scan.h"
#include "scan_report.h"

enum { report_buf_size = 1024 };

struct report_buf {
	char buf[report_buf_size + 1];
	size_t len;
	scan_report_out out;
	void *ctx;
};

static void report_flush(struct report_buf *b)
{
	if (!b->len) return;
	b->buf[b->len] = 0;
	b->out(b->ctx, b->buf);
	b->len = 0;
}

static void report_puts(struct report_buf *b, const char *s)
{
	while (*s) {
		if (b->len == report_buf_size) report_flush(b);
		b->buf[b->len++] = *s++;
	}
}

static void report_putc(struct report_buf *b, char c)
{
	if (b->len == report_buf_size) report_flush(b);
	b->buf[b->len++] = c;
}

void scan_report_buf_write(void *ctx, const char *s)
{
	struct scan_report_buf *b = ctx;
	if (!b || !b->buf || b->cap == 0 || !s) return;
	if (b->len > b->cap - 1) b->len = b->cap - 1;
	const size_t room = b->cap - 1 - b->len;
	const size_t n = strlen(s);
	const size_t take = n < room ? n : room;
	memcpy(b->buf + b->len, s, take);
	b->len += take;
	b->buf[b->len] = 0;
}

/* JSON numbers must be finite: replace NaN/Inf with 0. */
static double finite_or_zero(double v)
{
	return isfinite(v) ? v : 0.0;
}

/* LTE: SIB1's band, or the frequency's (no SIB1, or SIB1's 64: a band above 64). */
static int band_of(const struct cell *c)
{
	if (c->sib1 && c->si.band < 64) return c->si.band;
	if (c->layout >= CS_TDD_NORMAL) return scan_band_tdd(c->khz);
	return c->band;
}

static void format_plmns(const struct cell *c, char *s, size_t size)
{
	size_t at = 0;
	s[0] = 0;
	if (!c->sib1) return;
	for (int i = 0; i < c->si.nplmn && i < 6 && at + 12 < size; i++)
		at += (size_t)snprintf(s + at, size - at, "%s%03d-%0*d", i ? " " : "", c->si.plmn[i].mcc,
				       c->si.plmn[i].mnc_digits, c->si.plmn[i].mnc);
}

static void json_string(struct report_buf *b, const char *s)
{
	report_putc(b, '"');
	for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
		if (*p == '"' || *p == '\\') {
			report_putc(b, '\\');
			report_putc(b, (char)*p);
		} else if (*p == '\b') {
			report_puts(b, "\\b");
		} else if (*p == '\f') {
			report_puts(b, "\\f");
		} else if (*p == '\n') {
			report_puts(b, "\\n");
		} else if (*p == '\r') {
			report_puts(b, "\\r");
		} else if (*p == '\t') {
			report_puts(b, "\\t");
		} else if (*p < 0x20 || *p == 0x7f) {
			char esc[8];
			snprintf(esc, sizeof(esc), "\\u%04x", (unsigned)*p);
			report_puts(b, esc);
		} else {
			report_putc(b, (char)*p);
		}
	}
	report_putc(b, '"');
}

void scan_report_json_string(const char *s, scan_report_out out, void *ctx)
{
	struct report_buf b = {.out = out, .ctx = ctx};
	json_string(&b, s ? s : "");
	report_flush(&b);
}

static bool csv_needs_quotes(const char *s)
{
	for (; *s; s++)
		if (*s == ',' || *s == '"' || *s == '\r' || *s == '\n') return true;
	return false;
}

static void csv_field_buf(struct report_buf *b, const char *s)
{
	if (!s) s = "";
	if (!csv_needs_quotes(s)) {
		report_puts(b, s);
		return;
	}
	report_putc(b, '"');
	for (; *s; s++) {
		if (*s == '"') report_putc(b, '"');
		report_putc(b, *s);
	}
	report_putc(b, '"');
}

void scan_report_csv_field(const char *s, scan_report_out out, void *ctx)
{
	struct report_buf b = {.out = out, .ctx = ctx};
	csv_field_buf(&b, s ? s : "");
	report_flush(&b);
}

static void csv_add(struct report_buf *b, bool *first, const char *s)
{
	if (!*first) report_putc(b, ',');
	*first = false;
	csv_field_buf(b, s);
}

static void format_details(const struct cell *c, bool redact, char *details, size_t size)
{
	details[0] = 0;
	if (c->layout == CS_TDD_EXT) {
		snprintf(details, size, "TDD extended CP: not supported");
	} else if (c->layout == CS_FDD_EXT) {
		snprintf(details, size, "extended CP: not supported");
	} else if (!c->nprb) {
		snprintf(details, size, "no MIB (weak?)");
	} else if (c->sib1) {
		char p[96], tdd[40] = "";
		if (c->si.tdd_config >= 0)
			snprintf(tdd, sizeof(tdd), " TDD config %d/%d", c->si.tdd_config, c->si.tdd_ssp);
		if (redact) {
			snprintf(details, size, "PLMN hidden TAC hidden cell hidden%s%s", c->si.barred ? " barred" : "",
				 tdd);
		} else {
			format_plmns(c, p, sizeof(p));
			snprintf(details, size, "PLMN %s TAC %u cell %u%s%s", p, c->si.tac, c->si.cell_id,
				 c->si.barred ? " barred" : "", tdd);
		}
	} else if (c->sib1_no_mem) {
		snprintf(details, size, "details: SIB1 needs more memory (15/20 MHz cells need PSRAM)");
	} else {
		snprintf(details, size, "no SIB1 (weak?)");
	}
}

void scan_report_table(const struct cell *c, int n, const struct scan_report_opts *opts, scan_report_out out, void *ctx)
{
	struct report_buf b = {.out = out, .ctx = ctx};
	const bool redact = opts && opts->redact;
	report_puts(&b, "\n   MHz   band  PCI  type  width   ports  signal (dB, relative)  SNR (dB)  details\n");
	for (int i = 0; c && i < n; i++) {
		const struct cell *x = &c[i];
		char details[256], width[24] = "-", ports[2] = "-", tmp[512];
		format_details(x, redact, details, sizeof(details));
		if (x->nprb) snprintf(width, sizeof(width), "%g MHz", x->nprb == 6 ? 1.4 : x->nprb / 5.0);
		if (x->nprb) {
			ports[0] = (char)('0' + x->ports);
			ports[1] = 0;
		}
		snprintf(tmp, sizeof(tmp), "%6ld.%ld %4d  %3d  %-4s  %-7s %5s  %21.1f  %8.1f  %s\n",
			 (long)(x->khz / 1000), (long)(x->khz % 1000 / 100), band_of(x), x->pci,
			 x->layout >= CS_TDD_NORMAL ? "TDD" : "FDD", width, ports, finite_or_zero(x->signal_db),
			 finite_or_zero(x->snr_db), details);
		report_puts(&b, tmp);
	}
	report_puts(&b, "\n");
	report_flush(&b);
}

void scan_report_json_lines(const struct cell *c, int n, bool prefix, const struct scan_report_opts *opts,
			    scan_report_out out, void *ctx)
{
	struct report_buf b = {.out = out, .ctx = ctx};
	const bool redact = opts && opts->redact;
	for (int i = 0; c && i < n; i++) {
		const struct cell *x = &c[i];
		char tmp[128];
		if (prefix) report_puts(&b, "JSON ");
		report_puts(&b, "{\"type\":\"lte\",\"mhz\":");
		snprintf(tmp, sizeof(tmp), "%ld.%ld", (long)(x->khz / 1000), (long)(x->khz % 1000 / 100));
		report_puts(&b, tmp);
		snprintf(tmp, sizeof(tmp), ",\"band\":%d,\"pci\":%d,\"duplex\":\"%s\",\"cp\":\"%s\"", band_of(x), x->pci,
			 x->layout >= CS_TDD_NORMAL ? "TDD" : "FDD", x->layout % 2 ? "extended" : "normal");
		report_puts(&b, tmp);
		snprintf(tmp, sizeof(tmp), ",\"signal_db\":%.1f,\"snr_db\":%.1f", finite_or_zero(x->signal_db),
			 finite_or_zero(x->snr_db));
		report_puts(&b, tmp);
		snprintf(tmp, sizeof(tmp), ",\"sib1\":%s,\"weak\":%s", x->sib1 ? "true" : "false",
			 x->weak ? "true" : "false");
		report_puts(&b, tmp);
		snprintf(tmp, sizeof(tmp), ",\"sss\":%.3f", finite_or_zero(x->sss));
		report_puts(&b, tmp);
		if (x->nprb) {
			snprintf(tmp, sizeof(tmp), ",\"prb\":%d,\"ports\":%d,\"offset_hz\":%.0f,\"xtal_ppb\":%ld",
				 x->nprb, x->ports, finite_or_zero(x->cfo_hz), (long)x->ppb);
			report_puts(&b, tmp);
		}
		if (x->sib1) {
			if (!redact) {
				report_puts(&b, ",\"plmn\":[");
				for (int j = 0; j < x->si.nplmn && j < 6; j++) {
					char plmn[32];
					if (j) report_putc(&b, ',');
					snprintf(plmn, sizeof(plmn), "%03d-%0*d", x->si.plmn[j].mcc,
						 x->si.plmn[j].mnc_digits, x->si.plmn[j].mnc);
					json_string(&b, plmn);
				}
				report_putc(&b, ']');
				snprintf(tmp, sizeof(tmp), ",\"tac\":%u,\"cell_id\":%u", x->si.tac, x->si.cell_id);
				report_puts(&b, tmp);
			}
			snprintf(tmp, sizeof(tmp), ",\"barred\":%s", x->si.barred ? "true" : "false");
			report_puts(&b, tmp);
			if (x->si.tdd_config >= 0) {
				snprintf(tmp, sizeof(tmp), ",\"tdd_config\":%d,\"tdd_ssp\":%d,\"tdd_special\":%d",
					 x->si.tdd_config, x->si.tdd_ssp, x->si.tdd_ssp);
				report_puts(&b, tmp);
			}
		}
		if (redact) report_puts(&b, ",\"redacted\":true");
		report_puts(&b, "}\n");
	}
	report_flush(&b);
}

void scan_report_cells(const struct cell *c, int n, const struct scan_report_opts *opts, scan_report_out out, void *ctx)
{
	scan_report_table(c, n, opts, out, ctx);
	scan_report_json_lines(c, n, true, opts, out, ctx);
}

const char *scan_report_csv_header(void)
{
	return "type,mhz,band,pci,duplex,cp,prb,ports,signal_db,snr_db,offset_hz,xtal_ppb,sib1,weak,sss,plmn,"
	       "tac,cell_id,barred,tdd_config,tdd_ssp,tdd_special\r\n";
}

void scan_report_csv_rows(const struct cell *c, int n, scan_report_out out, void *ctx)
{
	struct report_buf b = {.out = out, .ctx = ctx};
	for (int i = 0; i < n; i++) {
		const struct cell *x = &c[i];
		char tmp[128], plmn[128];
		bool first = true;
		csv_add(&b, &first, "lte");
		snprintf(tmp, sizeof(tmp), "%ld.%ld", (long)(x->khz / 1000), (long)(x->khz % 1000 / 100));
		csv_add(&b, &first, tmp);
		snprintf(tmp, sizeof(tmp), "%d", band_of(x));
		csv_add(&b, &first, tmp);
		snprintf(tmp, sizeof(tmp), "%d", x->pci);
		csv_add(&b, &first, tmp);
		csv_add(&b, &first, x->layout >= CS_TDD_NORMAL ? "TDD" : "FDD");
		csv_add(&b, &first, x->layout % 2 ? "extended" : "normal");
		if (x->nprb) snprintf(tmp, sizeof(tmp), "%d", x->nprb);
		else tmp[0] = 0;
		csv_add(&b, &first, tmp);
		if (x->nprb) snprintf(tmp, sizeof(tmp), "%d", x->ports);
		else tmp[0] = 0;
		csv_add(&b, &first, tmp);
		snprintf(tmp, sizeof(tmp), "%.1f", finite_or_zero(x->signal_db));
		csv_add(&b, &first, tmp);
		snprintf(tmp, sizeof(tmp), "%.1f", finite_or_zero(x->snr_db));
		csv_add(&b, &first, tmp);
		if (x->nprb) snprintf(tmp, sizeof(tmp), "%.0f", finite_or_zero(x->cfo_hz));
		else tmp[0] = 0;
		csv_add(&b, &first, tmp);
		if (x->nprb) snprintf(tmp, sizeof(tmp), "%ld", (long)x->ppb);
		else tmp[0] = 0;
		csv_add(&b, &first, tmp);
		csv_add(&b, &first, x->sib1 ? "true" : "false");
		csv_add(&b, &first, x->weak ? "true" : "false");
		snprintf(tmp, sizeof(tmp), "%.3f", finite_or_zero(x->sss));
		csv_add(&b, &first, tmp);
		if (x->sib1) format_plmns(x, plmn, sizeof(plmn));
		else plmn[0] = 0;
		csv_add(&b, &first, plmn);
		if (x->sib1) snprintf(tmp, sizeof(tmp), "%u", x->si.tac);
		else tmp[0] = 0;
		csv_add(&b, &first, tmp);
		if (x->sib1) snprintf(tmp, sizeof(tmp), "%u", x->si.cell_id);
		else tmp[0] = 0;
		csv_add(&b, &first, tmp);
		if (x->sib1) csv_add(&b, &first, x->si.barred ? "true" : "false");
		else csv_add(&b, &first, "");
		const bool tdd = x->sib1 && x->si.tdd_config >= 0;
		if (tdd) snprintf(tmp, sizeof(tmp), "%d", x->si.tdd_config);
		else tmp[0] = 0;
		csv_add(&b, &first, tmp);
		if (tdd) snprintf(tmp, sizeof(tmp), "%d", x->si.tdd_ssp);
		else tmp[0] = 0;
		csv_add(&b, &first, tmp);
		csv_add(&b, &first, tmp);
		report_puts(&b, "\r\n");
	}
	report_flush(&b);
}

static const struct nr_sib1_result *sib1_at(const struct nr_sib1_result *s, int i)
{
	return s ? &s[i] : NULL;
}

static const char *nr_sib1_state_name(enum nr_sib1_state s)
{
	switch (s) {
	case NR_SIB1_OK: return "ok";
	case NR_SIB1_UNSUPPORTED: return "unsupported";
	case NR_SIB1_NOMEM: return "no_memory";
	case NR_SIB1_FAILED: return "not_read";
	default: return "not_tried";
	}
}

/* The first listed PLMN with a built-in name (the broadcast PLMN is always printed next to it). */
static const char *nr_sib1_operator(const struct nr_sib1 *s)
{
	for (int i = 0; i < s->nplmn; i++) {
		const char *name = plmn_operator_name(s->plmns[i].mcc, s->plmns[i].mnc, s->plmns[i].mnc_digits);
		if (name) return name;
	}
	return NULL;
}

static void nr_format_plmns(const struct nr_sib1 *s, char separator, char *out, size_t size)
{
	size_t at = 0;
	out[0] = 0;
	for (int i = 0; i < s->nplmn && at + 16 < size; i++)
		at += (size_t)snprintf(out + at, size - at, "%s%03d%c%0*d", i ? " " : "", s->plmns[i].mcc, separator,
				       s->plmns[i].mnc_digits, s->plmns[i].mnc);
}

void nr_report_table(const struct nr_found *f, const struct nr_sib1_result *sib1, int n,
		     const struct scan_report_opts *opts, scan_report_out out, void *ctx)
{
	struct report_buf b = {.out = out, .ctx = ctx};
	const bool redact = opts && opts->redact;
	report_puts(&b, "\n    SSB MHz  band  PCI  SCS  beam  signal (dB, relative)  SNR (dB)  offset (Hz)  MIB\n");
	for (int i = 0; f && i < n; i++) {
		const struct nr_found *x = &f[i];
		const struct nr_cell *c = &x->c;
		const struct nr_sib1_result *r = sib1_at(sib1, i);
		char tmp[256];
		const long frac = x->khz % 1000 < 0 ? -(long)(x->khz % 1000) : (long)(x->khz % 1000);
		snprintf(tmp, sizeof(tmp), "%7ld.%03ld  %4d %4d  %3d  %4d  %21.1f  %8.1f  %11.0f  ",
			 (long)(x->khz / 1000), frac, x->band, c->pci, 15 * x->u, c->mib ? c->ssb : -1,
			 finite_or_zero(c->signal_db), finite_or_zero(c->snr_db), finite_or_zero(c->cfo_hz));
		report_puts(&b, tmp);
		if (c->mib) {
			snprintf(tmp, sizeof(tmp), "SFN %d, SIB1 %s, k_SSB %d, CORESET0 %d, SS0 %d%s", c->sfn,
				 c->kssb > 23 ? "none" : c->scs == 30 ? "30 kHz" : "15 kHz", c->kssb, c->coreset0,
				 c->ss0, c->barred ? ", barred" : "");
			report_puts(&b, tmp);
			if (r && r->state == NR_SIB1_OK) {
				if (redact) {
					report_puts(&b, ", PLMN hidden, TAC hidden, NCI hidden");
				} else {
					char plmn[128];
					nr_format_plmns(&r->sib, '/', plmn, sizeof(plmn));
					snprintf(tmp, sizeof(tmp), ", PLMN %s, TAC %u, NCI %llu", plmn,
						 (unsigned)r->sib.tac, (unsigned long long)r->sib.nci);
					report_puts(&b, tmp);
					const char *op = nr_sib1_operator(&r->sib);
					if (op) {
						report_puts(&b, ", operator ");
						report_puts(&b, op);
					}
					if (r->sib.reserved_other) report_puts(&b, ", reserved for other use");
					if (r->sib.reserved) report_puts(&b, ", reserved for operator");
				}
			} else if (r && r->state == NR_SIB1_UNSUPPORTED) {
				report_puts(&b, ", SIB1: not supported here");
			} else if (r && r->state == NR_SIB1_NOMEM) {
				report_puts(&b, ", SIB1: no memory");
			} else if (r && r->state == NR_SIB1_FAILED) {
				report_puts(&b, ", SIB1: not read");
			}
		} else {
			report_puts(&b, "none (weak?)");
		}
		for (int j = 0; f && j < n; j++) { /* the capture at 16 MS/s folds a strong cell 48 MHz away onto a raster point */
			const int64_t d = (int64_t)f[j].khz - x->khz;
			if ((d == 48000 || d == -48000) && f[j].c.pci == c->pci &&
			    finite_or_zero(f[j].c.signal_db) > finite_or_zero(c->signal_db)) {
				snprintf(tmp, sizeof(tmp), "; a copy of %ld MHz?", (long)(f[j].khz / 1000));
				report_puts(&b, tmp);
			}
		}
		report_putc(&b, '\n');
	}
	report_flush(&b);
}

void nr_report_json_lines(const struct nr_found *f, const struct nr_sib1_result *sib1, int n, bool prefix,
			  const struct scan_report_opts *opts, scan_report_out out, void *ctx)
{
	struct report_buf b = {.out = out, .ctx = ctx};
	const bool redact = opts && opts->redact;
	for (int i = 0; f && i < n; i++) {
		const struct nr_found *x = &f[i];
		const struct nr_cell *c = &x->c;
		const struct nr_sib1_result *r = sib1_at(sib1, i);
		char tmp[256];
		const long frac = x->khz % 1000 < 0 ? -(long)(x->khz % 1000) : (long)(x->khz % 1000);
		if (prefix) report_puts(&b, "JSON ");
		report_puts(&b, "{\"type\":\"nr\",\"mhz\":");
		snprintf(tmp, sizeof(tmp), "%ld.%03ld", (long)(x->khz / 1000), frac);
		report_puts(&b, tmp);
		snprintf(tmp, sizeof(tmp), ",\"band\":%d,\"u\":%d,\"scs_khz\":%d,\"pci\":%d,\"mib\":%s", x->band, x->u,
			 15 * x->u, c->pci, c->mib ? "true" : "false");
		report_puts(&b, tmp);
		if (c->mib) {
			snprintf(tmp, sizeof(tmp),
				 ",\"ssb\":%d,\"sfn\":%d,\"half\":%d,\"kssb\":%d,\"sib1_present\":%s,\"sib1_scs\":%d,"
				 "\"dmrs\":%d,\"coreset0\":%d,\"ss0\":%d,\"barred\":%s",
				 c->ssb, c->sfn, c->half, c->kssb, c->kssb <= 23 ? "true" : "false", c->scs, c->dmrs,
				 c->coreset0, c->ss0, c->barred ? "true" : "false");
			report_puts(&b, tmp);
			if (r && r->state != NR_SIB1_NOT_TRIED) {
				snprintf(tmp, sizeof(tmp), ",\"sib1_state\":\"%s\"", nr_sib1_state_name(r->state));
				report_puts(&b, tmp);
			}
			if (r && r->state == NR_SIB1_OK) {
				snprintf(tmp, sizeof(tmp), ",\"sib1_bytes\":%d", r->bytes);
				report_puts(&b, tmp);
				if (!redact) {
					report_puts(&b, ",\"plmn\":[");
					for (int j = 0; j < r->sib.nplmn; j++) {
						char plmn[32];
						if (j) report_putc(&b, ',');
						snprintf(plmn, sizeof(plmn), "%03d-%0*d", r->sib.plmns[j].mcc,
							 r->sib.plmns[j].mnc_digits, r->sib.plmns[j].mnc);
						json_string(&b, plmn);
					}
					report_putc(&b, ']');
					snprintf(tmp, sizeof(tmp),
						 ",\"tac\":%u,\"nci\":%llu,\"operator_reserved\":%s,\"reserved_other\":%s",
						 (unsigned)r->sib.tac, (unsigned long long)r->sib.nci,
						 r->sib.reserved ? "true" : "false",
						 r->sib.reserved_other ? "true" : "false");
					report_puts(&b, tmp);
					const char *op = nr_sib1_operator(&r->sib);
					if (op) {
						report_puts(&b, ",\"operator\":");
						json_string(&b, op);
					}
				}
			}
		}
		snprintf(tmp, sizeof(tmp), ",\"sss\":%.3f,\"signal_db\":%.1f,\"snr_db\":%.1f,\"offset_hz\":%.0f",
			 finite_or_zero(c->sss), finite_or_zero(c->signal_db), finite_or_zero(c->snr_db),
			 finite_or_zero(c->cfo_hz));
		report_puts(&b, tmp);
		snprintf(tmp, sizeof(tmp), ",\"xtal_ppb\":%ld,\"hz\":%.1f", (long)x->ppb, finite_or_zero(x->hz));
		report_puts(&b, tmp);
		if (redact) report_puts(&b, ",\"redacted\":true");
		report_puts(&b, "}\n");
	}
	report_flush(&b);
}

void nr_report_cells(const struct nr_found *f, const struct nr_sib1_result *sib1, int n,
		     const struct scan_report_opts *opts, scan_report_out out, void *ctx)
{
	nr_report_table(f, sib1, n, opts, out, ctx);
	nr_report_json_lines(f, sib1, n, true, opts, out, ctx);
}

const char *nr_report_csv_header(void)
{
	return "type,mhz,band,u,scs_khz,pci,mib,ssb,sfn,half,kssb,sib1_present,sib1_scs,dmrs,coreset0,ss0,"
	       "barred,sib1_state,sib1_bytes,plmn,tac,nci,operator,operator_reserved,reserved_other,"
	       "sss,signal_db,snr_db,offset_hz,xtal_ppb,hz\r\n";
}

void nr_report_csv_rows(const struct nr_found *f, const struct nr_sib1_result *sib1, int n, scan_report_out out,
			void *ctx)
{
	struct report_buf b = {.out = out, .ctx = ctx};
	for (int i = 0; f && i < n; i++) {
		const struct nr_found *x = &f[i];
		const struct nr_cell *c = &x->c;
		const struct nr_sib1_result *r = sib1_at(sib1, i);
		const bool tried = c->mib && r && r->state != NR_SIB1_NOT_TRIED;
		const bool ok = c->mib && r && r->state == NR_SIB1_OK;
		char tmp[128], plmn[160];
		bool first = true;
		const long frac = x->khz % 1000 < 0 ? -(long)(x->khz % 1000) : (long)(x->khz % 1000);
		csv_add(&b, &first, "nr");
		snprintf(tmp, sizeof(tmp), "%ld.%03ld", (long)(x->khz / 1000), frac);
		csv_add(&b, &first, tmp);
		snprintf(tmp, sizeof(tmp), "%d", x->band);
		csv_add(&b, &first, tmp);
		snprintf(tmp, sizeof(tmp), "%d", x->u);
		csv_add(&b, &first, tmp);
		snprintf(tmp, sizeof(tmp), "%d", 15 * x->u);
		csv_add(&b, &first, tmp);
		snprintf(tmp, sizeof(tmp), "%d", c->pci);
		csv_add(&b, &first, tmp);
		csv_add(&b, &first, c->mib ? "true" : "false");
		if (c->mib) snprintf(tmp, sizeof(tmp), "%d", c->ssb);
		else tmp[0] = 0;
		csv_add(&b, &first, tmp);
		if (c->mib) snprintf(tmp, sizeof(tmp), "%d", c->sfn);
		else tmp[0] = 0;
		csv_add(&b, &first, tmp);
		if (c->mib) snprintf(tmp, sizeof(tmp), "%d", c->half);
		else tmp[0] = 0;
		csv_add(&b, &first, tmp);
		if (c->mib) snprintf(tmp, sizeof(tmp), "%d", c->kssb);
		else tmp[0] = 0;
		csv_add(&b, &first, tmp);
		if (c->mib) csv_add(&b, &first, c->kssb <= 23 ? "true" : "false");
		else csv_add(&b, &first, "");
		if (c->mib) snprintf(tmp, sizeof(tmp), "%d", c->scs);
		else tmp[0] = 0;
		csv_add(&b, &first, tmp);
		if (c->mib) snprintf(tmp, sizeof(tmp), "%d", c->dmrs);
		else tmp[0] = 0;
		csv_add(&b, &first, tmp);
		if (c->mib) snprintf(tmp, sizeof(tmp), "%d", c->coreset0);
		else tmp[0] = 0;
		csv_add(&b, &first, tmp);
		if (c->mib) snprintf(tmp, sizeof(tmp), "%d", c->ss0);
		else tmp[0] = 0;
		csv_add(&b, &first, tmp);
		if (c->mib) csv_add(&b, &first, c->barred ? "true" : "false");
		else csv_add(&b, &first, "");
		if (tried) csv_add(&b, &first, nr_sib1_state_name(r->state));
		else csv_add(&b, &first, "");
		if (ok) snprintf(tmp, sizeof(tmp), "%d", r->bytes);
		else tmp[0] = 0;
		csv_add(&b, &first, tmp);
		if (ok) nr_format_plmns(&r->sib, '-', plmn, sizeof(plmn));
		else plmn[0] = 0;
		csv_add(&b, &first, plmn);
		if (ok) snprintf(tmp, sizeof(tmp), "%u", (unsigned)r->sib.tac);
		else tmp[0] = 0;
		csv_add(&b, &first, tmp);
		if (ok) snprintf(tmp, sizeof(tmp), "%llu", (unsigned long long)r->sib.nci);
		else tmp[0] = 0;
		csv_add(&b, &first, tmp);
		csv_add(&b, &first, ok ? nr_sib1_operator(&r->sib) : NULL);
		if (ok) csv_add(&b, &first, r->sib.reserved ? "true" : "false");
		else csv_add(&b, &first, "");
		if (ok) csv_add(&b, &first, r->sib.reserved_other ? "true" : "false");
		else csv_add(&b, &first, "");
		snprintf(tmp, sizeof(tmp), "%.3f", finite_or_zero(c->sss));
		csv_add(&b, &first, tmp);
		snprintf(tmp, sizeof(tmp), "%.1f", finite_or_zero(c->signal_db));
		csv_add(&b, &first, tmp);
		snprintf(tmp, sizeof(tmp), "%.1f", finite_or_zero(c->snr_db));
		csv_add(&b, &first, tmp);
		snprintf(tmp, sizeof(tmp), "%.0f", finite_or_zero(c->cfo_hz));
		csv_add(&b, &first, tmp);
		snprintf(tmp, sizeof(tmp), "%ld", (long)x->ppb);
		csv_add(&b, &first, tmp);
		snprintf(tmp, sizeof(tmp), "%.1f", finite_or_zero(x->hz));
		csv_add(&b, &first, tmp);
		report_puts(&b, "\r\n");
	}
	report_flush(&b);
}

void scan_report_summary_json(const struct scan_summary *s, bool json_prefix, scan_report_out out, void *ctx)
{
	if (!s) return;
	struct report_buf b = {.out = out, .ctx = ctx};
	char tmp[256];
	if (json_prefix) report_puts(&b, "JSON ");
	snprintf(tmp, sizeof(tmp),
		 "{\"type\":\"summary\",\"points\":%d,\"skipped\":%d,\"unreachable\":%d,\"uncaptured\":%d,"
		 "\"cells\":%d,\"seconds\":%.2f",
		 s->points, s->skipped, s->unreachable, s->uncaptured, s->cells, finite_or_zero(s->seconds));
	report_puts(&b, tmp);
	if (s->has_xtal) {
		snprintf(tmp, sizeof(tmp), ",\"xtal_ppb\":%ld", (long)s->xtal_ppb);
		report_puts(&b, tmp);
	}
	if (s->has_stages) {
		snprintf(tmp, sizeof(tmp),
			 ",\"stages\":{\"capture_ms\":%.1f,\"search_ms\":%.1f,\"sss_ms\":%.1f,\"mib_ms\":%.1f,"
			 "\"sib1_ms\":%.1f}",
			 finite_or_zero(s->capture_ms), finite_or_zero(s->search_ms), finite_or_zero(s->sss_ms),
			 finite_or_zero(s->mib_ms), finite_or_zero(s->sib1_ms));
		report_puts(&b, tmp);
	}
	report_puts(&b, "}\n");
	report_flush(&b);
}

void scan_report_summary(const struct scan_summary *s, bool json_prefix, scan_report_out out, void *ctx)
{
	if (!s) return;
	struct report_buf b = {.out = out, .ctx = ctx};
	char tmp[256];
	snprintf(tmp, sizeof(tmp), "scan: %d cells, %d points (%d skipped, %d unreachable, %d uncaptured), %.1f s",
		 s->cells, s->points, s->skipped, s->unreachable, s->uncaptured, finite_or_zero(s->seconds));
	report_puts(&b, tmp);
	if (s->has_xtal)
		snprintf(tmp, sizeof(tmp), ", crystal %ld ppb\n", (long)s->xtal_ppb);
	else
		snprintf(tmp, sizeof(tmp), ", crystal not measured\n");
	report_puts(&b, tmp);
	if (s->has_stages) {
		snprintf(tmp, sizeof(tmp),
			 "scan: stages (ms): capture %.1f, search %.1f, sss %.1f, mib %.1f, sib1 %.1f\n",
			 finite_or_zero(s->capture_ms), finite_or_zero(s->search_ms), finite_or_zero(s->sss_ms),
			 finite_or_zero(s->mib_ms), finite_or_zero(s->sib1_ms));
		report_puts(&b, tmp);
	}
	report_flush(&b);
	scan_report_summary_json(s, json_prefix, out, ctx);
}
