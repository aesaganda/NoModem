#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Summarize, filter, compare and redact cell_scan reports.

Host-side only; stdlib only; Python 3.8+.

Input is one JSON object per line, either bare (scan jsonl / nr scan jsonl) or
as the console output of cell_scan ("JSON {...}" lines, optionally with a log
prefix before the marker). A line is a record candidate when its first
non-whitespace character is "{" or when it contains "JSON" followed by
whitespace and "{". Console noise is ignored unless --strict is given; a
candidate that fails to parse, or a record with an unsupported type, is a
data error.
"""

import argparse
import contextlib
import csv
import io
import json
import math
import os
import re
import sys
from collections import Counter, defaultdict

PROG = "scan_report.py"
VERSION = "1.0.0"

EXIT_OK = 0
EXIT_DATA = 1
EXIT_USAGE = 2

RATS = ("lte", "nr")
RAT_RANK = {"lte": 0, "nr": 1}
RAT_LABEL = {"lte": "LTE", "nr": "NR"}
RECORD_TYPES = ("lte", "nr", "summary")

# Fields that identify an operator or a cell site. scan_report never needs them
# for signal/SNR analysis, so redacted output drops them recursively.
SENSITIVE_KEYS = frozenset((
    "plmn",
    "tac",
    "cell_id",
    "nci",
    "operator",
    "operator_reserved",
    "reserved_other",
))

STAGE_FIELDS = ("capture_ms", "search_ms", "sss_ms", "mib_ms", "sib1_ms")
STAGE_LABELS = {
    "capture_ms": "capture",
    "search_ms": "search",
    "sss_ms": "sss",
    "mib_ms": "mib",
    "sib1_ms": "sib1",
}
SIB1_STATE_ORDER = ("ok", "unsupported", "no_memory", "not_read", "not_tried")

# Fields compared by `compare`; a matched pair is "changed" if any differs.
CHANGE_FIELDS = (
    "signal_db",
    "snr_db",
    "sib1",
    "sib1_state",
    "operator",
    "plmn",
    "tac",
    "cell_id",
    "nci",
    "barred",
)

CSV_HEADERS = [
    "type",
    "mhz",
    "band",
    "pci",
    "signal_db",
    "snr_db",
    "sss",
    "mib",
    "sib1",
    "sib1_state",
    "operator",
    "plmn",
    "tac",
    "cell_id",
    "nci",
    "barred",
    "prb",
    "scs_khz",
    "weak",
    "offset_hz",
    "xtal_ppb",
    "redacted",
]

# Columns shown by the table and markdown renderers.
TABLE_COLUMNS = (
    ("type", "left"),
    ("MHz", "right"),
    ("band", "right"),
    ("PCI", "right"),
    ("signal_dB", "right"),
    ("SNR_dB", "right"),
    ("MIB", "left"),
    ("SIB1", "left"),
    ("sib1_state", "left"),
    ("operator/PLMN", "left"),
    ("TAC", "right"),
    ("cell_id/NCI", "right"),
    ("redacted", "left"),
)

COMPARE_TABLE_COLUMNS = (
    ("RAT", "left"),
    ("MHz", "right"),
    ("Band", "right"),
    ("PCI", "right"),
    ("Signal (dB)", "right"),
    ("SNR (dB)", "right"),
    ("SIB1", "left"),
    ("Operator/PLMN", "left"),
    ("Redacted", "left"),
)

# Input matching ###############################################################

_CONSOLE_MARKER_RE = re.compile(r"JSON[ \t]+")


class DataError(Exception):
    """Unreadable or malformed input (exit 1)."""


class UsageError(Exception):
    """Invalid option combination (exit 2)."""


def _reject_constant(token):
    raise ValueError("non-finite JSON number %r" % (token,))


_DECODER = json.JSONDecoder(parse_constant=_reject_constant)


def _os_error_text(exc):
    return getattr(exc, "strerror", None) or str(exc) or exc.__class__.__name__


def _iter_source_lines(path, stdin_stream):
    """Yield (source_name, line_number, raw_line) for one file or stdin."""
    if path is None or path == "-":
        name = "<stdin>"
        try:
            for lineno, raw in enumerate(stdin_stream, 1):
                if isinstance(raw, bytes):
                    raw = raw.decode("utf-8", "replace")
                elif not isinstance(raw, str):
                    raw = str(raw)
                yield name, lineno, raw
        except (OSError, UnicodeError) as exc:
            raise DataError("%s: cannot read: %s" % (name, _os_error_text(exc)))
        return
    name = os.fspath(path)
    if isinstance(name, bytes):
        name = name.decode("utf-8", "replace")
    try:
        with open(name, "rb") as handle:
            for lineno, raw in enumerate(handle, 1):
                yield name, lineno, raw.decode("utf-8", "replace")
    except OSError as exc:
        raise DataError("%s: cannot read: %s" % (name, _os_error_text(exc)))


def _extract_candidate(line):
    """Return the JSON object text for a record line, or None for console noise.

    A pure JSON record starts with "{". A console record contains "JSON"
    followed by spaces/tabs and "{". Lines starting with "[" are noise: a
    bracketed timestamp prefix is common in serial logs. JSON arrays are not
    record containers; --strict reports them as non-records.
    """
    stripped = line.strip()
    if stripped.startswith("{"):
        return stripped
    for match in _CONSOLE_MARKER_RE.finditer(line):
        rest = line[match.end():]
        if rest.startswith("{"):
            return rest.rstrip()
    return None


def _json_type_name(value):
    if value is None:
        return "null"
    if isinstance(value, bool):
        return "boolean"
    if isinstance(value, dict):
        return "object"
    if isinstance(value, list):
        return "array"
    if isinstance(value, str):
        return "string"
    if isinstance(value, (int, float)):
        return "number"
    return type(value).__name__


def _check_surrogates(value, where):
    """Reject unpaired surrogates so output can always be encoded as UTF-8."""
    if isinstance(value, str):
        if any(0xD800 <= ord(ch) <= 0xDFFF for ch in value):
            raise DataError("%s: JSON string contains an unpaired surrogate" % where)
    elif isinstance(value, dict):
        for key, item in value.items():
            _check_surrogates(key, where)
            _check_surrogates(item, where)
    elif isinstance(value, list):
        for item in value:
            _check_surrogates(item, where)


def _parse_record(candidate, where):
    try:
        obj, end = _DECODER.raw_decode(candidate)
    except json.JSONDecodeError as exc:
        raise DataError("%s: malformed JSON: %s (column %d)" % (where, exc.msg, exc.colno))
    except RecursionError:
        raise DataError("%s: malformed JSON: nesting is too deep" % where)
    except ValueError as exc:
        raise DataError("%s: malformed JSON: %s" % (where, exc or exc.__class__.__name__))
    if candidate[end:].strip():
        raise DataError("%s: malformed JSON: trailing characters after the record" % where)
    _check_surrogates(obj, where)
    return _validate_record(obj, where)


def parse_inputs(paths=None, stdin=None, strict=False):
    """Parse files (or stdin when paths is empty) into validated record dicts.

    `paths` may contain None or "-" for stdin. Summary, LTE and NR records are
    returned in input order. Records flagged redacted are scrubbed of sensitive
    fields immediately; redacted:true is authoritative.
    """
    if stdin is None:
        stdin = getattr(sys.stdin, "buffer", sys.stdin)
    if not paths:
        paths = [None]
    records = []
    for path in paths:
        if path is not None:
            path = os.fspath(path)
            if isinstance(path, bytes):
                path = path.decode("utf-8", "replace")
        for source, lineno, raw in _iter_source_lines(path, stdin):
            line = raw.rstrip("\r\n")
            if line.startswith("\ufeff"):
                line = line.lstrip("\ufeff")
            if not line.strip():
                continue
            where = "%s:%d" % (source, lineno)
            candidate = _extract_candidate(line)
            if candidate is None:
                if strict:
                    raise DataError("%s: not a JSON record (--strict)" % where)
                continue
            records.append(_parse_record(candidate, where))
    return records


# Validation ###################################################################


def _is_number(value):
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return False
    if isinstance(value, float) and not math.isfinite(value):
        return False
    return True


def _is_integer(value):
    return isinstance(value, int) and not isinstance(value, bool)


def _check_fields(obj, where, numbers=(), integers=(), booleans=(), strings=()):
    for key in numbers:
        if key in obj and not _is_number(obj[key]):
            raise DataError("%s: field '%s' must be a finite number" % (where, key))
    for key in integers:
        if key in obj and not _is_integer(obj[key]):
            raise DataError("%s: field '%s' must be an integer" % (where, key))
    for key in booleans:
        if key in obj and not isinstance(obj[key], bool):
            raise DataError("%s: field '%s' must be true or false" % (where, key))
    for key in strings:
        if key in obj and not isinstance(obj[key], str):
            raise DataError("%s: field '%s' must be a string" % (where, key))
    if "plmn" in obj:
        plmn = obj["plmn"]
        if not isinstance(plmn, list) or any(not isinstance(item, str) for item in plmn):
            raise DataError("%s: field 'plmn' must be an array of strings" % where)


def _require_fields(obj, keys, label, where):
    for key in keys:
        if key not in obj:
            raise DataError("%s: %s record is missing required field '%s'" % (where, label, key))


_LTE_REQUIRED = ("type", "mhz", "band", "pci", "signal_db", "snr_db", "sib1")
_NR_REQUIRED = ("type", "mhz", "band", "pci", "mib", "signal_db", "snr_db")
_SUMMARY_REQUIRED = ("type", "points", "skipped", "unreachable", "uncaptured", "cells", "seconds")


def _validate_lte(obj, where):
    _require_fields(obj, _LTE_REQUIRED, "LTE", where)
    _check_fields(
        obj,
        where,
        numbers=("mhz", "signal_db", "snr_db", "sss", "offset_hz"),
        integers=("band", "pci", "prb", "ports", "xtal_ppb", "tac", "cell_id",
                  "tdd_config", "tdd_ssp", "tdd_special"),
        booleans=("sib1", "weak", "barred", "redacted"),
        strings=("duplex", "cp"),
    )


def _validate_nr(obj, where):
    _require_fields(obj, _NR_REQUIRED, "NR", where)
    _check_fields(
        obj,
        where,
        numbers=("mhz", "signal_db", "snr_db", "sss", "offset_hz", "hz"),
        integers=("band", "pci", "u", "scs_khz", "ssb", "sfn", "half", "kssb", "sib1_scs",
                  "dmrs", "coreset0", "ss0", "sib1_bytes", "tac", "nci", "xtal_ppb"),
        booleans=("mib", "sib1_present", "barred", "redacted", "operator_reserved",
                  "reserved_other"),
        strings=("sib1_state", "operator"),
    )


def _validate_summary(obj, where):
    _require_fields(obj, _SUMMARY_REQUIRED, "summary", where)
    _check_fields(
        obj,
        where,
        numbers=("seconds",),
        integers=("points", "skipped", "unreachable", "uncaptured", "cells", "xtal_ppb"),
    )
    if "stages" in obj:
        stages = obj["stages"]
        if not isinstance(stages, dict):
            raise DataError("%s: field 'stages' must be an object" % where)
        for key in STAGE_FIELDS:
            if key not in stages:
                raise DataError("%s: summary stages is missing required field '%s'" % (where, key))
            if not _is_number(stages[key]):
                raise DataError("%s: summary stages field '%s' must be a finite number" % (where, key))


def _validate_record(obj, where):
    if not isinstance(obj, dict):
        raise DataError("%s: expected a JSON object record, got %s" % (where, _json_type_name(obj)))
    if "type" not in obj:
        raise DataError("%s: record is missing required field 'type'" % where)
    rtype = obj["type"]
    if not isinstance(rtype, str):
        raise DataError("%s: record 'type' must be a string, got %s" % (where, _json_type_name(rtype)))
    if rtype == "lte":
        _validate_lte(obj, where)
    elif rtype == "nr":
        _validate_nr(obj, where)
    elif rtype == "summary":
        _validate_summary(obj, where)
    else:
        raise DataError(
            "%s: unsupported record type %r (expected 'lte', 'nr' or 'summary')" % (where, rtype)
        )
    if rtype in RATS and obj.get("redacted") is True:
        # A record marked redacted must never carry identifying values through
        # this tool, even if a producer left them in by mistake.
        obj = _strip_sensitive(obj)
    return obj


# Redaction ####################################################################


def _strip_sensitive(value):
    """Return a copy without sensitive keys at any depth; keep all other fields."""
    if isinstance(value, dict):
        return {
            key: _strip_sensitive(item)
            for key, item in value.items()
            if key not in SENSITIVE_KEYS
        }
    if isinstance(value, list):
        return [_strip_sensitive(item) for item in value]
    return value


def redact_record(record):
    """Redact one LTE/NR record; summaries pass through (known sensitive keys dropped)."""
    cleaned = _strip_sensitive(record)
    if record.get("type") in RATS:
        cleaned["redacted"] = True
    return cleaned


def redact_records(records):
    return [redact_record(record) for record in records]


def _contains_sensitive_key(value):
    if isinstance(value, dict):
        for key, item in value.items():
            if key in SENSITIVE_KEYS or _contains_sensitive_key(item):
                return True
    elif isinstance(value, list):
        return any(_contains_sensitive_key(item) for item in value)
    return False


def _verify_redacted(records):
    """Fail closed if a redacted payload would still carry identifying fields."""
    for record in records:
        if _contains_sensitive_key(record):
            raise DataError("redaction self-check failed: a sensitive field would be written")
        if record.get("type") in RATS and record.get("redacted") is not True:
            raise DataError("redaction self-check failed: a cell record is not marked redacted")


# Small predicates and value views #############################################


def is_redacted(record):
    return record.get("redacted") is True


def mib_decoded(record):
    """LTE has no mib flag: prb is present exactly when a MIB was decoded."""
    if record["type"] == "lte":
        return "prb" in record
    return record.get("mib") is True


def sib1_decoded(record):
    """True when SIB1 was decoded: LTE sib1, or NR sib1_state == 'ok'."""
    if record["type"] == "lte":
        return record.get("sib1") is True
    return record.get("sib1_state") == "ok"


def plmn_list(record):
    if is_redacted(record):
        return []
    value = record.get("plmn")
    return list(value) if isinstance(value, list) else []


def operator_name(record):
    if is_redacted(record):
        return None
    value = record.get("operator")
    return value if isinstance(value, str) and value else None


def operator_match_values(record):
    values = list(plmn_list(record))
    name = operator_name(record)
    if name:
        values.append(name)
    return values


def _operator_matches(record, needle_casefolded):
    return any(needle_casefolded in value.casefold() for value in operator_match_values(record))


def format_mhz(record):
    if record["type"] == "lte":
        return "%.1f" % record["mhz"]
    return "%.3f" % record["mhz"]


def _yes_no(value):
    return "yes" if value else "no"


def _bool_csv(value):
    return "true" if value else "false"


_DISPLAY_TRANS = {code: " " for code in list(range(0x00, 0x20)) + list(range(0x7F, 0xA0))}
_DISPLAY_TRANS[0x2028] = " "
_DISPLAY_TRANS[0x2029] = " "


def _clean_text(value):
    """Single-line display text: replace control and line-separator characters."""
    return str(value).translate(_DISPLAY_TRANS)


def _md_escape(value):
    return _clean_text(value).replace("\\", "\\\\").replace("|", "\\|")


def _operator_text(record):
    name = operator_name(record)
    plmns = plmn_list(record)
    if name and plmns:
        return "%s (%s)" % (_clean_text(name), ", ".join(_clean_text(p) for p in plmns))
    if name:
        return _clean_text(name)
    if plmns:
        return ", ".join(_clean_text(p) for p in plmns)
    return "-"


# Cells: filtering, sorting, rendering #########################################


def filter_cells(cells, rat=None, band=None, operator=None, min_snr=None, min_signal=None, sib1=None):
    """Return cells passing every supplied filter (AND semantics).

    --min-snr/--min-signal are inclusive. The operator filter is a
    case-insensitive substring test against each PLMN and the NR operator name;
    records without operator data (including all redacted records) match nothing.
    """
    needle = operator.casefold() if operator is not None else None
    result = []
    for record in cells:
        if rat is not None and record["type"] != rat:
            continue
        if band is not None and record["band"] != band:
            continue
        if min_snr is not None and not (record["snr_db"] >= min_snr):
            continue
        if min_signal is not None and not (record["signal_db"] >= min_signal):
            continue
        if sib1 is not None and sib1_decoded(record) != sib1:
            continue
        if needle is not None and not _operator_matches(record, needle):
            continue
        result.append(record)
    return result


def sort_cells(cells, key="signal", reverse=False):
    """Sort deterministically.

    Default direction is strongest-first for signal/SNR and ascending for
    mhz/band/pci/rat; --reverse flips it. Ties are broken by RAT (LTE before
    NR), band, PCI, MHz and original input order, always ascending.
    """
    if key not in ("signal", "snr", "mhz", "band", "pci", "rat"):
        raise ValueError("unknown sort key: %s" % key)
    items = list(enumerate(cells))
    items.sort(
        key=lambda pair: (
            RAT_RANK[pair[1]["type"]],
            pair[1]["band"],
            pair[1]["pci"],
            pair[1]["mhz"],
            pair[0],
        )
    )
    primary = {
        "signal": lambda record: record["signal_db"],
        "snr": lambda record: record["snr_db"],
        "mhz": lambda record: record["mhz"],
        "band": lambda record: record["band"],
        "pci": lambda record: record["pci"],
        "rat": lambda record: RAT_RANK[record["type"]],
    }[key]
    descending = key in ("signal", "snr")
    if reverse:
        descending = not descending
    items.sort(key=lambda pair: primary(pair[1]), reverse=descending)
    return [record for _, record in items]


def _table_row(record):
    if record["type"] == "lte":
        identity = record.get("cell_id")
        state = "-"
    else:
        identity = record.get("nci")
        state = _clean_text(record.get("sib1_state", "")) or "-"
    return [
        RAT_LABEL[record["type"]],
        format_mhz(record),
        str(record["band"]),
        str(record["pci"]),
        "%.1f" % record["signal_db"],
        "%.1f" % record["snr_db"],
        _yes_no(mib_decoded(record)),
        _yes_no(sib1_decoded(record)),
        state,
        _operator_text(record),
        str(record["tac"]) if "tac" in record else "-",
        str(identity) if identity is not None else "-",
        _yes_no(is_redacted(record)),
    ]


def _md_table(headers, aligns, rows):
    lines = [
        "| " + " | ".join(_md_escape(header) for header in headers) + " |",
        "|" + "|".join("---:" if align == "right" else "---" for align in aligns) + "|",
    ]
    for row in rows:
        lines.append("| " + " | ".join(_md_escape(value) for value in row) + " |")
    return lines


def render_table(cells):
    headers = [column[0] for column in TABLE_COLUMNS]
    aligns = [column[1] for column in TABLE_COLUMNS]
    rows = [_table_row(record) for record in cells]
    widths = []
    for index, header in enumerate(headers):
        widths.append(max([len(header)] + [len(row[index]) for row in rows]))

    def format_row(values):
        parts = []
        for value, width, align in zip(values, widths, aligns):
            parts.append(value.rjust(width) if align == "right" else value.ljust(width))
        return "  ".join(parts).rstrip()

    lines = [format_row(headers), "  ".join("-" * width for width in widths)]
    lines.extend(format_row(row) for row in rows)
    return "\n".join(lines) + "\n"


def render_markdown(cells):
    headers = [column[0] for column in TABLE_COLUMNS]
    aligns = [column[1] for column in TABLE_COLUMNS]
    rows = [_table_row(record) for record in cells]
    return "\n".join(_md_table(headers, aligns, rows)) + "\n"


def _csv_row(record):
    def optional_bool(key):
        if key not in record:
            return ""
        return _bool_csv(record[key])

    def optional_number(key, spec):
        if key not in record:
            return ""
        return format(record[key], spec)

    state = record.get("sib1_state")
    return [
        record["type"],
        format_mhz(record),
        str(record["band"]),
        str(record["pci"]),
        "%.1f" % record["signal_db"],
        "%.1f" % record["snr_db"],
        "%.3f" % record["sss"] if "sss" in record else "",
        _bool_csv(mib_decoded(record)),
        _bool_csv(sib1_decoded(record)),
        _clean_text(state) if isinstance(state, str) else "",
        _clean_text(operator_name(record) or ""),
        _clean_text(" ".join(plmn_list(record))),
        str(record["tac"]) if "tac" in record else "",
        str(record["cell_id"]) if "cell_id" in record else "",
        str(record["nci"]) if "nci" in record else "",
        optional_bool("barred"),
        str(record["prb"]) if "prb" in record else "",
        str(record["scs_khz"]) if "scs_khz" in record else "",
        optional_bool("weak"),
        optional_number("offset_hz", ".0f"),
        str(record["xtal_ppb"]) if "xtal_ppb" in record else "",
        _bool_csv(is_redacted(record)),
    ]


def render_csv(cells):
    buffer = io.StringIO()
    writer = csv.writer(buffer, lineterminator="\n")
    writer.writerow(CSV_HEADERS)
    for record in cells:
        writer.writerow(_csv_row(record))
    return buffer.getvalue()


def render_jsonl(records):
    return "".join(
        json.dumps(record, ensure_ascii=False, separators=(",", ":"), allow_nan=False) + "\n"
        for record in records
    )


# Summary ######################################################################


def _bands_line(records):
    bands = sorted({record["band"] for record in records})
    if not bands:
        return "  bands: none"
    return "  bands (%d): %s" % (len(bands), ", ".join(str(band) for band in bands))


def _operator_summary_lines(records, include_names, redact_flag):
    lines = []
    plmns = sorted({plmn for record in records for plmn in plmn_list(record)})
    names = sorted({name for record in records for name in [operator_name(record)] if name})
    hidden = any(is_redacted(record) for record in records)
    if redact_flag:
        lines.append("  PLMN operators: hidden (--redact)")
        if include_names:
            lines.append("  operator names: hidden (--redact)")
        return lines

    def describe(values, label):
        suffix = " (redacted cells excluded)" if hidden else ""
        if values:
            return "  %s (%d): %s%s" % (label, len(values), ", ".join(values), suffix)
        if hidden:
            return "  %s: none visible (redacted cells excluded)" % label
        return "  %s: none" % label

    lines.append(describe(plmns, "PLMN operators"))
    if include_names:
        lines.append(describe(names, "operator names"))
    return lines


def _rat_summary_lines(rat, records, redact_flag):
    label = RAT_LABEL[rat]
    lines = ["", "%s: %d cells" % (label, len(records))]
    lines.append(_bands_line(records))
    mib_count = sum(1 for record in records if mib_decoded(record))
    lines.append("  MIB decoded: %d/%d" % (mib_count, len(records)))
    sib1_count = sum(1 for record in records if sib1_decoded(record))
    state_part = ""
    if rat == "nr":
        counts = Counter(
            record["sib1_state"] for record in records if isinstance(record.get("sib1_state"), str)
        )
        if counts:
            ordered = [state for state in SIB1_STATE_ORDER if counts.get(state)]
            ordered.extend(sorted(state for state in counts if state not in SIB1_STATE_ORDER))
            state_part = " (%s)" % ", ".join("%s %d" % (state, counts[state]) for state in ordered)
    lines.append("  SIB1 decoded: %d/%d%s" % (sib1_count, len(records), state_part))
    lines.extend(_operator_summary_lines(records, include_names=(rat == "nr"), redact_flag=redact_flag))
    return lines


def _rank_cells(cells, field, limit):
    ordered = sorted(
        enumerate(cells),
        key=lambda pair: (
            -pair[1][field],
            RAT_RANK[pair[1]["type"]],
            pair[1]["band"],
            pair[1]["pci"],
            pair[1]["mhz"],
            pair[0],
        ),
    )
    return [record for _, record in ordered[:limit]]


def _top_lines(cells, field, title, limit):
    lines = ["", "Strongest cells by %s (top %d)" % (title, limit)]
    ranked = _rank_cells(cells, field, limit)
    if not ranked:
        lines.append("  (none)")
        return lines
    for rank, record in enumerate(ranked, 1):
        lines.append(
            "  %d. %s %s MHz band %d PCI %d: %.1f dB"
            % (
                rank,
                RAT_LABEL[record["type"]],
                format_mhz(record),
                record["band"],
                record["pci"],
                record[field],
            )
        )
    return lines


def _scan_summary_lines(summaries):
    lines = [""]
    if not summaries:
        lines.append("Scan summary")
        lines.append("  none (no type=summary record)")
        return lines
    if len(summaries) == 1:
        lines.append("Scan summary (1 record)")
    else:
        lines.append("Scan summary (%d records; totals below sum the records)" % len(summaries))
    totals = {
        key: sum(record[key] for record in summaries)
        for key in ("points", "skipped", "unreachable", "uncaptured", "cells")
    }
    seconds = sum(record["seconds"] for record in summaries)
    lines.append(
        "  points: %d; skipped: %d; unreachable: %d; uncaptured: %d"
        % (totals["points"], totals["skipped"], totals["unreachable"], totals["uncaptured"])
    )
    lines.append("  cells reported: %d; seconds: %.2f" % (totals["cells"], seconds))
    if len(summaries) == 1:
        crystal = "%d ppb" % summaries[0]["xtal_ppb"] if "xtal_ppb" in summaries[0] else "not measured"
        lines.append("  crystal: %s" % crystal)
    else:
        values = [
            str(record["xtal_ppb"]) if "xtal_ppb" in record else "not measured"
            for record in summaries
        ]
        lines.append("  crystal (ppb, one per summary): %s" % ", ".join(values))
    with_stages = [record for record in summaries if "stages" in record]
    if not with_stages:
        lines.append("  stages: not measured")
    else:
        stage_totals = {
            key: sum(record["stages"][key] for record in with_stages) for key in STAGE_FIELDS
        }
        text = ", ".join(
            "%s %.1f" % (STAGE_LABELS[key], stage_totals[key]) for key in STAGE_FIELDS
        )
        if len(summaries) == 1:
            lines.append("  stages (ms): %s" % text)
        else:
            lines.append(
                "  stages (ms, sum of %d of %d records): %s"
                % (len(with_stages), len(summaries), text)
            )
    return lines


def render_summary(records, sources, top=3, redact_flag=False):
    lte_records = [record for record in records if record["type"] == "lte"]
    nr_records = [record for record in records if record["type"] == "nr"]
    cells = lte_records + nr_records
    summaries = [record for record in records if record["type"] == "summary"]
    redacted_count = sum(1 for record in cells if is_redacted(record))

    lines = [
        "Scan report",
        "  sources: %d" % sources,
        "  records: %d LTE, %d NR, %d summary" % (len(lte_records), len(nr_records), len(summaries)),
        "  redacted cells: %d" % redacted_count,
    ]
    if redact_flag:
        lines.append("  mode: operator identities hidden (--redact)")
    lines.extend(_rat_summary_lines("lte", lte_records, redact_flag))
    if True:
        # Keep LTE first, then NR, in the report regardless of cell order.
        pass
    lines.extend(_rat_summary_lines("nr", nr_records, redact_flag))
    lines.extend(_top_lines(cells, "signal_db", "signal", top))
    lines.extend(_top_lines(cells, "snr_db", "SNR", top))
    lines.extend(_scan_summary_lines(summaries))
    return "\n".join(lines) + "\n"


# Compare ######################################################################


def _diff_cells(old, new):
    changes = {}
    for field in ("signal_db", "snr_db"):
        if old[field] != new[field]:
            changes[field] = {
                "old": old[field],
                "new": new[field],
                "delta": round(float(new[field]) - float(old[field]), 6),
            }
    old_sib1 = sib1_decoded(old)
    new_sib1 = sib1_decoded(new)
    if old_sib1 != new_sib1:
        changes["sib1"] = {"old": old_sib1, "new": new_sib1}
    old_state = old.get("sib1_state")
    new_state = new.get("sib1_state")
    if old_state != new_state:
        changes["sib1_state"] = {"old": old_state, "new": new_state}
    for field in ("operator", "plmn", "tac", "cell_id", "nci", "barred"):
        old_value = old.get(field)
        new_value = new.get(field)
        if old_value != new_value:
            changes[field] = {"old": old_value, "new": new_value}
    return changes


def compare_cells(old_cells, new_cells, tolerance=1.0):
    """Match cells one-to-one and classify added/removed/changed.

    Cells match when type, band and PCI are equal and the frequency differs by
    at most tolerance MHz. Candidate pairs are consumed in order of increasing
    frequency distance (then old order, then new order), so each pair is the
    nearest still-free pair. Added cells are in NEW order, removed cells in OLD
    order, and changed pairs in OLD order. A pure frequency shift within
    tolerance is not a change; delta_mhz is reported on pairs that changed for
    another reason.
    """
    if tolerance < 0 or not math.isfinite(tolerance):
        raise ValueError("tolerance must be a finite number >= 0")
    old_groups = defaultdict(list)
    new_groups = defaultdict(list)
    for index, record in enumerate(old_cells):
        old_groups[(record["type"], record["band"], record["pci"])].append((index, record))
    for index, record in enumerate(new_cells):
        new_groups[(record["type"], record["band"], record["pci"])].append((index, record))

    candidates = []
    for key, olds in old_groups.items():
        news = new_groups.get(key)
        if not news:
            continue
        for old_index, old_record in olds:
            for new_index, new_record in news:
                distance = round(abs(float(old_record["mhz"]) - float(new_record["mhz"])), 9)
                if distance <= tolerance:
                    candidates.append((distance, old_index, new_index))
    candidates.sort(key=lambda item: (item[0], item[1], item[2]))

    matched_old = {}
    matched_new = {}
    for _, old_index, new_index in candidates:
        if old_index in matched_old or new_index in matched_new:
            continue
        matched_old[old_index] = new_index
        matched_new[new_index] = old_index

    added = [new_cells[index] for index in range(len(new_cells)) if index not in matched_new]
    removed = [old_cells[index] for index in range(len(old_cells)) if index not in matched_old]
    changed = []
    for old_index in range(len(old_cells)):
        if old_index not in matched_old:
            continue
        new_index = matched_old[old_index]
        old_record = old_cells[old_index]
        new_record = new_cells[new_index]
        changes = _diff_cells(old_record, new_record)
        if changes:
            changed.append({
                "old": old_record,
                "new": new_record,
                "delta_mhz": round(float(new_record["mhz"]) - float(old_record["mhz"]), 6),
                "changes": changes,
            })
    matched = len(matched_old)
    return {
        "tolerance_mhz": tolerance,
        "counts": {
            "old": len(old_cells),
            "new": len(new_cells),
            "matched": matched,
            "unchanged": matched - len(changed),
            "changed": len(changed),
            "added": len(added),
            "removed": len(removed),
        },
        "added": added,
        "removed": removed,
        "changed": changed,
    }


def _format_tolerance(value):
    if value == 0:
        return "0"
    text = ("%.6f" % value).rstrip("0").rstrip(".")
    return text or "0"


def _signed_delta(value):
    text = ("%+.3f" % value).rstrip("0").rstrip(".")
    if text in ("+0", "-0"):
        return "+0.0"
    if "." not in text:
        text += ".0"
    return text


def _change_value(field, value):
    if value is None:
        return "(none)"
    if field in ("sib1", "barred"):
        return _yes_no(value)
    if field == "plmn":
        if not value:
            return "(empty)"
        return ", ".join(_clean_text(item) for item in value)
    return _clean_text(value if isinstance(value, str) else str(value))


def _changed_heading(entry):
    old = entry["old"]
    new = entry["new"]
    old_mhz = format_mhz(old)
    new_mhz = format_mhz(new)
    if old_mhz != new_mhz:
        location = "%s -> %s MHz" % (old_mhz, new_mhz)
    else:
        location = "%s MHz" % old_mhz
    return "%s %s, band %d, PCI %d" % (RAT_LABEL[old["type"]], location, old["band"], old["pci"])


def _change_text(field, change):
    if field in ("signal_db", "snr_db"):
        return "%s: %.1f -> %.1f (%s dB)" % (
            field,
            change["old"],
            change["new"],
            _signed_delta(change["delta"]),
        )
    return "%s: %s -> %s" % (
        field,
        _change_value(field, change["old"]),
        _change_value(field, change["new"]),
    )


def _cell_brief(record):
    parts = [
        "%s %s MHz band %d PCI %d: signal %.1f dB, SNR %.1f dB, sib1 %s"
        % (
            RAT_LABEL[record["type"]],
            format_mhz(record),
            record["band"],
            record["pci"],
            record["signal_db"],
            record["snr_db"],
            _yes_no(sib1_decoded(record)),
        )
    ]
    name = operator_name(record)
    if name:
        parts.append("operator %s" % _clean_text(name))
    plmns = plmn_list(record)
    if plmns:
        parts.append("plmn %s" % ", ".join(_clean_text(plmn) for plmn in plmns))
    if is_redacted(record):
        parts.append("redacted")
    return ", ".join(parts)


def _compare_table_row(record):
    return [
        RAT_LABEL[record["type"]],
        format_mhz(record),
        str(record["band"]),
        str(record["pci"]),
        "%.1f" % record["signal_db"],
        "%.1f" % record["snr_db"],
        _yes_no(sib1_decoded(record)),
        _operator_text(record),
        _yes_no(is_redacted(record)),
    ]


def _compare_notes(mode_redacted, old_redacted, new_redacted):
    notes = []
    if mode_redacted:
        notes.append("mode: redacted (operator, TAC and cell identity changes are not compared)")
    elif old_redacted or new_redacted:
        notes.append(
            "redacted cells: old %d, new %d (identifying fields unavailable for those cells)"
            % (old_redacted, new_redacted)
        )
    return notes


def render_compare_human(result, mode_redacted=False, old_redacted=0, new_redacted=0):
    counts = result["counts"]
    lines = ["Compare: old -> new (tolerance %s MHz)" % _format_tolerance(result["tolerance_mhz"])]
    for note in _compare_notes(mode_redacted, old_redacted, new_redacted):
        lines.append("  " + note)
    lines.append("  old cells: %d; new cells: %d" % (counts["old"], counts["new"]))
    lines.append(
        "  matched: %d (changed %d, unchanged %d)"
        % (counts["matched"], counts["changed"], counts["unchanged"])
    )
    lines.append("  added: %d; removed: %d" % (counts["added"], counts["removed"]))

    lines.extend(["", "Added (%d)" % counts["added"]])
    if result["added"]:
        lines.extend("  " + _cell_brief(record) for record in result["added"])
    else:
        lines.append("  (none)")
    lines.extend(["", "Removed (%d)" % counts["removed"]])
    if result["removed"]:
        lines.extend("  " + _cell_brief(record) for record in result["removed"])
    else:
        lines.append("  (none)")
    lines.extend(["", "Changed (%d)" % counts["changed"]])
    if not result["changed"]:
        lines.append("  (none)")
    for entry in result["changed"]:
        lines.append("  " + _changed_heading(entry))
        for field in CHANGE_FIELDS:
            if field in entry["changes"]:
                lines.append("    " + _change_text(field, entry["changes"][field]))
    return "\n".join(lines) + "\n"


def render_compare_markdown(result, mode_redacted=False, old_redacted=0, new_redacted=0):
    counts = result["counts"]
    headers = [column[0] for column in COMPARE_TABLE_COLUMNS]
    aligns = [column[1] for column in COMPARE_TABLE_COLUMNS]
    lines = [
        "# Scan comparison",
        "",
        "- Tolerance: %s MHz" % _format_tolerance(result["tolerance_mhz"]),
        "- Old cells: %d" % counts["old"],
        "- New cells: %d" % counts["new"],
        "- Matched: %d (changed %d, unchanged %d)"
        % (counts["matched"], counts["changed"], counts["unchanged"]),
        "- Added: %d" % counts["added"],
        "- Removed: %d" % counts["removed"],
    ]
    for note in _compare_notes(mode_redacted, old_redacted, new_redacted):
        lines.append("- " + note[0].upper() + note[1:])

    lines.extend(["", "## Added (%d)" % counts["added"], ""])
    if result["added"]:
        rows = [_compare_table_row(record) for record in result["added"]]
        lines.extend(_md_table(headers, aligns, rows))
    else:
        lines.append("_None._")
    lines.extend(["", "## Removed (%d)" % counts["removed"], ""])
    if result["removed"]:
        rows = [_compare_table_row(record) for record in result["removed"]]
        lines.extend(_md_table(headers, aligns, rows))
    else:
        lines.append("_None._")
    lines.extend(["", "## Changed (%d)" % counts["changed"], ""])
    if not result["changed"]:
        lines.append("_None._")
    for entry in result["changed"]:
        lines.append("### " + _changed_heading(entry))
        lines.append("")
        for field in CHANGE_FIELDS:
            if field in entry["changes"]:
                change = entry["changes"][field]
                if field in ("signal_db", "snr_db"):
                    text = "%s: %.1f -> %.1f (%s dB)" % (
                        field,
                        change["old"],
                        change["new"],
                        _signed_delta(change["delta"]),
                    )
                else:
                    text = "%s: %s -> %s" % (
                        field,
                        _md_escape(_change_value(field, change["old"])),
                        _md_escape(_change_value(field, change["new"])),
                    )
                lines.append("- `%s`" % text.split(":", 1)[0] + ":" + text.split(":", 1)[1])
        lines.append("")
    while lines and lines[-1] == "":
        lines.pop()
    return "\n".join(lines) + "\n"


def render_compare_json(result):
    return json.dumps(result, ensure_ascii=False, indent=2, allow_nan=False) + "\n"


# Commands #####################################################################


def _paths_or_stdin(inputs):
    return list(inputs) if inputs else [None]


def _check_single_stdin(paths):
    if sum(1 for path in paths if path is None or path == "-") > 1:
        raise UsageError("stdin ('-') may be used only once")


def _cell_records(records):
    return [record for record in records if record["type"] in RATS]


def _cmd_summary(args, stdin_stream, out, err):
    paths = _paths_or_stdin(args.inputs)
    _check_single_stdin(paths)
    records = parse_inputs(paths, stdin_stream, args.strict)
    out.write(render_summary(records, len(paths), top=args.top, redact_flag=args.redact))
    return EXIT_OK


def _cmd_cells(args, stdin_stream, out, err):
    paths = _paths_or_stdin(args.inputs)
    _check_single_stdin(paths)
    records = parse_inputs(paths, stdin_stream, args.strict)
    cells = filter_cells(
        _cell_records(records),
        rat=args.rat,
        band=args.band,
        operator=args.operator,
        min_snr=args.min_snr,
        min_signal=args.min_signal,
        sib1=args.sib1,
    )
    cells = sort_cells(cells, key=args.sort, reverse=args.reverse)
    if args.redact:
        cells = [redact_record(record) for record in cells]
        _verify_redacted(cells)
    if args.format == "jsonl":
        out.write(render_jsonl(cells))
    elif args.format == "csv":
        out.write(render_csv(cells))
    elif args.format == "markdown":
        out.write(render_markdown(cells))
    else:
        out.write(render_table(cells))
    return EXIT_OK


def _cmd_redact(args, stdin_stream, out, err):
    paths = _paths_or_stdin(args.inputs)
    _check_single_stdin(paths)
    records = parse_inputs(paths, stdin_stream, args.strict)
    redacted = redact_records(records)
    _verify_redacted(redacted)
    out.write(render_jsonl(redacted))
    return EXIT_OK


def _cmd_compare(args, stdin_stream, out, err):
    if args.old == "-" and args.new == "-":
        raise UsageError("only one of OLD and NEW may be stdin ('-')")
    old_records = parse_inputs([args.old], stdin_stream, args.strict)
    new_records = parse_inputs([args.new], stdin_stream, args.strict)
    old_cells = _cell_records(old_records)
    new_cells = _cell_records(new_records)
    old_redacted = sum(1 for record in old_cells if is_redacted(record))
    new_redacted = sum(1 for record in new_cells if is_redacted(record))
    if args.redact:
        old_cells = [redact_record(record) for record in old_cells]
        new_cells = [redact_record(record) for record in new_cells]
        _verify_redacted(old_cells)
        _verify_redacted(new_cells)
    result = compare_cells(old_cells, new_cells, tolerance=args.tolerance)
    if args.format == "json":
        out.write(render_compare_json(result))
    elif args.format == "markdown":
        out.write(render_compare_markdown(
            result,
            mode_redacted=args.redact,
            old_redacted=old_redacted,
            new_redacted=new_redacted,
        ))
    else:
        out.write(render_compare_human(
            result,
            mode_redacted=args.redact,
            old_redacted=old_redacted,
            new_redacted=new_redacted,
        ))
    return EXIT_OK


# Argument parsing #############################################################


def _finite_float(text):
    try:
        value = float(text)
    except ValueError:
        raise argparse.ArgumentTypeError("not a number: %r" % text)
    if not math.isfinite(value):
        raise argparse.ArgumentTypeError("must be a finite number")
    return value


def _nonnegative_float(text):
    value = _finite_float(text)
    if value < 0:
        raise argparse.ArgumentTypeError("must be zero or greater")
    return value


def _positive_int(text):
    try:
        value = int(text)
    except ValueError:
        raise argparse.ArgumentTypeError("not an integer: %r" % text)
    if value < 1:
        raise argparse.ArgumentTypeError("must be at least 1")
    return value


def _add_input_options(parser):
    parser.add_argument(
        "--strict",
        action="store_true",
        help="fail on any non-blank line that is not a JSON/JSON-prefixed record "
             "(by default such console noise is ignored)",
    )


def _add_input_positionals(parser):
    parser.add_argument(
        "inputs",
        nargs="*",
        metavar="INPUT",
        help="JSONL file or console log; omit or use - to read stdin (multiple files are read in order)",
    )


def build_parser():
    description = (
        "Summarize, filter, export, compare and redact cell_scan reports.\n\n"
        "INPUT may be pure JSONL (one JSON object per line) or a console log containing\n"
        "\"JSON {...}\" lines. Non-JSON console noise is ignored; --strict makes it an\n"
        "error. A line is a record candidate when its first non-whitespace character is\n"
        "'{' or when it contains 'JSON' followed by whitespace and '{'. Lines starting\n"
        "with '[' are treated as bracketed log noise. One record per line; pretty-printed\n"
        "multi-line JSON is not supported."
    )
    epilog = (
        "examples:\n"
        "  scripts/scan_report.py summary scan.log\n"
        "  scripts/scan_report.py cells --rat lte --sort snr --format csv scan.log\n"
        "  scripts/scan_report.py cells --sib1 --operator turkcell --redact scan.jsonl\n"
        "  scripts/scan_report.py compare old.jsonl new.jsonl --format markdown\n"
        "  scripts/scan_report.py redact scan.log > scan.redacted.jsonl\n\n"
        "exit status: 0 success (compare returns 0 even when differences are found),\n"
        "1 unreadable or malformed input, 2 usage error."
    )
    parser = argparse.ArgumentParser(
        prog=PROG,
        description=description,
        epilog=epilog,
        formatter_class=argparse.RawDescriptionHelpFormatter,
        allow_abbrev=False,
    )
    parser.add_argument("--version", action="version", version="%s %s" % (PROG, VERSION))
    subparsers = parser.add_subparsers(dest="command", metavar="COMMAND", required=True)

    # summary
    summary_parser = subparsers.add_parser(
        "summary",
        help="per-RAT counts, MIB/SIB1 decoding, bands, operators, strongest cells and scan totals",
        description=(
            "Summarize parsed cells and type=summary records. LTE MIB decoded means prb is\n"
            "present. SIB1 decoded means LTE sib1=true, or NR sib1_state=ok. Operators are\n"
            "reported as distinct PLMN identities and, for NR, distinct friendly names.\n"
            "Top cells are ranked by raw signal_db / snr_db. With multiple summary records,\n"
            "points/cells/seconds/stages are summed and crystal values are listed per record."
        ),
        formatter_class=argparse.RawDescriptionHelpFormatter,
        allow_abbrev=False,
    )
    _add_input_options(summary_parser)
    summary_parser.add_argument(
        "--top",
        type=_positive_int,
        default=3,
        metavar="N",
        help="show the N strongest cells by signal and by SNR (default: 3)",
    )
    summary_parser.add_argument(
        "--redact",
        action="store_true",
        help="hide PLMN/operator identities in the summary (frequencies and PCIs remain)",
    )
    _add_input_positionals(summary_parser)
    summary_parser.set_defaults(func=_cmd_summary)

    # cells
    cells_parser = subparsers.add_parser(
        "cells",
        help="filter, sort and export LTE/NR cells as a table, JSONL, CSV or Markdown",
        description=(
            "Filter and sort LTE/NR cells. Filters combine with AND. --sib1 means SIB1\n"
            "decoded (LTE sib1=true; NR sib1_state=ok). --operator is a case-insensitive\n"
            "substring test against each PLMN and the NR operator name; redacted or\n"
            "SIB1-less cells have no operator data and match nothing. --min-snr and\n"
            "--min-signal are inclusive.\n\n"
            "Default sort is signal, strongest first. --sort snr ranks by SNR, strongest\n"
            "first; --sort mhz|band|pci|rat sorts ascending. --reverse flips the direction.\n"
            "Ties are broken by RAT (LTE first), band, PCI, MHz, then input order.\n\n"
            "JSONL keeps the full records (plus unknown fields) in the chosen sort order;\n"
            "type=summary records are not emitted. The table and Markdown formats show a\n"
            "compact view; CSV is a normalized view with columns: " + ",".join(CSV_HEADERS) + ".\n"
            "Absent fields are blank (CSV) or '-' (table/Markdown). Empty results emit a\n"
            "header-only table/CSV/Markdown, or nothing for JSONL.\n\n"
            "--redact filters on the original values and then removes identifying fields\n"
            "from the output; with redacted input there is nothing to match on."
        ),
        formatter_class=argparse.RawDescriptionHelpFormatter,
        allow_abbrev=False,
    )
    _add_input_options(cells_parser)
    cells_parser.add_argument("--rat", type=str.lower, choices=RATS, help="restrict to one RAT")
    cells_parser.add_argument("--band", type=int, metavar="N", help="restrict to one band number")
    cells_parser.add_argument(
        "--operator",
        metavar="TEXT",
        help="keep cells whose PLMN or NR operator name contains TEXT (case-insensitive); "
             "redacted cells never match",
    )
    cells_parser.add_argument(
        "--min-snr",
        type=_finite_float,
        metavar="DB",
        help="keep cells with snr_db >= DB (inclusive)",
    )
    cells_parser.add_argument(
        "--min-signal",
        type=_finite_float,
        metavar="DB",
        help="keep cells with signal_db >= DB (inclusive)",
    )
    sib1_group = cells_parser.add_mutually_exclusive_group()
    sib1_group.add_argument(
        "--sib1",
        dest="sib1",
        action="store_true",
        default=None,
        help="keep cells with SIB1 decoded (LTE sib1=true; NR sib1_state=ok)",
    )
    sib1_group.add_argument(
        "--no-sib1",
        dest="sib1",
        action="store_false",
        help="keep cells without a decoded SIB1",
    )
    cells_parser.set_defaults(sib1=None)
    cells_parser.add_argument(
        "--sort",
        type=str.lower,
        choices=("signal", "snr", "mhz", "band", "pci", "rat"),
        default="signal",
        help="sort key (default: signal; signal and snr are strongest first, others ascending)",
    )
    cells_parser.add_argument("--reverse", action="store_true", help="reverse the sort direction")
    cells_parser.add_argument(
        "--format",
        type=str.lower,
        choices=("table", "jsonl", "csv", "markdown"),
        default="table",
        help="output format (default: table)",
    )
    cells_parser.add_argument(
        "--redact",
        action="store_true",
        help="remove identifying fields from the output after filtering "
             "(PLMN, TAC, cell_id/NCI, operator and reservation flags)",
    )
    _add_input_positionals(cells_parser)
    cells_parser.set_defaults(func=_cmd_cells)

    # compare
    compare_parser = subparsers.add_parser(
        "compare",
        help="match cells in two scans and report added, removed and changed cells",
        description=(
            "Match cells between OLD and NEW one-to-one. Cells match when type, band and\n"
            "PCI are equal and |old_mhz - new_mhz| <= --tolerance (inclusive). Candidate\n"
            "pairs are taken nearest-first, then by OLD order and NEW order, so duplicate\n"
            "cells pair with their nearest still-free counterpart. Added cells are listed\n"
            "in NEW order, removed cells in OLD order, changed pairs in OLD order.\n\n"
            "Changed means one of: signal_db, snr_db, sib1 (decoded yes/no), sib1_state,\n"
            "operator, plmn, tac, cell_id, nci or barred. A pure frequency shift within\n"
            "tolerance does not make a pair changed; delta_mhz accompanies pairs changed\n"
            "for another reason. type=summary records are ignored. Exit status is 0 even\n"
            "when differences are found.\n\n"
            "--redact removes identifying fields from both sides before comparing and\n"
            "reporting, so only non-identifying changes are reported. Without --redact,\n"
            "redacted input cells simply lack those fields; if only one side is redacted,\n"
            "identifying fields look removed on the other. JSON output lists full records\n"
            "and change objects; markdown is a report; human is the default."
        ),
        formatter_class=argparse.RawDescriptionHelpFormatter,
        allow_abbrev=False,
    )
    _add_input_options(compare_parser)
    compare_parser.add_argument(
        "--tolerance",
        type=_nonnegative_float,
        default=1.0,
        metavar="MHZ",
        help="maximum frequency difference in MHz for a match (default: 1.0)",
    )
    compare_parser.add_argument(
        "--format",
        type=str.lower,
        choices=("human", "markdown", "json"),
        default="human",
        help="output format (default: human)",
    )
    compare_parser.add_argument(
        "--redact",
        action="store_true",
        help="compare and report only non-identifying fields",
    )
    compare_parser.add_argument("old", metavar="OLD", help="older scan (file or - for stdin)")
    compare_parser.add_argument("new", metavar="NEW", help="newer scan (file or - for stdin)")
    compare_parser.set_defaults(func=_cmd_compare)

    # redact
    redact_parser = subparsers.add_parser(
        "redact",
        help="write privacy-safe JSONL: strip identifying fields from cells and mark them redacted",
        description=(
            "Read reports and write pure JSONL with privacy-relevant fields removed.\n"
            "For LTE and NR cells this removes plmn, tac, cell_id, nci, operator,\n"
            "operator_reserved and reserved_other (recursively, at any depth) and adds\n"
            "\"redacted\":true; safe fields such as frequency, PCI, band, signal, SNR,\n"
            "SIB1 state/bytes, barred and TDD settings are kept. type=summary records pass\n"
            "through in their original order (known sensitive keys would be dropped).\n\n"
            "Output is deterministic compact JSONL in input order. A self-check refuses\n"
            "to write if a sensitive key would remain. Frequencies, PCIs, timing and\n"
            "signal levels still describe where and when a scan was made: redaction is not\n"
            "anonymity. See docs/scan-report.md for the sharing workflow."
        ),
        formatter_class=argparse.RawDescriptionHelpFormatter,
        allow_abbrev=False,
    )
    _add_input_options(redact_parser)
    _add_input_positionals(redact_parser)
    redact_parser.set_defaults(func=_cmd_redact)

    return parser


def main(argv=None, stdin=None, stdout=None, stderr=None):
    """Run the CLI. Returns an exit code; safe to call from tests."""
    parser = build_parser()
    out_target = stdout if stdout is not None else sys.stdout
    err_target = stderr if stderr is not None else sys.stderr
    with contextlib.redirect_stdout(out_target), contextlib.redirect_stderr(err_target):
        try:
            args = parser.parse_args(argv)
        except SystemExit as exc:
            code = exc.code
            if code is None:
                return EXIT_OK
            if isinstance(code, int):
                return code
            return EXIT_USAGE
    stdin_stream = stdin if stdin is not None else getattr(sys.stdin, "buffer", sys.stdin)
    try:
        result = args.func(args, stdin_stream, out_target, err_target)
        out_target.flush()
        return result
    except UsageError as exc:
        err_target.write("%s: error: %s\n" % (PROG, exc))
        return EXIT_USAGE
    except DataError as exc:
        err_target.write("%s: error: %s\n" % (PROG, exc))
        return EXIT_DATA
    except BrokenPipeError:
        try:
            devnull = os.open(os.devnull, os.O_WRONLY)
            os.dup2(devnull, sys.stdout.fileno())
            os.close(devnull)
        except (OSError, ValueError):
            pass
        return EXIT_OK
    except KeyboardInterrupt:
        return 130


if __name__ == "__main__":
    sys.exit(main())
