# SPDX-License-Identifier: AGPL-3.0-or-later
"""Host tests for scripts/scan_report.py (no board, no radio, stdlib only).

Run from anywhere:
    python3 scripts/tests/test_scan_report.py
    python3 -m unittest scripts/tests/test_scan_report.py
"""
import io
import json
import os
import pathlib
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))

import scan_report as sr  # noqa: E402

SENSITIVE_KEYS = ("plmn", "tac", "cell_id", "nci", "operator", "operator_reserved", "reserved_other")


def lte_full(**overrides):
    rec = {
        "type": "lte", "mhz": 2140.0, "band": 3, "pci": 37, "duplex": "FDD", "cp": "normal",
        "signal_db": -12.3, "snr_db": 14.2, "sib1": True, "weak": False, "sss": 0.75,
        "prb": 50, "ports": 2, "offset_hz": 1234, "xtal_ppb": -120,
        "plmn": ["262-01"], "tac": 1234, "cell_id": 56789, "barred": False,
    }
    rec.update(overrides)
    return rec


def lte_weak(**overrides):
    rec = {
        "type": "lte", "mhz": 2160.0, "band": 3, "pci": 99, "duplex": "FDD", "cp": "normal",
        "signal_db": -25.0, "snr_db": 3.0, "sib1": False, "weak": True, "sss": 0.21,
    }
    rec.update(overrides)
    return rec


def nr_ok(**overrides):
    rec = {
        "type": "nr", "mhz": 2140.0, "band": 1, "u": 1, "scs_khz": 15, "pci": 123,
        "mib": True, "ssb": 2, "sfn": 456, "half": 1, "kssb": 0, "sib1_present": True,
        "sib1_scs": 15, "dmrs": 2, "coreset0": 0, "ss0": 0, "barred": False,
        "sib1_state": "ok", "sib1_bytes": 48, "plmn": ["286-01", "310-260"],
        "tac": 1234, "nci": 56789, "operator": "Turkcell",
        "operator_reserved": False, "reserved_other": False,
        "sss": 0.85, "signal_db": -10.5, "snr_db": 12.3, "offset_hz": 1234,
        "xtal_ppb": -120, "hz": 345.0,
    }
    rec.update(overrides)
    return rec


def nr_unsupported(**overrides):
    rec = {
        "type": "nr", "mhz": 1949.5, "band": 25, "u": 2, "scs_khz": 30, "pci": 504,
        "mib": True, "ssb": 2, "sfn": 456, "half": 1, "kssb": 24, "sib1_present": False,
        "sib1_scs": 30, "dmrs": 2, "coreset0": 0, "ss0": 0, "barred": False,
        "sib1_state": "unsupported", "sss": 0.4, "signal_db": -30.0, "snr_db": 1.0,
        "offset_hz": 10.0, "xtal_ppb": -120, "hz": 5.0,
    }
    rec.update(overrides)
    return rec


def summary(**overrides):
    rec = {
        "type": "summary", "points": 340, "skipped": 88, "unreachable": 1,
        "uncaptured": 2, "cells": 2, "seconds": 41.25,
    }
    rec.update(overrides)
    return rec


def jsonl(records):
    return "\n".join(json.dumps(r, ensure_ascii=False) for r in records) + "\n"


class ToolRunner:
    """Run sr.main() with captured stdout/stderr and optional bytes stdin."""

    def __init__(self):
        self.tmpdir = tempfile.TemporaryDirectory()
        self.dir = pathlib.Path(self.tmpdir.name)
        self._n = 0

    def write(self, text, name=None):
        self._n += 1
        path = self.dir / (name or "input_%d.jsonl" % self._n)
        path.write_text(text, encoding="utf-8")
        return str(path)

    def run(self, *argv, stdin=None):
        out = io.StringIO()
        err = io.StringIO()
        raw = stdin.encode("utf-8") if isinstance(stdin, str) else stdin
        in_stream = io.BytesIO(raw) if raw is not None else None
        code = sr.main(list(argv), stdin=in_stream, stdout=out, stderr=err)
        return code, out.getvalue(), err.getvalue()

    def close(self):
        self.tmpdir.cleanup()


