#!/usr/bin/env python3
"""Tests for scripts/validate_scan_schema.py and the docs/schema/*.json schemas.

Stdlib only. Run from anywhere:
    python3 scripts/tests/test_validate_scan_schema.py

Fixtures are self-contained; no firmware build, device or network is used. An optional
integration test runs the real report_test fixtures if they happen to be present (see
CELL_SCAN_REPORT_DIR / apps/cell_scan/tests/report_*.jsonl).
"""

import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
SCRIPTS = REPO / "scripts"
SCHEMA_DIR = REPO / "docs" / "schema"
SCRIPT = SCRIPTS / "validate_scan_schema.py"

sys.path.insert(0, str(SCRIPTS))
import validate_scan_schema as v  # noqa: E402

DRAFT_2020_12 = "https://json-schema.org/draft/2020-12/schema"

MIB_FIELDS = (
    "ssb",
    "sfn",
    "half",
    "kssb",
    "sib1_present",
    "sib1_scs",
    "dmrs",
    "coreset0",
    "ss0",
    "barred",
)

SIB1_OK_FIELDS = (
    "plmn",
    "tac",
    "nci",
    "operator_reserved",
    "reserved_other",
)

NR_SENSITIVE_FIELDS = (
    "plmn",
    "tac",
    "nci",
    "operator",
    "operator_reserved",
    "reserved_other",
)

LTE_SIB1_FIELDS = (
    "plmn",
    "tac",
    "cell_id",
    "barred",
    "tdd_config",
    "tdd_ssp",
    "tdd_special",
)


# ---------------------------------------------------------------------------------------------
# Record builders. Each produces a record valid under the final contract unless overridden;
# invalid cases are made by overriding or deleting fields.
# ---------------------------------------------------------------------------------------------


def lte(**overrides):
    record = {
        "type": "lte",
        "mhz": 2140.0,
        "band": 3,
        "pci": 37,
        "duplex": "FDD",
        "cp": "normal",
        "signal_db": -18.2,
        "snr_db": 11.4,
        "sib1": False,
        "weak": False,
        "sss": 0.873,
    }
    record.update(overrides)
    return record


def lte_mib(**overrides):
    record = lte(prb=50, ports=2, offset_hz=-125.0, xtal_ppb=17)
    record.update(overrides)
    return record


def lte_sib1(**overrides):
    record = lte_mib(
        sib1=True,
        plmn=["001-01"],
        tac=1,
        cell_id=1234567,
        barred=False,
    )
    record.update(overrides)
    return record


def nr(**overrides):
    record = {
        "type": "nr",
        "mhz": 2140.0,
        "band": 1,
        "u": 1,
        "scs_khz": 15,
        "pci": 123,
        "mib": False,
        "sss": 0.75,
        "signal_db": -12.3,
        "snr_db": 9.8,
        "offset_hz": 120.0,
        "xtal_ppb": -120,
        "hz": 340.0,
    }
    record.update(overrides)
    return record


def nr_mib(**overrides):
    record = nr(
        mib=True,
        ssb=2,
        sfn=456,
        half=1,
        kssb=0,
        sib1_present=True,
        sib1_scs=15,
        dmrs=2,
        coreset0=6,
        ss0=0,
        barred=False,
    )
    record.update(overrides)
    return record


def nr_ok(**overrides):
    record = nr_mib(
        sib1_state="ok",
        sib1_bytes=48,
        plmn=["286-01", "310-260"],
        tac=1234,
        nci=56789,
        operator_reserved=False,
        reserved_other=False,
        operator="Turkcell",
    )
    record.update(overrides)
    return record


def nr_redacted_ok(**overrides):
    record = nr_ok(redacted=True)
    for field in NR_SENSITIVE_FIELDS:
        record.pop(field, None)
    record.update(overrides)
    return record


def summary(**overrides):
    record = {
        "type": "summary",
        "points": 340,
        "skipped": 88,
        "unreachable": 1,
        "uncaptured": 2,
        "cells": 12,
        "seconds": 41.25,
    }
    record.update(overrides)
    return record


def stages(**overrides):
    record = {
        "capture_ms": 123.0,
        "search_ms": 456.0,
        "sss_ms": 78.0,
        "mib_ms": 90.0,
        "sib1_ms": 12.0,
    }
    record.update(overrides)
    return record


def _collect_keywords(schema, found):
    if isinstance(schema, dict):
        for keyword, value in schema.items():
            found.add(keyword)
            if keyword == "$defs":
                for subschema in value.values():
                    _collect_keywords(subschema, found)
            elif keyword == "properties":
                for subschema in value.values():
                    _collect_keywords(subschema, found)
            elif keyword in ("allOf", "anyOf", "oneOf"):
                for subschema in value:
                    _collect_keywords(subschema, found)
            elif keyword in ("not", "if", "then", "else", "items", "additionalProperties"):
                _collect_keywords(value, found)
    return found


