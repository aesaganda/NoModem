# Scan report tool

`scripts/scan_report.py` is a host-side, standard-library-only Python tool for the **receive-only cell scanner**
(`apps/cell_scan`). It reads the JSON lines the board prints (or the pure JSONL of `scan jsonl`), then summarises,
filters, exports, compares and redacts scans on a PC. No board, no radio, no network.

The scanner itself can already produce a privacy-safe copy with `scan share` / `nr share` (see
[Getting started](getting-started.md#with-just-a-board-the-cell-scanner)). This tool handles saved logs: several
files at once, diffs between two scans, and exports for issue reports or spreadsheets.

## Getting the input

On the board console:

| Command | What to save |
|---|---|
| `scan jsonl` | Pure JSONL of the last LTE scan (one object per line) |
| `scan json` | Same objects, each prefixed with `JSON ` (also printed by `scan`) |
| `scan csv` | RFC-4180 CSV of the last LTE scan |
| `scan summary` | Human summary plus one `{"type":"summary"}` JSON line |
| `nr jsonl` | Pure JSONL of the last 5G NR scan |
| `nr json` | Prefixed JSON lines of the last NR scan (as printed by `nr`) |
| `scan share jsonl` / `nr share jsonl` | Redacted JSONL: safe to paste into an issue |

The tool accepts both pure JSONL and console logs that contain `JSON {...}` lines. Human tables, boot banners and
other console noise are ignored by default; `--strict` turns any such line into an error. A line starting with `{`
or containing `JSON` followed by whitespace and `{` must parse as a known record; malformed input exits non-zero.
One record per line; pretty-printed multi-line JSON is not supported.

> **Privacy:** a scan locates you. Before posting, use `scan share` on the board or `redact` below. Hiding PLMN,
> TAC and cell identity is necessary, not sufficient: frequencies, PCIs and timing still describe where and when the
> scan was made. Redaction is not anonymity.

## Commands

All commands read from files given as positional arguments or from stdin when omitted / `-`. Exit status is `0` on
success, `1` for unreadable or malformed input, `2` for usage errors. `compare` returns `0` even when differences
are found.

### `summary` — what did this scan see?

```sh
python3 scripts/scan_report.py summary scan.log
```

Prints per-RAT cell counts, bands, MIB and SIB1 decode counts, distinct PLMN identities and built-in operator names,
the strongest cells by signal and by SNR, and the `type=summary` totals (points, skipped/unreachable/uncaptured,
seconds, crystal, stage times) when the log contains them. `--top N` changes the ranking length (default 3);
`--redact` hides PLMN identities and operator names while keeping frequencies, PCIs and signal figures.

### `cells` — filter and export

```sh
python3 scripts/scan_report.py cells --rat nr --sib1 scan.jsonl
python3 scripts/scan_report.py cells --rat lte --operator turkcell --sort snr --format csv scan.jsonl
python3 scripts/scan_report.py cells --min-signal -25 --format markdown scan.jsonl
python3 scripts/scan_report.py cells --redact --format jsonl scan.jsonl > shared.jsonl
```

Filters combine with AND:

| Option | Keeps cells that... |
|---|---|
| `--rat lte\|nr` | belong to one radio access technology |
| `--band N` | are on that band number |
| `--operator TEXT` | list a PLMN or NR operator name containing `TEXT` (case-insensitive); redacted/SIB1-less cells match nothing |
| `--min-snr DB` / `--min-signal DB` | have SNR / signal at least `DB` (inclusive; both are relative, uncalibrated values) |
| `--sib1` / `--no-sib1` | did / did not decode SIB1 (LTE `sib1=true`; NR `sib1_state="ok"`) |

Sorting: `--sort signal|snr|mhz|band|pci|rat` (default `signal`, strongest first for signal/SNR, ascending for the
rest); `--reverse` flips the direction. Formats: `table` (default), `jsonl` (full records, unknown fields and order
preserved; summary records omitted), `csv` (normalised columns), `markdown`. `--redact` filters on the original
values first, then strips identifying fields from the output.

### `compare` — what changed between two scans?

```sh
python3 scripts/scan_report.py compare old.jsonl new.jsonl
python3 scripts/scan_report.py compare old.jsonl new.jsonl --format markdown > diff.md
```

Cells match one-to-one when type, band and PCI are equal and the frequencies are within `--tolerance MHZ` (default
`1.0`, inclusive). Pairs are chosen nearest-first. The report lists added, removed and changed cells; "changed"
covers `signal_db`, `snr_db`, SIB1 state, operator/PLMN, TAC, cell identity/NCI and `barred`. A pure frequency shift
within tolerance does not count as changed. `--redact` compares and reports only non-identifying fields. JSON output
(`--format json`) contains `counts`, `added`, `removed` and `changed` (each with `old`, `new`, `delta_mhz`,
`changes`).

### `redact` — make a scan safe to share

```sh
python3 scripts/scan_report.py redact scan.log > scan.redacted.jsonl
```

Writes pure JSONL in input order. For LTE and NR cells it removes `plmn`, `tac`, `cell_id`, `nci`, `operator`,
`operator_reserved` and `reserved_other` (recursively, at any depth), adds `"redacted":true`, and keeps safe fields:
frequency, PCI, band, RAT, width/ports, SIB1 state/bytes, `barred`, TDD settings, signal, SNR and crystal. Summary
records pass through. A self-check refuses to write if a sensitive key would remain. Run
`scripts/validate_scan_schema.py` on the result if you want to confirm the schema rules as well.

## Example

```sh
$ python3 scripts/scan_report.py summary scan.log
Scan report
  sources: 1
  records: 10 LTE, 3 NR, 0 summary
...
LTE: 10 cells
  bands (4): 0, 1, 3, 41
  MIB decoded: 9/10
  SIB1 decoded: 6/10
  PLMN operators (7): 262-01, ... 310-260

NR: 3 cells
  MIB decoded: 2/3
  SIB1 decoded: 1/3 (ok 1, unsupported 1)
  operator names (1): Turkcell
```

## Schemas and validation

The JSON records are documented by [scan-v2.json](schema/scan-v2.json) (LTE cells and the shared `summary` object)
and [nr-scan-v2.json](schema/nr-scan-v2.json) (5G NR cells, including SIB1 fields and redaction rules). They are
validated without the third-party `jsonschema` package:

```sh
python3 scripts/validate_scan_schema.py scan.jsonl scan_nr.jsonl
```

The validator is also run by `apps/cell_scan/tests/run.sh` on the host-test fixtures. Known limits: signal and SNR
are relative, post-correlation estimates, not dBm; the schema does not cover CSV output; `redact` removes
identifying fields but cannot make a scan anonymous.

## Tests

```sh
python3 scripts/tests/test_scan_report.py
python3 scripts/tests/test_validate_scan_schema.py
```

Both suites use synthetic fixtures and need only Python 3.