class TestParsing(unittest.TestCase):
    def setUp(self):
        self.tool = ToolRunner()

    def tearDown(self):
        self.tool.close()

    def test_bare_jsonl_and_console_prefix_and_noise(self):
        text = (
            "cell_scan v1 idf v6.1.1\r\n"
            "\n   MHz   band  PCI\n"
            "JSON " + json.dumps(lte_weak()) + "\n"
            + json.dumps(nr_ok()) + "\n"
            "scan: 2 cells, 100 points\n"
        )
        path = self.tool.write(text)
        records = sr.parse_inputs([path])
        self.assertEqual([r["type"] for r in records], ["lte", "nr"])

    def test_strict_rejects_noise(self):
        path = self.tool.write("hello\n" + json.dumps(lte_weak()) + "\n")
        with self.assertRaises(sr.DataError):
            sr.parse_inputs([path], strict=True)

    def test_malformed_json_line_raises(self):
        path = self.tool.write('{"type":\n')
        with self.assertRaises(sr.DataError):
            sr.parse_inputs([path])

    def test_unknown_type_raises(self):
        path = self.tool.write(json.dumps({"type": "wifi"}) + "\n")
        with self.assertRaises(sr.DataError):
            sr.parse_inputs([path])

    def test_non_finite_numbers_rejected(self):
        path = self.tool.write('{"type":"lte","mhz":NaN}\n')
        with self.assertRaises(sr.DataError):
            sr.parse_inputs([path])

    def test_empty_input(self):
        path = self.tool.write("")
        code, out, err = self.tool.run("summary", path)
        self.assertEqual(code, 0, err)
        self.assertIn("records: 0", out)

    def test_stdin(self):
        code, out, err = self.tool.run("cells", "--format", "jsonl", stdin=jsonl([lte_weak()]))
        self.assertEqual(code, 0, err)
        self.assertEqual(json.loads(out), lte_weak())

    def test_missing_file_is_data_error(self):
        code, out, err = self.tool.run("summary", str(self.tool.dir / "nope.jsonl"))
        self.assertEqual(code, 1)
        self.assertIn("error:", err)

    def test_usage_error(self):
        code, out, err = self.tool.run("cells", "--sort", "bogus", self.tool.write(jsonl([lte_weak()])))
        self.assertEqual(code, 2)


class TestSummary(unittest.TestCase):
    def setUp(self):
        self.tool = ToolRunner()

    def tearDown(self):
        self.tool.close()

    def test_counts_and_totals(self):
        path = self.tool.write(jsonl([lte_full(), lte_weak(), nr_ok(), nr_unsupported(), summary()]))
        code, out, err = self.tool.run("summary", path)
        self.assertEqual(code, 0, err)
        self.assertIn("records: 2 LTE, 2 NR, 1 summary", out)
        self.assertIn("LTE: 2 cells", out)
        self.assertIn("MIB decoded: 2/2", out)  # lte_full has prb; lte_weak does not
        self.assertIn("SIB1 decoded: 1/2", out)
        self.assertIn("NR: 2 cells", out)
        self.assertIn("SIB1 decoded: 1/2 (ok 1, unsupported 1)", out)
        self.assertIn("points: 340; skipped: 88; unreachable: 1; uncaptured: 2", out)
        self.assertIn("seconds: 41.25", out)
        self.assertIn("Turkcell", out)

    def test_operator_redaction_hides_identities(self):
        path = self.tool.write(jsonl([lte_full(), nr_ok()]))
        code, out, err = self.tool.run("summary", "--redact", path)
        self.assertEqual(code, 0, err)
        for token in ("262-01", "286-01", "310-260", "Turkcell"):
            self.assertNotIn(token, out)
        self.assertIn("2140.0", out)

    def test_top_limit(self):
        path = self.tool.write(jsonl([lte_full(), lte_weak(signal_db=-5.0), nr_ok()]))
        code, out, err = self.tool.run("summary", "--top", "1", path)
        self.assertEqual(code, 0, err)
        self.assertIn("Strongest cells by signal (top 1)", out)
        self.assertNotIn("NR 2140.000 MHz", out.split("Strongest cells by SNR")[0])