class BaseCase(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.schemas = v.SchemaSet(SCHEMA_DIR)

    def validate_record(self, record, record_type=None):
        record_type = record_type or record["type"]
        document, pointer = self.schemas.route(record_type)
        return document.validate(record, pointer=pointer, path="%s[0]" % record_type)

    def assertValid(self, record, message=None):
        errors = self.validate_record(record)
        self.assertEqual(
            [],
            ["%s: %s" % (error.path, error.message) for error in errors],
            message,
        )
        report = v.validate_log([json.dumps(record) + "\n"], self.schemas, "mem")
        self.assertEqual([], report.errors, message)
        self.assertEqual(1, report.records)

    def assertInvalid(self, record, *fragments):
        errors = self.validate_record(record)
        rendered = ["%s: %s" % (error.path, error.message) for error in errors]
        self.assertTrue(rendered, "expected invalid record: %r" % (record,))
        joined = "\n".join(rendered)
        for fragment in fragments:
            self.assertIn(
                fragment,
                joined,
                "expected error for %r to mention %r, got:\n%s" % (record, fragment, joined),
            )
        report = v.validate_log([json.dumps(record) + "\n"], self.schemas, "mem")
        self.assertTrue(report.errors)
        self.assertEqual(1, report.records)
        return joined


# ---------------------------------------------------------------------------------------------
# Schema documents and the validator's own keyword support.
# ---------------------------------------------------------------------------------------------


class TestSchemaDocuments(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.scan_text = (SCHEMA_DIR / "scan-v2.json").read_text(encoding="utf-8")
        cls.nr_text = (SCHEMA_DIR / "nr-scan-v2.json").read_text(encoding="utf-8")

        def reject(token):
            raise ValueError("non-finite constant %r" % token)

        cls.scan = json.loads(cls.scan_text, parse_constant=reject)
        cls.nr = json.loads(cls.nr_text, parse_constant=reject)
        cls.schemas = v.SchemaSet(SCHEMA_DIR)

    def test_schema_files_are_valid_json(self):
        self.assertIsInstance(self.scan, dict)
        self.assertIsInstance(self.nr, dict)

    def test_schema_metadata_is_coherent(self):
        for name, schema in (("scan-v2.json", self.scan), ("nr-scan-v2.json", self.nr)):
            with self.subTest(schema=name):
                self.assertEqual(schema["$schema"], DRAFT_2020_12)
                self.assertEqual(schema["$id"], name)
                self.assertIsInstance(schema["title"], str)
                self.assertTrue(schema["title"].strip())
                self.assertIsInstance(schema["description"], str)
                self.assertTrue(schema["description"].strip())
                self.assertIn("$defs", schema)

        self.assertEqual(self.scan["$ref"], "#/$defs/lte_cell")
        self.assertEqual(self.nr["$ref"], "#/$defs/nr_cell")
        self.assertIn("summary", self.scan["$defs"])
        self.assertIn("lte_cell", self.scan["$defs"])
        self.assertIn("nr_cell", self.nr["$defs"])
        self.assertIs(self.schemas.route("summary")[0], self.schemas.lte_schema)
        self.assertEqual(self.schemas.route("summary")[1], "#/$defs/summary")
        self.assertIs(self.schemas.route("lte")[0], self.schemas.lte_schema)
        self.assertIs(self.schemas.route("nr")[0], self.schemas.nr_schema)

    def test_schema_uses_only_supported_keywords(self):
        used = set()
        _collect_keywords(self.scan, used)
        _collect_keywords(self.nr, used)
        self.assertTrue(used)
        unknown = used - v.SUPPORTED_KEYWORDS
        self.assertEqual(set(), unknown)
        # The subset the schemas are expected to rely on.
        for keyword in (
            "$ref",
            "$defs",
            "type",
            "const",
            "enum",
            "minimum",
            "maximum",
            "required",
            "properties",
            "additionalProperties",
            "items",
            "allOf",
            "anyOf",
            "not",
            "if",
            "then",
            "else",
            "maxItems",
            "pattern",
        ):
            self.assertIn(keyword, used, keyword)

    def test_schema_descriptions_cover_redaction_and_nr_sib1(self):
        nr_description = self.nr["description"]
        self.assertIn("redacted", nr_description)
        self.assertIn("sib1_state", nr_description)
        self.assertIn("scan-v2.json#/$defs/summary", nr_description)
        lte_description = self.scan["description"]
        self.assertIn("redacted", lte_description)
        self.assertIn("prb", lte_description)
        self.assertIn("JSON ", lte_description)
        self.assertIn("summary", lte_description)
        self.assertIn("redacted", self.nr["$defs"]["nr_cell"]["properties"]["redacted"]["description"])
        self.assertIn("redacted", self.scan["$defs"]["lte_cell"]["properties"]["redacted"]["description"])
        self.assertIn("JSON ", self.scan["$defs"]["summary"]["description"])

    def test_no_stale_todo_or_not_emitted_claims(self):
        for name, text in (("scan-v2.json", self.scan_text), ("nr-scan-v2.json", self.nr_text)):
            with self.subTest(schema=name):
                self.assertNotIn("TODO", text)
                self.assertNotIn("not emitted", text)
                self.assertNotIn("must gain", text)
                self.assertNotIn("when struct nr_cell carries", text)

    def test_unsupported_keyword_fails_loudly(self):
        with self.assertRaises(v.SchemaError) as raised:
            v.SchemaDocument({"type": "object", "minProperties": 1}, "bad.json")
        self.assertIn("minProperties", str(raised.exception))
        self.assertIn("unsupported keyword", str(raised.exception))

    def test_unsupported_keyword_nested_fails_loudly(self):
        for schema in (
            {"$defs": {"x": {"type": "object", "patternProperties": {}}}},
            {"type": "object", "properties": {"x": {"$comment": "ok", "format": "uri"}}},
            {"type": "array", "items": {"type": "string", "maxLength": 3}},
            {"allOf": [{"type": "object", "dependentRequired": {"a": ["b"]}}]},
            {"type": "object", "if": {"properties": {"a": {"const": 1}}}, "then": {"required": ["b"]}, "else": {"required": ["c"], "propertyNames": {"pattern": "x"}}},
        ):
            with self.subTest(schema=schema):
                with self.assertRaises(v.SchemaError):
                    v.SchemaDocument(schema, "bad.json")

    def test_malformed_schema_values_fail(self):
        for schema in (
            {"type": "object", "properties": "nope"},
            {"type": "object", "required": "pci"},
            {"type": "object", "required": [1]},
            {"type": "int"},
            {"type": []},
            {"type": ["integer", "bogus"]},
            {"type": "object", "properties": {"x": {"minimum": "0"}}},
            {"type": "object", "properties": {"x": {"pattern": "["}}},
            {"type": "object", "properties": {"x": {"enum": []}}},
            {"type": "object", "properties": {"x": {"type": "array", "minItems": -1}}},
            {"type": "object", "properties": {"x": {"type": "array", "uniqueItems": "yes"}}},
            {"type": "object", "then": {"required": ["x"]}},
            {"type": "object", "else": {"required": ["x"]}},
            {"type": "array", "items": [{"type": "string"}]},
            {"allOf": []},
            {"not": "nope"},
            {"title": 5},
        ):
            with self.subTest(schema=schema):
                with self.assertRaises(v.SchemaError):
                    v.SchemaDocument(schema, "bad.json")

    def test_additional_properties_must_be_boolean(self):
        with self.assertRaises(v.SchemaError) as raised:
            v.SchemaDocument({"type": "object", "additionalProperties": {"type": "string"}}, "bad.json")
        self.assertIn("additionalProperties", str(raised.exception))

    def test_external_and_unresolved_refs_fail(self):
        for schema in (
            {"$ref": "other.json#/$defs/x"},
            {"$ref": "#/$defs/nope"},
            {"$ref": "#nope"},
            {"$ref": 5},
            {"$defs": {"x": {"$ref": "https://example.com/schema.json"}}},
            {"properties": {"x": {"$ref": "#/title"}}, "title": "not a schema"},
        ):
            with self.subTest(schema=schema):
                with self.assertRaises(v.SchemaError):
                    v.SchemaDocument(schema, "bad.json")

    def test_missing_summary_definition_is_a_schema_error(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            incomplete = dict(self.scan)
            incomplete["$defs"] = {"lte_cell": self.scan["$defs"]["lte_cell"]}
            (directory / "scan-v2.json").write_text(json.dumps(incomplete), encoding="utf-8")
            shutil.copyfile(SCHEMA_DIR / "nr-scan-v2.json", directory / "nr-scan-v2.json")
            with self.assertRaises(v.SchemaError) as raised:
                v.SchemaSet(directory)
            self.assertIn("summary", str(raised.exception))

    def test_schema_files_with_nonfinite_number_fail(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            (directory / "scan-v2.json").write_text('{"type":"object","minimum":NaN}', encoding="utf-8")
            with self.assertRaises(v.SchemaError):
                v.load_schema(directory / "scan-v2.json")


class TestValidatorKeywords(unittest.TestCase):
    """Direct tests for the draft 2020-12 subset implemented in validate_scan_schema.py."""

    def assertNoErrors(self, document, instance, **kwargs):
        errors = document.validate(instance, **kwargs)
        self.assertEqual([], [(error.path, error.message) for error in errors])

    def assertErrors(self, document, instance, **kwargs):
        errors = document.validate(instance, **kwargs)
        self.assertTrue(errors, "expected errors for %r" % (instance,))
        return errors

    def test_type_integer_vs_number_and_booleans(self):
        document = v.SchemaDocument(
            {
                "type": "object",
                "properties": {
                    "i": {"type": "integer"},
                    "n": {"type": "number"},
                    "b": {"type": "boolean"},
                    "s": {"type": "string"},
                    "a": {"type": "array"},
                    "o": {"type": "object"},
                    "z": {"type": "null"},
                },
                "required": ["i", "n"],
                "additionalProperties": False,
            }
        )
        self.assertNoErrors(document, {"i": 3, "n": 4})
        self.assertNoErrors(document, {"i": 3.0, "n": 4.0})
        self.assertNoErrors(document, {"i": 3, "n": 4, "b": True, "s": "x", "a": [], "o": {}, "z": None})

        # 3.5 is a number but not an integer.
        errors = self.assertErrors(document, {"i": 3.5, "n": 4})
        self.assertEqual(errors[0].path, "i")
        self.assertIn("expected 'integer', got 'number'", errors[0].message)

        # Booleans are not numbers or integers (True == 1 in Python, but not in JSON).
        errors = self.assertErrors(document, {"i": True, "n": 4})
        self.assertEqual(errors[0].path, "i")
        self.assertIn("expected 'integer', got 'boolean'", errors[0].message)
        errors = self.assertErrors(document, {"i": 3, "n": True})
        self.assertEqual(errors[0].path, "n")
        self.assertIn("expected 'number', got 'boolean'", errors[0].message)

        errors = self.assertErrors(document, {"i": 3, "n": 4, "b": 0})
        self.assertIn("expected 'boolean', got 'integer'", errors[0].message)

    def test_type_can_be_a_list(self):
        document = v.SchemaDocument({"properties": {"v": {"type": ["integer", "null"]}}})
        self.assertNoErrors(document, {"v": 1})
        self.assertNoErrors(document, {"v": None})
        errors = self.assertErrors(document, {"v": "1"})
        self.assertEqual(errors[0].path, "v")
        self.assertIn("expected 'integer' or 'null'", errors[0].message)

    def test_boolean_schemas(self):
        document = v.SchemaDocument(
            {
                "type": "object",
                "properties": {"allowed": True, "banned": False},
                "additionalProperties": False,
            }
        )
        self.assertNoErrors(document, {"allowed": {"anything": [1, 2]}})
        errors = self.assertErrors(document, {"banned": 1})
        self.assertEqual(errors[0].path, "banned")
        self.assertEqual(errors[0].message, "not allowed here")
        self.assertErrors(document, 5)  # the root is an object schema, so 5 fails

    def test_const_and_enum_use_json_equality(self):
        document = v.SchemaDocument(
            {
                "type": "object",
                "properties": {
                    "one": {"const": 1},
                    "flag": {"const": True},
                    "kind": {"enum": [1, "a", False]},
                },
            }
        )
        self.assertNoErrors(document, {"one": 1})
        self.assertNoErrors(document, {"one": 1.0})
        self.assertNoErrors(document, {"flag": True})
        self.assertNoErrors(document, {"kind": 1})
        self.assertNoErrors(document, {"kind": 1.0})
        self.assertNoErrors(document, {"kind": "a"})
        self.assertNoErrors(document, {"kind": False})

        errors = self.assertErrors(document, {"one": True})
        self.assertEqual(errors[0].path, "one")
        self.assertIn("must equal 1", errors[0].message)
        errors = self.assertErrors(document, {"flag": 1})
        self.assertEqual(errors[0].path, "flag")
        self.assertIn("must equal true", errors[0].message)
        errors = self.assertErrors(document, {"kind": True})
        self.assertEqual(errors[0].path, "kind")
        self.assertIn("must be one of", errors[0].message)

    def test_minimum_and_maximum(self):
        document = v.SchemaDocument({"properties": {"v": {"type": "number", "minimum": -1, "maximum": 2}}})
        self.assertNoErrors(document, {"v": -1})
        self.assertNoErrors(document, {"v": 2})
        self.assertNoErrors(document, {"v": 1.5})
        errors = self.assertErrors(document, {"v": -1.01})
        self.assertEqual(errors[0].path, "v")
        self.assertIn("below minimum", errors[0].message)
        errors = self.assertErrors(document, {"v": 2.01})
        self.assertEqual(errors[0].path, "v")
        self.assertIn("above maximum", errors[0].message)
        # minimum/maximum only apply to numbers; another keyword must reject the type.
        lenient = v.SchemaDocument({"minimum": 5})
        self.assertNoErrors(lenient, "not a number")
        self.assertNoErrors(lenient, True)

    def test_required_properties_and_additional_properties(self):
        document = v.SchemaDocument(
            {
                "type": "object",
                "properties": {"a": {"type": "integer"}, "b": {"type": "string"}},
                "required": ["a", "b"],
                "additionalProperties": False,
            }
        )
        self.assertNoErrors(document, {"a": 1, "b": "x"})
        errors = self.assertErrors(document, {"a": 1})
        self.assertEqual([(e.path, e.message) for e in errors], [("b", "required")])
        errors = self.assertErrors(document, {"a": 1, "b": "x", "c": 2})
        self.assertEqual(errors[0].path, "c")
        self.assertIn("additional property", errors[0].message)
        self.assertErrors(document, {"a": True, "b": "x"})

        open_document = v.SchemaDocument({"type": "object", "properties": {"a": {"type": "integer"}}})
        self.assertNoErrors(open_document, {"a": 1, "extra": "allowed"})

    def test_items_min_max_and_unique_items(self):
        document = v.SchemaDocument(
            {
                "type": "array",
                "items": {"type": "integer"},
                "minItems": 1,
                "maxItems": 2,
                "uniqueItems": True,
            }
        )
        self.assertNoErrors(document, [1])
        self.assertNoErrors(document, [1, 2])
        errors = self.assertErrors(document, [])
        self.assertIn("minimum is 1", errors[0].message)
        errors = self.assertErrors(document, [1, 2, 3])
        self.assertIn("maximum is 2", errors[0].message)
        errors = self.assertErrors(document, [1, 1])
        self.assertEqual(errors[0].path, "[1]")
        self.assertIn("uniqueItems", errors[0].message)
        errors = self.assertErrors(document, [1, "x"])
        self.assertEqual(errors[0].path, "[1]")
        self.assertIn("expected 'integer'", errors[0].message)
        # JSON equality: 1 and 1.0 are duplicates, true and 1 are not.
        unique_only = v.SchemaDocument({"type": "array", "uniqueItems": True})
        self.assertErrors(unique_only, [1, 1.0])
        self.assertNoErrors(unique_only, [1, True])
        self.assertNoErrors(unique_only, [False, 0])

    def test_all_of_any_of_one_of_not(self):
        all_of = v.SchemaDocument({"allOf": [{"type": "integer", "minimum": 0}, {"maximum": 10}]})
        self.assertNoErrors(all_of, 5)
        self.assertErrors(all_of, -1)
        self.assertErrors(all_of, 11)
        self.assertErrors(all_of, "5")

        any_of = v.SchemaDocument({"anyOf": [{"type": "string"}, {"type": "integer", "minimum": 10}]})
        self.assertNoErrors(any_of, "x")
        self.assertNoErrors(any_of, 10)
        errors = self.assertErrors(any_of, 9)
        self.assertIn("anyOf", errors[0].message)

        one_of = v.SchemaDocument({"oneOf": [{"type": "number"}, {"type": "integer"}]})
        self.assertNoErrors(one_of, 1.5)
        errors = self.assertErrors(one_of, 1)  # matches both branches
        self.assertIn("matches 2 schemas in oneOf", errors[0].message)
        errors = self.assertErrors(one_of, "x")  # matches neither
        self.assertIn("does not match any schema in oneOf", errors[0].message)

        negated = v.SchemaDocument({"not": {"type": "string"}})
        self.assertNoErrors(negated, 1)
        errors = self.assertErrors(negated, "x")
        self.assertIn("not", errors[0].message)

    def test_if_then_else(self):
        document = v.SchemaDocument(
            {
                "type": "object",
                "properties": {"kind": {"enum": ["a", "b"]}},
                "required": ["kind"],
                "if": {"properties": {"kind": {"const": "a"}}, "required": ["kind"]},
                "then": {"required": ["x"]},
                "else": {"required": ["y"]},
            }
        )
        self.assertNoErrors(document, {"kind": "a", "x": 1})
        errors = self.assertErrors(document, {"kind": "a"})
        self.assertEqual([(e.path, e.message) for e in errors], [("x", "required")])
        self.assertNoErrors(document, {"kind": "b", "y": 1})
        errors = self.assertErrors(document, {"kind": "b"})
        self.assertEqual([(e.path, e.message) for e in errors], [("y", "required")])
        self.assertErrors(document, {"x": 1})  # kind missing: if fails, else requires y

    def test_local_refs_and_ref_siblings(self):
        document = v.SchemaDocument(
            {
                "$defs": {"pos": {"type": "integer", "minimum": 1}},
                "type": "object",
                "properties": {
                    "a": {"$ref": "#/$defs/pos"},
                    "b": {"$ref": "#/properties/a"},
                    "c": {"$ref": "#/$defs/pos", "maximum": 5},
                },
            }
        )
        self.assertNoErrors(document, {"a": 1, "b": 2, "c": 5})
        errors = self.assertErrors(document, {"a": 0})
        self.assertEqual(errors[0].path, "a")
        self.assertIn("below minimum", errors[0].message)
        self.assertErrors(document, {"b": 0})
        # A $ref applies together with its sibling keywords (draft 2020-12).
        errors = self.assertErrors(document, {"c": 6})
        self.assertEqual(errors[0].path, "c")
        self.assertIn("above maximum", errors[0].message)

        root_ref = v.SchemaDocument(
            {
                "$defs": {"cell": {"type": "object", "required": ["type"], "properties": {"type": {"const": "x"}}}},
                "$ref": "#/$defs/cell",
            }
        )
        self.assertNoErrors(root_ref, {"type": "x"})
        errors = self.assertErrors(root_ref, {})
        self.assertEqual([(e.path, e.message) for e in errors], [("type", "required")])

    def test_pattern_and_nested_error_paths(self):
        document = v.SchemaDocument(
            {
                "type": "object",
                "properties": {
                    "plmn": {
                        "type": "array",
                        "items": {"type": "string", "pattern": "^[0-9]{3}-[0-9]{2,3}$"},
                    }
                },
            }
        )
        self.assertNoErrors(document, {"plmn": ["001-01", "310-260", "262-07"]})
        errors = self.assertErrors(document, {"plmn": ["001-01", "bad"]})
        self.assertEqual(errors[0].path, "plmn[1]")
        self.assertIn("does not match pattern", errors[0].message)

        nested = v.SchemaDocument(
            {
                "type": "object",
                "required": ["items"],
                "properties": {
                    "items": {
                        "type": "array",
                        "items": {
                            "type": "object",
                            "required": ["name"],
                            "properties": {"name": {"type": "string"}},
                            "additionalProperties": False,
                        },
                    }
                },
            }
        )
        errors = nested.validate({"items": [{"name": "ok"}, {}]}, path="rec")
        self.assertEqual([(e.path, e.message) for e in errors], [("rec.items[1].name", "required")])

        errors = nested.validate({"items": [{"name": "ok"}, {"name": "x", "extra": 1}]}, path="rec")
        self.assertEqual(errors[0].path, "rec.items[1].extra")


# ---------------------------------------------------------------------------------------------
# LTE records.
# ---------------------------------------------------------------------------------------------


class TestLteValid(BaseCase):
    def test_minimal_no_mib_no_sib1(self):
        self.assertValid(lte())

    def test_mib_without_sib1(self):
        self.assertValid(lte_mib())

    def test_sib1_without_tdd(self):
        self.assertValid(lte_sib1())

    def test_sib1_with_tdd(self):
        record = lte_sib1(tdd_config=2, tdd_ssp=7, tdd_special=7)
        self.assertValid(record)

    def test_sib1_with_tdd_zero_values(self):
        self.assertValid(lte_sib1(tdd_config=0, tdd_ssp=0, tdd_special=0))

    def test_sib1_with_maximum_tdd_values(self):
        self.assertValid(lte_sib1(tdd_config=6, tdd_ssp=8, tdd_special=8))

    def test_sib1_empty_plmn_list(self):
        self.assertValid(lte_sib1(plmn=[]))

    def test_sib1_six_plmns(self):
        self.assertValid(lte_sib1(plmn=["262-0%d" % i for i in range(1, 7)]))

    def test_plmn_mnc_two_and_three_digits(self):
        self.assertValid(lte_sib1(plmn=["001-01", "310-260", "286-01", "234-015"]))

    def test_redacted_sib1_keeps_barred_and_tdd(self):
        record = lte_mib(
            sib1=True,
            barred=True,
            tdd_config=3,
            tdd_ssp=2,
            tdd_special=2,
            redacted=True,
        )
        self.assertValid(record)
        for field in ("plmn", "tac", "cell_id"):
            self.assertNotIn(field, record)
        self.assertEqual(record["barred"], True)

    def test_redacted_sib1_without_tdd(self):
        record = lte_sib1(redacted=True, barred=False)
        for field in ("plmn", "tac", "cell_id"):
            record.pop(field)
        self.assertValid(record)

    def test_redacted_record_without_sib1(self):
        self.assertValid(lte(redacted=True))
        self.assertValid(lte_mib(redacted=True))

    def test_extended_cp_and_tdd_duplex(self):
        self.assertValid(lte(duplex="TDD", cp="extended"))
        self.assertValid(lte_mib(duplex="TDD", cp="extended"))

    def test_boundary_values(self):
        self.assertValid(lte(pci=0, band=0, sss=0, sib1=False))
        self.assertValid(lte(pci=503, sss=1, mhz=0))
        self.assertValid(lte_sib1(tac=0, cell_id=0, plmn=["000-00"]))
        self.assertValid(lte_sib1(tac=65535, cell_id=268435455))
        self.assertValid(lte_mib(prb=1, ports=1))
        self.assertValid(lte_mib(prb=110, ports=4))

    def test_sanitized_zero_values(self):
        self.assertValid(lte_mib(signal_db=0.0, snr_db=0.0, sss=0.0, offset_hz=0.0))


class TestLteInvalid(BaseCase):
    def test_missing_required_field(self):
        for field in (
            "type",
            "mhz",
            "band",
            "pci",
            "duplex",
            "cp",
            "signal_db",
            "snr_db",
            "sib1",
            "weak",
            "sss",
        ):
            with self.subTest(field=field):
                record = lte()
                del record[field]
                if field == "type":
                    report = v.validate_log([json.dumps(record) + "\n"], self.schemas, "mem")
                    self.assertTrue(any("no 'type' discriminator" in e for e in report.errors))
                else:
                    self.assertInvalid(record, "lte[0].%s: required" % field)

    def test_additional_property(self):
        self.assertInvalid(lte(imei="123456789012345"), "lte[0].imei: not allowed here (additional property)")
        self.assertInvalid(lte_mib(extra_field=1), "lte[0].extra_field: not allowed here (additional property)")

    def test_wrong_enum(self):
        self.assertInvalid(lte(duplex="FDM"), "lte[0].duplex: must be one of")
        self.assertInvalid(lte(cp="short"), "lte[0].cp: must be one of")
        self.assertInvalid(lte(duplex="fdd"), "lte[0].duplex: must be one of")

    def test_out_of_range_values(self):
        cases = (
            (lte(pci=504), "lte[0].pci: value 504 is above maximum 503"),
            (lte(pci=-1), "lte[0].pci: value -1 is below minimum 0"),
            (lte(sss=1.0001), "lte[0].sss: value 1.0001 is above maximum 1"),
            (lte(sss=-0.001), "lte[0].sss: value -0.001 is below minimum 0"),
            (lte(band=-1), "lte[0].band: value -1 is below minimum 0"),
            (lte(mhz=-0.1), "lte[0].mhz: value -0.1 is below minimum 0"),
            (lte_mib(prb=0), "lte[0].prb: value 0 is below minimum 1"),
            (lte_mib(prb=111), "lte[0].prb: value 111 is above maximum 110"),
            (lte_mib(ports=0), "lte[0].ports: value 0 is below minimum 1"),
            (lte_mib(ports=5), "lte[0].ports: value 5 is above maximum 4"),
            (lte_sib1(tac=65536), "lte[0].tac: value 65536 is above maximum 65535"),
            (lte_sib1(tac=-1), "lte[0].tac: value -1 is below minimum 0"),
            (lte_sib1(cell_id=268435456), "lte[0].cell_id: value 268435456 is above maximum 268435455"),
            (
                lte_sib1(tdd_config=7, tdd_ssp=0, tdd_special=0),
                "lte[0].tdd_config: value 7 is above maximum 6",
            ),
            (
                lte_sib1(tdd_config=0, tdd_ssp=9, tdd_special=9),
                "lte[0].tdd_ssp: value 9 is above maximum 8",
            ),
            (
                lte_sib1(tdd_config=0, tdd_ssp=0, tdd_special=9),
                "lte[0].tdd_special: value 9 is above maximum 8",
            ),
        )
        for record, fragment in cases:
            with self.subTest(fragment=fragment):
                self.assertInvalid(record, fragment)

    def test_prb_requires_companions(self):
        record = lte_mib()
        for field in ("ports", "offset_hz", "xtal_ppb"):
            del record[field]
        joined = self.assertInvalid(
            record,
            "lte[0].ports: required",
            "lte[0].offset_hz: required",
            "lte[0].xtal_ppb: required",
        )
        self.assertNotIn("lte[0].prb: required", joined)
        for field in ("ports", "offset_hz", "xtal_ppb"):
            with self.subTest(field=field):
                record = lte_mib()
                del record[field]
                self.assertInvalid(record, "lte[0].%s: required" % field)

    def test_mib_companions_without_prb(self):
        for field, value in (("ports", 2), ("offset_hz", -125.0), ("xtal_ppb", 17)):
            with self.subTest(field=field):
                record = lte()
                record[field] = value
                self.assertInvalid(record, "lte[0].%s: not allowed here" % field)
        record = lte_mib()
        del record["prb"]
        joined = self.assertInvalid(
            record,
            "lte[0].ports: not allowed here",
            "lte[0].offset_hz: not allowed here",
            "lte[0].xtal_ppb: not allowed here",
        )
        self.assertNotIn("lte[0].prb: required", joined)

    def test_sib1_fields_forbidden_when_sib1_false(self):
        cases = (
            ("plmn", ["001-01"]),
            ("tac", 1),
            ("cell_id", 1234567),
            ("barred", False),
            ("tdd_config", 2),
            ("tdd_ssp", 7),
            ("tdd_special", 7),
        )
        for field, value in cases:
            with self.subTest(field=field):
                record = lte()
                record[field] = value
                self.assertInvalid(record, "lte[0].%s: not allowed here" % field)

        # All TDD fields together with sib1 false are still forbidden.
        record = lte(tdd_config=2, tdd_ssp=7, tdd_special=7)
        self.assertInvalid(
            record,
            "lte[0].tdd_config: not allowed here",
            "lte[0].tdd_ssp: not allowed here",
            "lte[0].tdd_special: not allowed here",
        )

    def test_unredacted_sib1_requires_identity_fields(self):
        for field in ("plmn", "tac", "cell_id"):
            with self.subTest(field=field):
                record = lte_sib1()
                del record[field]
                self.assertInvalid(record, "lte[0].%s: required" % field)

    def test_barred_required_when_sib1_true(self):
        record = lte_sib1()
        del record["barred"]
        self.assertInvalid(record, "lte[0].barred: required")

        record = lte_sib1(redacted=True)
        for field in ("plmn", "tac", "cell_id"):
            record.pop(field, None)
        del record["barred"]
        self.assertInvalid(record, "lte[0].barred: required")

    def test_redacted_forbids_sensitive_fields(self):
        record = lte_sib1(redacted=True)
        joined = self.assertInvalid(
            record,
            "lte[0].plmn: not allowed here",
            "lte[0].tac: not allowed here",
            "lte[0].cell_id: not allowed here",
        )
        self.assertNotIn("lte[0].barred: not allowed here", joined)
        # Individually as well.
        for field, value in (("plmn", ["001-01"]), ("tac", 1), ("cell_id", 1234567)):
            with self.subTest(field=field):
                record = lte_sib1(redacted=True)
                for other in ("plmn", "tac", "cell_id"):
                    record.pop(other, None)
                record[field] = value
                self.assertInvalid(record, "lte[0].%s: not allowed here" % field)

    def test_redacted_must_be_true(self):
        for value in (False, 1, "true", None):
            with self.subTest(value=value):
                self.assertInvalid(lte(redacted=value), "lte[0].redacted: must equal true")

    def test_tdd_fields_must_be_together(self):
        for subset in (
            {"tdd_config": 2},
            {"tdd_ssp": 7},
            {"tdd_special": 7},
            {"tdd_config": 2, "tdd_ssp": 7},
            {"tdd_config": 2, "tdd_special": 7},
            {"tdd_ssp": 7, "tdd_special": 7},
        ):
            with self.subTest(subset=subset):
                record = lte_sib1()
                record.update(subset)
                missing = [f for f in ("tdd_config", "tdd_ssp", "tdd_special") if f not in subset]
                self.assertInvalid(record, *["lte[0].%s: required" % f for f in missing])

    def test_plmn_limits_and_pattern(self):
        self.assertInvalid(
            lte_sib1(plmn=["262-0%d" % i for i in range(1, 8)]),
            "lte[0].plmn: array has 7 item(s); maximum is 6",
        )
        for bad in ("001-1", "001-01x", "1001-01", "001-0a", "00101", ""):
            with self.subTest(plmn=bad):
                self.assertInvalid(lte_sib1(plmn=[bad]), "lte[0].plmn[0]: does not match pattern")
        self.assertInvalid(lte_sib1(plmn="001-01"), "lte[0].plmn: expected 'array', got 'string'")
        self.assertInvalid(lte_sib1(plmn=[1]), "lte[0].plmn[0]: expected 'string', got 'integer'")

    def test_wrong_types(self):
        cases = (
            (lte(mhz="2140.0"), "lte[0].mhz: expected 'number', got 'string'"),
            (lte(band=3.5), "lte[0].band: expected 'integer', got 'number'"),
            (lte(pci=True), "lte[0].pci: expected 'integer', got 'boolean'"),
            (lte(sib1="true"), "lte[0].sib1: expected 'boolean', got 'string'"),
            (lte(weak=0), "lte[0].weak: expected 'boolean', got 'integer'"),
            (lte(sss="0.873"), "lte[0].sss: expected 'number', got 'string'"),
            (lte_mib(prb=50.5), "lte[0].prb: expected 'integer', got 'number'"),
            (lte_mib(ports="2"), "lte[0].ports: expected 'integer', got 'string'"),
            (lte_mib(xtal_ppb=1.5), "lte[0].xtal_ppb: expected 'integer', got 'number'"),
            (lte_sib1(tac="1"), "lte[0].tac: expected 'integer', got 'string'"),
        )
        for record, fragment in cases:
            with self.subTest(fragment=fragment):
                self.assertInvalid(record, fragment)


# ---------------------------------------------------------------------------------------------
# NR records.
# ---------------------------------------------------------------------------------------------


class TestNrValid(BaseCase):
    def test_no_mib(self):
        self.assertValid(nr())

    def test_mib_not_tried(self):
        record = nr_mib()
        self.assertNotIn("sib1_state", record)
        self.assertValid(record)

    def test_mib_with_non_ok_states(self):
        for state in ("unsupported", "no_memory", "not_read"):
            with self.subTest(state=state):
                record = nr_mib(sib1_state=state)
                self.assertValid(record)

    def test_state_ok_with_operator(self):
        record = nr_ok()
        self.assertEqual(record["operator"], "Turkcell")
        self.assertValid(record)

    def test_state_ok_without_operator(self):
        record = nr_ok()
        del record["operator"]
        self.assertValid(record)

    def test_state_ok_empty_plmn_list(self):
        self.assertValid(nr_ok(plmn=[]))

    def test_state_ok_twelve_plmns(self):
        self.assertValid(nr_ok(plmn=["001-%02d" % i for i in range(1, 13)]))

    def test_redacted_state_ok(self):
        record = nr_redacted_ok()
        self.assertEqual(record["sib1_state"], "ok")
        self.assertEqual(record["sib1_bytes"], 48)
        for field in NR_SENSITIVE_FIELDS:
            self.assertNotIn(field, record)
        self.assertValid(record)

    def test_redacted_state_ok_without_operator_but_other_fields_present(self):
        # Different shape: no optional operator was ever emitted, but redacted still keeps
        # sib1_state/sib1_bytes and MIB fields.
        record = nr_ok(redacted=True)
        for field in NR_SENSITIVE_FIELDS:
            record.pop(field, None)
        self.assertValid(record)

    def test_redacted_state_unsupported(self):
        self.assertValid(nr_mib(sib1_state="unsupported", redacted=True))
        self.assertValid(nr_mib(sib1_state="no_memory", redacted=True))
        self.assertValid(nr_mib(sib1_state="not_read", redacted=True))

    def test_redacted_without_mib(self):
        record = nr(redacted=True)
        self.assertValid(record)
        self.assertValid(nr_mib(redacted=True))

    def test_kssb_boundaries_and_sib1_present(self):
        self.assertValid(nr_mib(kssb=23, sib1_present=True))
        self.assertValid(nr_mib(kssb=24, sib1_present=False, sib1_state="unsupported"))
        self.assertValid(nr_mib(kssb=31, sib1_present=False))

    def test_u_and_scs_values(self):
        self.assertValid(nr(u=2, scs_khz=30, mhz=2188.0))
        self.assertValid(nr(u=1, scs_khz=15))
        self.assertValid(nr_mib(u=2, scs_khz=30, sib1_scs=30))

    def test_boundary_values(self):
        self.assertValid(nr(pci=0, band=1, mhz=0, sss=0, xtal_ppb=0))
        self.assertValid(nr(pci=1007, sss=1))
        self.assertValid(nr_mib(ssb=0, sfn=0, half=0, kssb=0, coreset0=0, ss0=0, dmrs=2, sib1_scs=15))
        self.assertValid(nr_mib(ssb=7, sfn=1023, half=1, kssb=31, coreset0=15, ss0=15, dmrs=3, sib1_scs=30))
        self.assertValid(nr_ok(sib1_bytes=0, tac=0, nci=0, plmn=["000-00"]))
        self.assertValid(nr_ok(tac=16777215, nci=68719476735))
        self.assertValid(nr_ok(operator_reserved=True, reserved_other=True))

    def test_sanitized_zero_values(self):
        self.assertValid(
            nr(mib=False, signal_db=0.0, snr_db=0.0, offset_hz=0.0, hz=0.0, sss=0.0, xtal_ppb=0)
        )


class TestNrInvalid(BaseCase):
    def test_missing_required_field(self):
        for field in (
            "type",
            "mhz",
            "band",
            "u",
            "scs_khz",
            "pci",
            "mib",
            "sss",
            "signal_db",
            "snr_db",
            "offset_hz",
            "xtal_ppb",
            "hz",
        ):
            with self.subTest(field=field):
                record = nr()
                del record[field]
                if field == "type":
                    report = v.validate_log([json.dumps(record) + "\n"], self.schemas, "mem")
                    self.assertTrue(any("no 'type' discriminator" in e for e in report.errors))
                else:
                    self.assertInvalid(record, "nr[0].%s: required" % field)

    def test_additional_property(self):
        self.assertInvalid(nr(vendor="x"), "nr[0].vendor: not allowed here (additional property)")
        self.assertInvalid(nr_ok(imei="1"), "nr[0].imei: not allowed here (additional property)")

    def test_wrong_enum(self):
        cases = (
            (nr(u=3), "nr[0].u: must be one of"),
            (nr(u=0), "nr[0].u: must be one of"),
            (nr(scs_khz=60), "nr[0].scs_khz: must be one of"),
            (nr_mib(half=2), "nr[0].half: must be one of"),
            (nr_mib(dmrs=4), "nr[0].dmrs: must be one of"),
            (nr_mib(sib1_scs=60), "nr[0].sib1_scs: must be one of"),
            (nr_mib(sib1_state="not_tried"), "nr[0].sib1_state: must be one of"),
            (nr_mib(sib1_state="failed"), "nr[0].sib1_state: must be one of"),
            (nr_mib(sib1_state="OK"), "nr[0].sib1_state: must be one of"),
            (nr_mib(sib1_state=None), "nr[0].sib1_state: must be one of"),
        )
        for record, fragment in cases:
            with self.subTest(fragment=fragment):
                self.assertInvalid(record, fragment)

    def test_mib_false_forbids_mib_fields(self):
        values = {
            "ssb": 2,
            "sfn": 456,
            "half": 1,
            "kssb": 0,
            "sib1_present": True,
            "sib1_scs": 15,
            "dmrs": 2,
            "coreset0": 6,
            "ss0": 0,
            "barred": False,
        }
        for field in MIB_FIELDS:
            with self.subTest(field=field):
                record = nr()
                record[field] = values[field]
                self.assertInvalid(record, "nr[0].%s: not allowed here" % field)
        record = nr()
        record.update({field: values[field] for field in MIB_FIELDS})
        joined = self.assertInvalid(record, *["nr[0].%s: not allowed here" % f for f in MIB_FIELDS])
        self.assertNotIn("required", joined)

    def test_mib_false_forbids_sib1_state_and_fields(self):
        for state in ("ok", "unsupported", "no_memory", "not_read"):
            with self.subTest(state=state):
                record = nr(sib1_state=state)
                self.assertInvalid(record, "nr[0].sib1_state: not allowed here")

        fields = {
            "sib1_bytes": 48,
            "plmn": ["001-01"],
            "tac": 1,
            "nci": 1,
            "operator": "Op",
            "operator_reserved": False,
            "reserved_other": False,
        }
        for field, value in fields.items():
            with self.subTest(field=field):
                record = nr()
                record[field] = value
                self.assertInvalid(record, "nr[0].%s: not allowed here" % field)

    def test_mib_true_without_state_forbids_sib1_fields(self):
        fields = {
            "sib1_bytes": 48,
            "plmn": ["001-01"],
            "tac": 1,
            "nci": 1,
            "operator": "Op",
            "operator_reserved": False,
            "reserved_other": False,
        }
        for field, value in fields.items():
            with self.subTest(field=field):
                record = nr_mib()
                record[field] = value
                self.assertInvalid(record, "nr[0].%s: not allowed here" % field)

    def test_non_ok_state_forbids_all_sib1_fields(self):
        fields = {
            "sib1_bytes": 48,
            "plmn": ["001-01"],
            "tac": 1,
            "nci": 1,
            "operator": "Op",
            "operator_reserved": False,
            "reserved_other": False,
        }
        for state in ("unsupported", "no_memory", "not_read"):
            for field, value in fields.items():
                with self.subTest(state=state, field=field):
                    record = nr_mib(sib1_state=state)
                    record[field] = value
                    self.assertInvalid(record, "nr[0].%s: not allowed here" % field)

    def test_mib_true_requires_all_mib_fields(self):
        for field in MIB_FIELDS:
            with self.subTest(field=field):
                record = nr_mib()
                del record[field]
                self.assertInvalid(record, "nr[0].%s: required" % field)

    def test_state_ok_requires_sib1_fields(self):
        for field in ("sib1_bytes",) + SIB1_OK_FIELDS:
            with self.subTest(field=field):
                record = nr_ok()
                del record[field]
                self.assertInvalid(record, "nr[0].%s: required" % field)

    def test_state_ok_requires_sib1_bytes_even_when_redacted(self):
        record = nr_redacted_ok()
        del record["sib1_bytes"]
        self.assertInvalid(record, "nr[0].sib1_bytes: required")

    def test_state_ok_without_body_fields(self):
        record = nr_mib(sib1_state="ok")
        joined = self.assertInvalid(
            record,
            "nr[0].sib1_bytes: required",
            *["nr[0].%s: required" % field for field in SIB1_OK_FIELDS],
        )
        self.assertNotIn("nr[0].operator: required", joined)

    def test_operator_is_optional_when_ok(self):
        record = nr_ok()
        del record["operator"]
        self.assertValid(record)

    def test_redacted_forbids_sensitive_fields(self):
        record = nr_ok(redacted=True)
        joined = self.assertInvalid(
            record,
            "nr[0].plmn: not allowed here",
            "nr[0].tac: not allowed here",
            "nr[0].nci: not allowed here",
            "nr[0].operator: not allowed here",
            "nr[0].operator_reserved: not allowed here",
            "nr[0].reserved_other: not allowed here",
        )
        self.assertNotIn("nr[0].sib1_state: not allowed here", joined)
        self.assertNotIn("nr[0].sib1_bytes: not allowed here", joined)
        self.assertNotIn("nr[0].operator: required", joined)
        self.assertEqual(record["sib1_bytes"], 48)

        for field in NR_SENSITIVE_FIELDS:
            with self.subTest(field=field):
                record = nr_redacted_ok()
                if field == "operator":
                    record[field] = "Turkcell"
                elif field in ("operator_reserved", "reserved_other"):
                    record[field] = False
                elif field == "plmn":
                    record[field] = ["001-01"]
                else:
                    record[field] = 1
                self.assertInvalid(record, "nr[0].%s: not allowed here" % field)

    def test_redacted_must_be_true(self):
        for value in (False, 1, "true", None):
            with self.subTest(value=value):
                self.assertInvalid(nr(redacted=value), "nr[0].redacted: must equal true")

    def test_operator_forbidden_when_state_not_ok_or_absent(self):
        self.assertInvalid(nr_mib(operator="Op"), "nr[0].operator: not allowed here")
        for state in ("unsupported", "no_memory", "not_read"):
            with self.subTest(state=state):
                self.assertInvalid(
                    nr_mib(sib1_state=state, operator="Op"),
                    "nr[0].operator: not allowed here",
                )

    def test_out_of_range_values(self):
        cases = (
            (nr(pci=1008), "nr[0].pci: value 1008 is above maximum 1007"),
            (nr(pci=-1), "nr[0].pci: value -1 is below minimum 0"),
            (nr(band=0), "nr[0].band: value 0 is below minimum 1"),
            (nr(mhz=-1), "nr[0].mhz: value -1 is below minimum 0"),
            (nr(sss=1.5), "nr[0].sss: value 1.5 is above maximum 1"),
            (nr(sss=-0.1), "nr[0].sss: value -0.1 is below minimum 0"),
            (nr_mib(ssb=8), "nr[0].ssb: value 8 is above maximum 7"),
            (nr_mib(sfn=1024), "nr[0].sfn: value 1024 is above maximum 1023"),
            (nr_mib(kssb=32), "nr[0].kssb: value 32 is above maximum 31"),
            (nr_mib(coreset0=16), "nr[0].coreset0: value 16 is above maximum 15"),
            (nr_mib(ss0=16), "nr[0].ss0: value 16 is above maximum 15"),
            (nr_mib(half=-1), "nr[0].half: must be one of [0, 1]"),
            (nr_ok(tac=16777216), "nr[0].tac: value 16777216 is above maximum 16777215"),
            (nr_ok(tac=-1), "nr[0].tac: value -1 is below minimum 0"),
            (nr_ok(nci=68719476736), "nr[0].nci: value 68719476736 is above maximum 68719476735"),
            (nr_ok(nci=-1), "nr[0].nci: value -1 is below minimum 0"),
            (nr_ok(sib1_bytes=-1), "nr[0].sib1_bytes: value -1 is below minimum 0"),
        )
        for record, fragment in cases:
            with self.subTest(fragment=fragment):
                self.assertInvalid(record, fragment)

    def test_plmn_limits_and_pattern(self):
        self.assertInvalid(
            nr_ok(plmn=["001-%02d" % i for i in range(1, 14)]),
            "nr[0].plmn: array has 13 item(s); maximum is 12",
        )
        for bad in ("001-1", "001-01x", "262-0", "00101"):
            with self.subTest(plmn=bad):
                self.assertInvalid(nr_ok(plmn=[bad]), "nr[0].plmn[0]: does not match pattern")
        self.assertInvalid(nr_ok(plmn="001-01"), "nr[0].plmn: expected 'array', got 'string'")

    def test_wrong_types(self):
        cases = (
            (nr(mhz="2140"), "nr[0].mhz: expected 'number', got 'string'"),
            (nr(band=1.5), "nr[0].band: expected 'integer', got 'number'"),
            (nr(pci=True), "nr[0].pci: expected 'integer', got 'boolean'"),
            (nr(mib="false"), "nr[0].mib: expected 'boolean', got 'string'"),
            (nr_mib(barred="false"), "nr[0].barred: expected 'boolean', got 'string'"),
            (nr_mib(ssb=2.5), "nr[0].ssb: expected 'integer', got 'number'"),
            (nr_ok(nci=1.5), "nr[0].nci: expected 'integer', got 'number'"),
            (nr_ok(sib1_bytes="48"), "nr[0].sib1_bytes: expected 'integer', got 'string'"),
            (nr_ok(operator=5), "nr[0].operator: expected 'string', got 'integer'"),
            (nr_ok(operator_reserved=0), "nr[0].operator_reserved: expected 'boolean', got 'integer'"),
            (nr_ok(reserved_other="no"), "nr[0].reserved_other: expected 'boolean', got 'string'"),
        )
        for record, fragment in cases:
            with self.subTest(fragment=fragment):
                self.assertInvalid(record, fragment)


# ---------------------------------------------------------------------------------------------
# Summary records.
# ---------------------------------------------------------------------------------------------


class TestSummary(BaseCase):
    def test_minimal_summary(self):
        self.assertValid(summary())

    def test_full_summary(self):
        self.assertValid(summary(xtal_ppb=1234, stages=stages()))

    def test_negative_xtal_ppb_is_allowed(self):
        self.assertValid(summary(xtal_ppb=-120))

    def test_zero_counters_and_seconds(self):
        self.assertValid(
            summary(points=0, skipped=0, unreachable=0, uncaptured=0, cells=0, seconds=0)
        )
        self.assertValid(summary(seconds=0.0))

    def test_negative_counters(self):
        for field in ("points", "skipped", "unreachable", "uncaptured", "cells"):
            with self.subTest(field=field):
                record = summary()
                record[field] = -1
                self.assertInvalid(record, "summary[0].%s: value -1 is below minimum 0" % field)

    def test_negative_seconds(self):
        self.assertInvalid(summary(seconds=-0.01), "summary[0].seconds: value -0.01 is below minimum 0")

    def test_missing_required_field(self):
        for field in ("type", "points", "skipped", "unreachable", "uncaptured", "cells", "seconds"):
            with self.subTest(field=field):
                record = summary()
                del record[field]
                if field == "type":
                    report = v.validate_log([json.dumps(record) + "\n"], self.schemas, "mem")
                    self.assertTrue(any("no 'type' discriminator" in e for e in report.errors))
                else:
                    self.assertInvalid(record, "summary[0].%s: required" % field)

    def test_additional_property(self):
        self.assertInvalid(summary(extra=1), "summary[0].extra: not allowed here (additional property)")

    def test_stages_required_fields(self):
        for field in ("capture_ms", "search_ms", "sss_ms", "mib_ms", "sib1_ms"):
            with self.subTest(field=field):
                value = stages()
                del value[field]
                self.assertInvalid(
                    summary(stages=value),
                    "summary[0].stages.%s: required" % field,
                )

    def test_stages_additional_property(self):
        value = stages(extra=1)
        self.assertInvalid(
            summary(stages=value),
            "summary[0].stages.extra: not allowed here (additional property)",
        )

    def test_stages_wrong_types(self):
        for field in ("capture_ms", "search_ms", "sss_ms", "mib_ms", "sib1_ms"):
            with self.subTest(field=field):
                value = stages()
                value[field] = "1.0"
                self.assertInvalid(
                    summary(stages=value),
                    "summary[0].stages.%s: expected 'number', got 'string'" % field,
                )

    def test_xtal_ppb_must_be_integer(self):
        self.assertInvalid(summary(xtal_ppb=12.5), "summary[0].xtal_ppb: expected 'integer', got 'number'")
        self.assertInvalid(summary(xtal_ppb="1234"), "summary[0].xtal_ppb: expected 'integer', got 'string'")

    def test_wrong_counter_types(self):
        for field in ("points", "skipped", "unreachable", "uncaptured", "cells"):
            with self.subTest(field=field):
                record = summary()
                record[field] = 1.5
                self.assertInvalid(
                    record,
                    "summary[0].%s: expected 'integer', got 'number'" % field,
                )
        self.assertInvalid(summary(seconds="41"), "summary[0].seconds: expected 'number', got 'string'")


# ---------------------------------------------------------------------------------------------
# Log/JSONL parsing, routing, noise handling and error paths.
# ---------------------------------------------------------------------------------------------


class TestLogParsing(BaseCase):
    def test_pure_jsonl(self):
        lines = [
            json.dumps(lte()) + "\n",
            json.dumps(nr()) + "\n",
            json.dumps(summary()) + "\n",
        ]
        report = v.validate_log(lines, self.schemas, "log.jsonl")
        self.assertEqual([], report.errors)
        self.assertEqual(3, report.records)
        self.assertEqual({"lte": 1, "nr": 1, "summary": 1}, report.counts)

    def test_console_prefixed_with_noise(self):
        lines = [
            "\n",
            "I (1234) cell_scan: booting\r\n",
            "   MHz   band  PCI  type  width   ports  signal (dB, relative)\r\n",
            "   2140.0    3   37  FDD   10 MHz     2                -18.2\r\n",
            "JSON " + json.dumps(lte()) + "\r\n",
            "scan: 12 cells, 340 points (88 skipped, 1 unreachable, 2 uncaptured), 41.2 s, crystal 1234 ppb\r\n",
            "\n",
            "JSON " + json.dumps(nr()) + "\r\n",
            "JSON " + json.dumps(summary()) + "\r\n",
            "done\r\n",
        ]
        report = v.validate_log(lines, self.schemas, "console.log")
        self.assertEqual([], report.errors)
        self.assertEqual(3, report.records)
        self.assertEqual({"lte": 1, "nr": 1, "summary": 1}, report.counts)

    def test_prefixed_lte_nr_redacted_and_summary(self):
        redacted_lte = lte_mib(
            sib1=True,
            barred=True,
            tdd_config=2,
            tdd_ssp=7,
            tdd_special=7,
            redacted=True,
        )
        redacted_nr = nr_redacted_ok()
        lines = [
            "JSON " + json.dumps(lte()) + "\n",
            "JSON " + json.dumps(redacted_lte) + "\n",
            "JSON " + json.dumps(redacted_nr) + "\n",
            "JSON " + json.dumps(summary()) + "\n",
        ]
        report = v.validate_log(lines, self.schemas, "share.log")
        self.assertEqual([], report.errors, report.errors)
        self.assertEqual(4, report.records)
        self.assertEqual({"lte": 2, "nr": 1, "summary": 1}, report.counts)

    def test_leading_whitespace_and_tab_prefix_are_accepted(self):
        lines = [
            "   " + json.dumps(lte()) + "\n",
            "\tJSON\t" + json.dumps(nr()) + "\n",
            "  JSON  " + json.dumps(summary()) + "\n",
        ]
        report = v.validate_log(lines, self.schemas, "ws.log")
        self.assertEqual([], report.errors, report.errors)
        self.assertEqual(3, report.records)

    def test_noise_lines_are_ignored(self):
        lines = [
            "\n",
            "   \n",
            "cell_scan> scan\n",
            "2026-12-29 21:48:38 I (12345) cell_scan: starting\n",
            "12345 ms: still waiting\n",
            "something with JSON inside: {\"type\":\"lte\"}\n",
            "not [json at all\n",
            "# a comment line\n",
        ]
        report = v.validate_log(lines, self.schemas, "noise.log")
        self.assertEqual([], report.errors, report.errors)
        self.assertEqual(0, report.records)

    def test_malformed_json_looking_lines(self):
        bad_lines = (
            '{"type":"lte","mhz":2140.0\n',
            '{"type":"lte",}\n',
            'JSON {"type":"lte"\n',
            'JSON \n',
            'JSON hello\n',
            "{\"type\":\"lte\"} trailing\n",
            '{"type":"lte","mhz":NaN}\n',
            '{"type":"lte","mhz":Infinity}\n',
            '{"type":"lte","mhz":-Infinity}\n',
            '{"type":"lte","mhz":1e999}\n',
            '{"type":"lte","mhz":-1e999}\n',
        )
        for line in bad_lines:
            with self.subTest(line=line):
                report = v.validate_log([line], self.schemas, "bad.log")
                self.assertEqual(1, len(report.errors), report.errors)
                self.assertEqual(0, report.records)
                self.assertIn("malformed JSON", report.errors[0])
                self.assertIn("bad.log:1:", report.errors[0])

    def test_non_object_records(self):
        for line in ("[1, 2, 3]\n", "JSON [1, 2]\n", "JSON 42\n", 'JSON "lte"\n', "JSON null\n"):
            with self.subTest(line=line):
                report = v.validate_log([line], self.schemas, "bad.log")
                self.assertEqual(1, len(report.errors), report.errors)
                self.assertIn("record must be a JSON object", report.errors[0])

    def test_missing_and_wrong_type(self):
        cases = (
            ({"mhz": 2140.0}, "no 'type' discriminator"),
            ({"type": 5}, "'type' must be a string, got integer"),
            ({"type": None}, "'type' must be a string, got null"),
            ({"type": "wifi"}, "unknown record type 'wifi'"),
            ({"type": "LTE"}, "unknown record type 'LTE'"),
        )
        for record, fragment in cases:
            with self.subTest(fragment=fragment):
                report = v.validate_log([json.dumps(record) + "\n"], self.schemas, "bad.log")
                self.assertEqual(1, len(report.errors), report.errors)
                self.assertIn(fragment, report.errors[0])

    def test_error_line_numbers_and_type_indexes(self):
        lines = [
            "\n",
            "noise\n",
            json.dumps(lte()) + "\n",
            json.dumps(lte(pci=999)) + "\n",
            json.dumps(nr()) + "\n",
            json.dumps(nr(pci=2000)) + "\n",
            json.dumps(summary()) + "\n",
            json.dumps(summary(cells=-2)) + "\n",
        ]
        report = v.validate_log(lines, self.schemas, "mixed.jsonl")
        self.assertEqual(6, report.records)
        self.assertEqual({"lte": 2, "nr": 2, "summary": 2}, report.counts)
        self.assertEqual(3, len(report.errors), report.errors)
        self.assertTrue(report.errors[0].startswith("mixed.jsonl:4: lte[1].pci:"), report.errors[0])
        self.assertTrue(report.errors[1].startswith("mixed.jsonl:6: nr[1].pci:"), report.errors[1])
        self.assertTrue(
            report.errors[2].startswith("mixed.jsonl:8: summary[1].cells:"), report.errors[2]
        )

    def test_error_message_format(self):
        report = v.validate_log([json.dumps(lte()) + "\n", json.dumps(lte(sib1=True)) + "\n"], self.schemas, "f.jsonl")
        # lte[1] has sib1 true but no barred/plmn/tac/cell_id.
        self.assertEqual(2, report.records)
        joined = "\n".join(report.errors)
        for fragment in (
            "f.jsonl:2: lte[1].barred: required",
            "f.jsonl:2: lte[1].plmn: required",
            "f.jsonl:2: lte[1].tac: required",
            "f.jsonl:2: lte[1].cell_id: required",
        ):
            self.assertIn(fragment, joined)

    def test_unknown_type_is_error_but_other_records_still_validate(self):
        lines = [
            json.dumps(lte()) + "\n",
            json.dumps({"type": "wifi", "mhz": 1}) + "\n",
            json.dumps(nr()) + "\n",
        ]
        report = v.validate_log(lines, self.schemas, "mix.log")
        self.assertEqual(2, report.records)
        self.assertEqual(1, len(report.errors))
        self.assertIn("mix.log:2: unknown record type 'wifi'", report.errors[0])

    def test_prefixed_record_with_unknown_type(self):
        report = v.validate_log(["JSON " + json.dumps({"type": "wifi"}) + "\n"], self.schemas, "x.log")
        self.assertEqual(1, len(report.errors))
        self.assertIn("unknown record type 'wifi'", report.errors[0])

    def test_empty_and_noise_only_input_reports_no_records_but_no_errors(self):
        for lines in ([], ["\n"], ["scan: nothing\n", "more noise\n"]):
            with self.subTest(lines=lines):
                report = v.validate_log(lines, self.schemas, "empty.log")
                self.assertEqual(0, report.records)
                self.assertEqual([], report.errors)

    def test_report_merge(self):
        first = v.validate_log([json.dumps(lte()) + "\n"], self.schemas, "a")
        second = v.validate_log([json.dumps(nr(pci=2000)) + "\n"], self.schemas, "b")
        combined = v.Report()
        combined.merge(first)
        combined.merge(second)
        self.assertEqual(2, combined.records)
        self.assertEqual({"lte": 1, "nr": 1, "summary": 0}, combined.counts)
        self.assertEqual(1, len(combined.errors))
        self.assertIn("b:1: nr[0].pci:", combined.errors[0])

    def test_direct_api_errors_have_paths(self):
        document, pointer = self.schemas.route("nr")
        errors = document.validate(nr_ok(redacted=True), pointer=pointer, path="nr[2]")
        # Redacted NR keeping sensitive fields fails with indexed paths.
        paths = [error.path for error in errors]
        self.assertIn("nr[2].plmn", paths)
        self.assertIn("nr[2].operator", paths)

        errors = document.validate({"type": "nr"}, pointer=pointer, path="nr[0]")
        self.assertIn("nr[0].hz", [error.path for error in errors])


# ---------------------------------------------------------------------------------------------
# Command-line interface.
# ---------------------------------------------------------------------------------------------


def run_cli(*args, input_text=None):
    return subprocess.run(
        [sys.executable, str(SCRIPT)] + list(args),
        input=input_text,
        text=True,
        capture_output=True,
        timeout=120,
    )


class TestCli(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self._tmp.cleanup)
        self.dir = Path(self._tmp.name)

    def write(self, name, text):
        path = self.dir / name
        path.write_text(text, encoding="utf-8")
        return str(path)

    @staticmethod
    def jsonl(*records):
        return "".join(json.dumps(record) + "\n" for record in records)

    @staticmethod
    def console(*records):
        return "".join("JSON " + json.dumps(record) + "\n" for record in records)

    def test_valid_jsonl_file(self):
        path = self.write(
            "mixed.jsonl",
            self.jsonl(lte(), lte_sib1(tdd_config=2, tdd_ssp=7, tdd_special=7), nr(), nr_ok(), summary()),
        )
        result = run_cli(path)
        self.assertEqual(0, result.returncode, result.stderr)
        self.assertEqual("", result.stderr)
        self.assertIn("OK: 5 record(s) valid", result.stdout)
        self.assertIn("lte 2", result.stdout)
        self.assertIn("nr 2", result.stdout)
        self.assertIn("summary 1", result.stdout)

    def test_valid_console_log_with_noise_and_crlf(self):
        text = (
            "I (100) cell_scan: scan done\r\n"
            "   MHz   band  PCI ...\r\n"
            "\r\n"
            "JSON " + json.dumps(lte()) + "\r\n"
            "scan: 12 cells, 340 points, 41.2 s\r\n"
            "JSON " + json.dumps(nr_ok()) + "\r\n"
            "JSON " + json.dumps(summary(xtal_ppb=1234, stages=stages())) + "\r\n"
            "cell_scan> \r\n"
        )
        path = self.write("console.log", text)
        result = run_cli(path)
        self.assertEqual(0, result.returncode, result.stderr)
        self.assertIn("OK: 3 record(s) valid", result.stdout)

    def test_stdin_default_and_dash(self):
        text = self.jsonl(lte(), summary())
        for args in ((), ("-",)):
            with self.subTest(args=args):
                result = run_cli(*args, input_text=text)
                self.assertEqual(0, result.returncode, result.stderr)
                self.assertIn("OK: 2 record(s) valid", result.stdout)

    def test_redacted_records_are_accepted(self):
        redacted_lte = lte_mib(sib1=True, barred=True, tdd_config=2, tdd_ssp=7, tdd_special=7, redacted=True)
        path = self.write(
            "share.jsonl",
            self.jsonl(lte(), redacted_lte, nr_redacted_ok(), nr_mib(sib1_state="unsupported", redacted=True), summary()),
        )
        result = run_cli(path)
        self.assertEqual(0, result.returncode, result.stderr)
        self.assertIn("OK: 5 record(s) valid", result.stdout)

    def test_invalid_record_exit_1(self):
        path = self.write("bad.jsonl", self.jsonl(lte(), nr(pci=2000)))
        result = run_cli(path)
        self.assertEqual(1, result.returncode)
        self.assertEqual("", result.stdout)
        self.assertIn("bad.jsonl:2: nr[0].pci:", result.stderr)
        self.assertIn("FAILED: 2 record(s) checked, 1 error(s)", result.stderr)

    def test_malformed_json_exit_1(self):
        path = self.write("bad.jsonl", '{"type":"lte","mhz":2140.0\n')
        result = run_cli(path)
        self.assertEqual(1, result.returncode)
        self.assertIn("bad.jsonl:1: malformed JSON", result.stderr)
        self.assertEqual("", result.stdout)

    def test_unknown_type_exit_1(self):
        path = self.write("bad.jsonl", json.dumps({"type": "wifi", "mhz": 1}) + "\n")
        result = run_cli(path)
        self.assertEqual(1, result.returncode)
        self.assertIn("unknown record type 'wifi'", result.stderr)

    def test_no_records_exit_1(self):
        path = self.write("noise.log", "cell_scan> scan\nscan: 0 cells\n\n")
        result = run_cli(path)
        self.assertEqual(1, result.returncode)
        self.assertIn("no JSON records found", result.stderr)
        self.assertEqual("", result.stdout)

    def test_empty_file_exit_1(self):
        path = self.write("empty.jsonl", "")
        result = run_cli(path)
        self.assertEqual(1, result.returncode)
        self.assertIn("no JSON records found", result.stderr)

    def test_missing_input_file_exit_2(self):
        result = run_cli(str(self.dir / "does-not-exist.jsonl"))
        self.assertEqual(2, result.returncode)
        self.assertIn("cannot read", result.stderr)

    def test_missing_or_broken_schema_dir_exit_2(self):
        empty = self.dir / "no-schemas"
        empty.mkdir()
        path = self.write("valid.jsonl", self.jsonl(lte()))
        result = run_cli("--schema-dir", str(empty), path)
        self.assertEqual(2, result.returncode)
        self.assertIn("schema error", result.stderr)
        self.assertIn("scan-v2.json", result.stderr)

        broken = self.dir / "broken-schemas"
        broken.mkdir()
        (broken / "scan-v2.json").write_text('{"type":"object","minimum":NaN}', encoding="utf-8")
        shutil.copyfile(SCHEMA_DIR / "nr-scan-v2.json", broken / "nr-scan-v2.json")
        result = run_cli("--schema-dir", str(broken), path)
        self.assertEqual(2, result.returncode)
        self.assertIn("schema error", result.stderr)

    def test_custom_schema_dir(self):
        custom = self.dir / "schemas"
        custom.mkdir()
        shutil.copyfile(SCHEMA_DIR / "scan-v2.json", custom / "scan-v2.json")
        shutil.copyfile(SCHEMA_DIR / "nr-scan-v2.json", custom / "nr-scan-v2.json")
        path = self.write("valid.jsonl", self.jsonl(lte(), nr()))
        result = run_cli("--schema-dir", str(custom), path)
        self.assertEqual(0, result.returncode, result.stderr)

    def test_quiet(self):
        valid = self.write("valid.jsonl", self.jsonl(lte()))
        result = run_cli("--quiet", valid)
        self.assertEqual(0, result.returncode, result.stderr)
        self.assertEqual("", result.stdout)
        self.assertEqual("", result.stderr)

        invalid = self.write("bad.jsonl", self.jsonl(lte(pci=999)))
        result = run_cli("--quiet", invalid)
        self.assertEqual(1, result.returncode)
        self.assertEqual("", result.stdout)
        self.assertIn("lte[0].pci", result.stderr)

    def test_multiple_files_and_per_file_indexes(self):
        first = self.write("first.jsonl", self.jsonl(lte(), summary()))
        second = self.write("second.jsonl", self.jsonl(nr(), nr(pci=2000)))
        result = run_cli(first, second)
        self.assertEqual(1, result.returncode)
        self.assertIn("FAILED: 4 record(s) checked, 1 error(s)", result.stderr)
        self.assertIn("second.jsonl:2: nr[1].pci:", result.stderr)
        self.assertNotIn("first.jsonl:", result.stderr)

        third = self.write("third.jsonl", self.jsonl(nr()))
        ok = run_cli(first, third)
        self.assertEqual(0, ok.returncode, ok.stderr)
        self.assertIn("OK: 3 record(s) valid", ok.stdout)
        self.assertIn("summary 1", ok.stdout)

    def test_multiple_files_stdin_mix(self):
        path = self.write("a.jsonl", self.jsonl(lte()))
        result = run_cli("-", path, input_text=self.jsonl(nr()))
        self.assertEqual(0, result.returncode, result.stderr)
        self.assertIn("OK: 2 record(s) valid", result.stdout)

    def test_usage_errors(self):
        result = run_cli("--definitely-not-an-option")
        self.assertEqual(2, result.returncode)
        self.assertIn("usage:", result.stderr)

    def test_help(self):
        result = run_cli("--help")
        self.assertEqual(0, result.returncode)
        self.assertIn("usage:", result.stdout)
        self.assertIn("--schema-dir", result.stdout)
        self.assertIn("--quiet", result.stdout)

    def test_single_bad_field_path(self):
        bad = lte()
        lines = "".join(json.dumps(bad) + "\n" for _ in range(1))
        path = self.write("one.jsonl", lines.replace('"pci": 37', '"pci": 999'))
        result = run_cli(path)
        self.assertEqual(1, result.returncode)
        self.assertIn("lte[0].pci", result.stderr)

    def test_real_generated_fixtures_if_available(self):
        candidates = []
        env_dir = os.environ.get("CELL_SCAN_REPORT_DIR")
        if env_dir:
            candidates.append(Path(env_dir))
        candidates.extend(
            [
                HERE / "out",
                SCRIPTS.parent / "apps" / "cell_scan" / "tests",
                SCRIPTS.parent / "apps" / "cell_scan" / "tests" / "out",
                REPO,
            ]
        )
        names = (
            "report_lte.jsonl",
            "report_lte_redacted.jsonl",
            "report_nr.jsonl",
            "report_nr_redacted.jsonl",
            "report_summary.jsonl",
        )
        found = []
        for directory in candidates:
            if all((directory / name).is_file() for name in names):
                found = [str(directory / name) for name in names]
                break
        if not found:
            self.skipTest(
                "real report fixtures not present (generate with report_test and set "
                "CELL_SCAN_REPORT_DIR to test them)"
            )
        result = run_cli(*found)
        self.assertEqual(0, result.returncode, result.stderr)
        self.assertIn("record(s) valid", result.stdout)


if __name__ == "__main__":
    unittest.main(verbosity=2)