class TestCells(unittest.TestCase):
    def setUp(self):
        self.tool = ToolRunner()
        self.path = self.tool.write(jsonl([
            lte_full(), lte_weak(), nr_ok(), nr_unsupported(), summary(),
        ]))

    def tearDown(self):
        self.tool.close()

    def test_filters_combine(self):
        code, out, err = self.tool.run("cells", "--rat", "lte", "--sib1", "--format", "jsonl", self.path)
        self.assertEqual(code, 0, err)
        rows = [json.loads(l) for l in out.splitlines()]
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["pci"], 37)

    def test_no_sib1_filter_includes_nr_unsupported(self):
        code, out, err = self.tool.run("cells", "--no-sib1", "--format", "jsonl", self.path)
        self.assertEqual(code, 0, err)
        self.assertEqual(sorted(json.loads(l)["type"] for l in out.splitlines()), ["lte", "nr"])

    def test_operator_filter_case_insensitive_and_redacted_input(self):
        code, out, err = self.tool.run("cells", "--operator", "turkCELL", "--format", "jsonl", self.path)
        self.assertEqual(code, 0, err)
        self.assertEqual(json.loads(out)["type"], "nr")
        redacted_path = self.tool.write(jsonl([sr.redact_record(nr_ok())]))
        code, out, err = self.tool.run("cells", "--operator", "turkcell", "--format", "jsonl", redacted_path)
        self.assertEqual(code, 0, err)
        self.assertEqual(out, "")

    def test_min_thresholds_are_inclusive(self):
        code, out, err = self.tool.run("cells", "--min-snr", "12.3", "--format", "jsonl", self.path)
        self.assertEqual(code, 0, err)
        rows = [json.loads(l) for l in out.splitlines()]
        # NR has SNR 12.3 and LTE 14.2; default sort is strongest signal first (NR -10.5 dB then LTE -12.3 dB).
        self.assertEqual([r["type"] for r in rows], ["nr", "lte"])

    def test_default_sort_by_signal_desc_and_tie_order(self):
        code, out, err = self.tool.run("cells", "--format", "jsonl", self.path)
        self.assertEqual(code, 0, err)
        rows = [json.loads(l) for l in out.splitlines()]
        self.assertEqual([r["signal_db"] for r in rows], sorted((r["signal_db"] for r in rows), reverse=True))
        code, out, err = self.tool.run("cells", "--sort", "snr", "--reverse", "--format", "jsonl", self.path)
        rows = [json.loads(l) for l in out.splitlines()]
        self.assertEqual([r["snr_db"] for r in rows], sorted(r["snr_db"] for r in rows))

    def test_formats(self):
        for fmt in ("table", "csv", "markdown"):
            code, out, err = self.tool.run("cells", "--format", fmt, self.path)
            self.assertEqual(code, 0, (fmt, err))
            self.assertIn("2140.0", out)
        code, out, err = self.tool.run("cells", "--format", "csv", self.path)
        header = out.splitlines()[0].split(",")
        self.assertIn("mhz", header)
        self.assertIn("redacted", header)
        for line in out.splitlines()[1:]:
            self.assertEqual(len(line.split(",")), len(header))

    def test_cells_redact_keeps_safe_fields_only(self):
        code, out, err = self.tool.run("cells", "--redact", "--format", "jsonl", self.path)
        self.assertEqual(code, 0, err)
        rows = [json.loads(l) for l in out.splitlines()]
        self.assertEqual(len(rows), 4)
        for row in rows:
            self.assertIs(row["redacted"], True)
            for key in SENSITIVE_KEYS:
                self.assertNotIn(key, row)
            self.assertIn("signal_db", row)
            self.assertIn("pci", row)

    def test_jsonl_keeps_unknown_fields_and_skips_summary(self):
        extra = lte_full(note="hello")
        path = self.tool.write(jsonl([extra, summary()]))
        code, out, err = self.tool.run("cells", "--format", "jsonl", path)
        self.assertEqual(code, 0, err)
        rows = [json.loads(l) for l in out.splitlines()]
        self.assertEqual(len(rows), 1)
        self.assertEqual(rows[0]["note"], "hello")

    def test_empty_result(self):
        code, out, err = self.tool.run("cells", "--operator", "nobody", "--format", "jsonl", self.path)
        self.assertEqual(code, 0, err)
        self.assertEqual(out, "")
        code, out, err = self.tool.run("cells", "--operator", "nobody", self.path)
        self.assertEqual(code, 0, err)
        self.assertIn("type", out)  # header only


class TestRedact(unittest.TestCase):
    def setUp(self):
        self.tool = ToolRunner()

    def tearDown(self):
        self.tool.close()

    def test_redact_removes_all_sensitive_keys_recursively(self):
        record = lte_full()
        record["nested"] = {"tac": 1234, "keep": 1}
        path = self.tool.write(jsonl([record]))
        code, out, err = self.tool.run("redact", path)
        self.assertEqual(code, 0, err)
        obj = json.loads(out)
        self.assertIs(obj["redacted"], True)
        for key in SENSITIVE_KEYS:
            self.assertNotIn(key, obj)
        self.assertNotIn("tac", obj["nested"])
        self.assertEqual(obj["nested"]["keep"], 1)
        self.assertNotIn("262-01", out)
        self.assertNotIn("56789", out)

    def test_redacted_output_validates_against_schema(self):
        path = self.tool.write(jsonl([lte_full(), nr_ok(), nr_unsupported(), summary()]))
        code, out, err = self.tool.run("redact", path)
        self.assertEqual(code, 0, err)
        redacted = self.tool.write(out, "redacted.jsonl")
        validator = ROOT / "scripts" / "validate_scan_schema.py"
        if validator.exists():
            import subprocess
            proc = subprocess.run(
                [sys.executable, str(validator), redacted],
                capture_output=True, text=True,
            )
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)

    def test_summary_passes_through(self):
        path = self.tool.write(jsonl([summary(), lte_full()]))
        code, out, err = self.tool.run("redact", path)
        self.assertEqual(code, 0, err)
        rows = [json.loads(l) for l in out.splitlines()]
        self.assertEqual(rows[0], summary())
        self.assertIs(rows[1]["redacted"], True)

    def test_idempotent(self):
        record = [sr.redact_record(nr_ok())]
        path = self.tool.write(jsonl(record))
        code, out, err = self.tool.run("redact", path)
        self.assertEqual(code, 0, err)
        self.assertEqual([json.loads(l) for l in out.splitlines()], record)


class TestCompare(unittest.TestCase):
    def setUp(self):
        self.tool = ToolRunner()

    def tearDown(self):
        self.tool.close()

    def test_added_removed_changed(self):
        old = self.tool.write(jsonl([lte_full(), nr_ok()]))
        new = self.tool.write(jsonl([
            lte_full(signal_db=-8.0, snr_db=16.0, plmn=["262-02"]),
            lte_weak(),
        ]))
        code, out, err = self.tool.run("compare", old, new, "--format", "json")
        self.assertEqual(code, 0, err)
        result = json.loads(out)
        self.assertEqual(len(result["added"]), 1)
        self.assertEqual(len(result["removed"]), 1)
        self.assertEqual(len(result["changed"]), 1)
        self.assertEqual(result["removed"][0]["type"], "nr")
        self.assertEqual(result["added"][0]["pci"], 99)
        changes = set(result["changed"][0]["changes"])
        self.assertEqual(changes, {"signal_db", "snr_db", "plmn"})

    def test_identical_scans_no_changes(self):
        path = self.tool.write(jsonl([lte_full(), nr_ok()]))
        code, out, err = self.tool.run("compare", path, path)
        self.assertEqual(code, 0, err)
        self.assertIn("added: 0; removed: 0", out)
        self.assertIn("changed 0", out)

    def test_duplicate_cells_match_one_to_one_nearest(self):
        old = self.tool.write(jsonl([lte_full(mhz=2140.0), lte_full(mhz=2141.5)]))
        new = self.tool.write(jsonl([lte_full(mhz=2140.2)]))
        code, out, err = self.tool.run("compare", old, new, "--format", "json")
        self.assertEqual(code, 0, err)
        result = json.loads(out)
        self.assertEqual(len(result["changed"]), 0)
        self.assertEqual(len(result["added"]), 0)
        self.assertEqual(len(result["removed"]), 1)

    def test_tolerance_controls_matching(self):
        old = self.tool.write(jsonl([lte_full(mhz=2140.0)]))
        new = self.tool.write(jsonl([lte_full(mhz=2142.0)]))
        code, out, err = self.tool.run("compare", old, new, "--tolerance", "1", "--format", "json")
        a = json.loads(out)
        self.assertEqual((len(a["added"]), len(a["removed"])), (1, 1))
        code, out, err = self.tool.run("compare", old, new, "--tolerance", "3", "--format", "json")
        b = json.loads(out)
        # Matching within tolerance does not itself make a pair "changed"; only signal/identity fields do.
        self.assertEqual((len(b["added"]), len(b["removed"]), len(b["changed"])), (0, 0, 0))

    def test_redact_compare_hides_identity_changes(self):
        old = self.tool.write(jsonl([lte_full(signal_db=-12.0, plmn=["262-01"])]))
        new = self.tool.write(jsonl([lte_full(signal_db=-12.0, plmn=["262-02"])]))
        code, out, err = self.tool.run("compare", old, new, "--redact", "--format", "json")
        self.assertEqual(code, 0, err)
        result = json.loads(out)
        self.assertEqual(result["changed"], [])
        self.assertNotIn("262-02", out)

    def test_one_redacted_side_mentions_missing_identity(self):
        old = self.tool.write(jsonl([sr.redact_record(lte_full())]))
        new = self.tool.write(jsonl([lte_full()]))
        code, out, err = self.tool.run("compare", old, new, "--format", "json")
        self.assertEqual(code, 0, err)
        result = json.loads(out)
        fields = set(result["changed"][0]["changes"])
        self.assertIn("tac", fields)


if __name__ == "__main__":
    unittest.main(verbosity=2)
