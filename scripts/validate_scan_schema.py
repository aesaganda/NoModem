#!/usr/bin/env python3
"""Validate cell_scan JSONL / console output against the schemas in docs/schema.

Usage:
    python3 scripts/validate_scan_schema.py [--schema-dir DIR] [--quiet] [FILE ...]

Reads JSONL records or console logs (no FILE, or FILE "-", reads stdin). Records are routed by
their "type" field:

    "lte"     -> scan-v2.json            (root = LTE cell)
    "nr"      -> nr-scan-v2.json         (root = NR cell)
    "summary" -> scan-v2.json#/$defs/summary

Accepted input lines:
  * pure JSONL: one JSON object per line, starting with "{" (or "[" for a malformed record);
  * console output: lines starting with "JSON " (that prefix followed by any whitespace is also
    accepted), such as `scan json`, `scan share jsonl`, and the summary line;

Every other line (blank lines, human tables, `scan: ...` text, log noise) is ignored. A line that
is prefixed with "JSON " or that starts with "{" / "[" is treated as a JSON-looking record:
malformed JSON, a non-object record, an unknown/missing "type" or a schema violation is reported
as an error. No JSON records at all (empty input or only noise) is also an error.

Exit status: 0 = all records valid, 1 = validation errors (including malformed JSON, unknown
record types and no records), 2 = usage errors (bad arguments, unreadable input, bad schema).

The validator is stdlib-only (Python 3.8+) and implements the JSON Schema draft 2020-12 subset
used by these schemas. Supported keywords: $schema, $id, $title, $description, $comment, $defs,
$ref (local "#" / "#/..." JSON pointers only), type (string or array), const, enum, minimum,
maximum, required, properties, additionalProperties (boolean), items, allOf, anyOf, oneOf, not,
if/then/else, minItems, maxItems, uniqueItems, pattern. Boolean schemas (true/false) are
supported anywhere a schema is expected. Schema documents are checked when loaded: any other
keyword, a remote/unresolved $ref, a non-boolean additionalProperties, or a malformed keyword
value fails loudly with a schema error instead of being silently ignored.
"""

import argparse
import json
import math
import re
import sys
import urllib.parse
from pathlib import Path

DEFAULT_SCHEMA_DIR = Path(__file__).resolve().parent.parent / "docs" / "schema"

EXIT_OK = 0
EXIT_INVALID = 1
EXIT_USAGE = 2

MAX_REPORTED_ERRORS = 100

ROUTES = {
    "lte": "scan-v2.json",
    "nr": "nr-scan-v2.json",
    "summary": "scan-v2.json",
}

SUPPORTED_KEYWORDS = frozenset(
    {
        "$schema",
        "$id",
        "$comment",
        "$defs",
        "$ref",
        "title",
        "description",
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
        "oneOf",
        "not",
        "if",
        "then",
        "else",
        "minItems",
        "maxItems",
        "uniqueItems",
        "pattern",
    }
)

JSON_TYPES = frozenset({"null", "boolean", "object", "array", "number", "string", "integer"})

_NO_RECORD = object()


class SchemaError(Exception):
    """The schema itself is unsupported, malformed or cannot be loaded."""


class MalformedJSON(Exception):
    """A JSON-looking input line is not valid JSON."""


class ValidationError(Exception):
    """One schema violation. ``path`` is an instance path such as ``nr[2].plmn``."""

    def __init__(self, path, message):
        super().__init__("%s: %s" % (path, message) if path else message)
        self.path = path
        self.message = message


def _is_number(value):
    if isinstance(value, bool):
        return False
    if isinstance(value, int):
        return True
    return isinstance(value, float) and math.isfinite(value)


def _is_integer(value):
    if isinstance(value, bool):
        return False
    if isinstance(value, int):
        return True
    return isinstance(value, float) and math.isfinite(value) and value.is_integer()


_TYPE_CHECKS = {
    "null": lambda value: value is None,
    "boolean": lambda value: isinstance(value, bool),
    "object": lambda value: isinstance(value, dict),
    "array": lambda value: isinstance(value, list),
    "string": lambda value: isinstance(value, str),
    "number": _is_number,
    "integer": _is_integer,
}


def _type_name(value):
    if value is None:
        return "null"
    if isinstance(value, bool):
        return "boolean"
    if isinstance(value, int):
        return "integer"
    if isinstance(value, float):
        return "number"
    if isinstance(value, str):
        return "string"
    if isinstance(value, list):
        return "array"
    if isinstance(value, dict):
        return "object"
    return type(value).__name__


def _json_equal(left, right):
    """JSON equality: booleans are not numbers, and 1 equals 1.0."""
    if isinstance(left, bool) or isinstance(right, bool):
        return isinstance(left, bool) and isinstance(right, bool) and left == right
    if _is_number(left) and _is_number(right):
        return left == right
    if isinstance(left, dict) and isinstance(right, dict):
        return left.keys() == right.keys() and all(_json_equal(left[k], right[k]) for k in left)
    if isinstance(left, list) and isinstance(right, list):
        return len(left) == len(right) and all(_json_equal(a, b) for a, b in zip(left, right))
    if type(left) is not type(right):
        return False
    return left == right


def _short(value, limit=80):
    try:
        text = json.dumps(value, ensure_ascii=False, allow_nan=False)
    except (TypeError, ValueError):
        text = repr(value)
    if len(text) > limit:
        text = text[: limit - 3] + "..."
    return text


def _join_path(path, key):
    return "%s.%s" % (path, key) if path else key


def _reject_constant(token):
    # Python's json accepts NaN/Infinity by default; JSON does not. The firmware sanitizes
    # non-finite floats to 0, so seeing one here means the record is malformed or hand-made.
    raise ValueError("non-finite number %r is not valid JSON" % (token,))


def _parse_float(text):
    # A huge finite-looking literal such as 1e999 overflows float() to infinity; reject it so
    # every parsed JSON number is finite.
    value = float(text)
    if not math.isfinite(value):
        raise ValueError("number %s is outside the finite float range" % text)
    return value


def parse_record_line(line):
    """Extract one record from an input line.

    Returns the parsed JSON value, or ``_NO_RECORD`` for a line that is not JSON-looking
    (noise). Raises MalformedJSON for a "JSON "-prefixed or "{"/"["-starting line that does not
    parse, including non-finite number tokens.
    """
    text = line.strip()
    if not text:
        return _NO_RECORD
    # Keep trailing whitespace when detecting the "JSON " console prefix, so a bare "JSON "
    # (or "JSON\t") is still recognized as a prefix with no record after it.
    body = line.rstrip("\r\n").lstrip()
    candidate = text
    if body.startswith("JSON ") or body.startswith("JSON\t"):
        candidate = body[5:].strip()
        if not candidate:
            raise MalformedJSON("'JSON ' prefix is not followed by JSON")
    elif not (text.startswith("{") or text.startswith("[")):
        return _NO_RECORD
    try:
        return json.loads(candidate, parse_constant=_reject_constant, parse_float=_parse_float)
    except json.JSONDecodeError as exc:
        raise MalformedJSON(str(exc)) from None
    except ValueError as exc:
        raise MalformedJSON(str(exc)) from None


class SchemaDocument:
    """One loaded schema document (draft 2020-12 subset), checked for unsupported keywords."""

    def __init__(self, data, name="<schema>"):
        if not isinstance(data, dict):
            raise SchemaError("%s: schema root must be a JSON object" % name)
        self.name = name
        self.data = data
        self._check(data, "#")

    # -- loading / checking ---------------------------------------------------------------

    def resolve_pointer(self, pointer):
        """Resolve a local JSON pointer such as "#" or "#/$defs/summary" to a schema."""
        if not isinstance(pointer, str) or not pointer.startswith("#"):
            raise SchemaError(
                "%s: unsupported schema pointer %r; only local references starting with '#'"
                % (self.name, pointer)
            )
        fragment = pointer[1:]
        node = self.data
        if fragment:
            if not fragment.startswith("/"):
                raise SchemaError(
                    "%s: unsupported schema pointer %r; expected '#' or '#/...' JSON pointer"
                    % (self.name, pointer)
                )
            for raw in fragment[1:].split("/"):
                part = urllib.parse.unquote(raw).replace("~1", "/").replace("~0", "~")
                if isinstance(node, dict) and part in node:
                    node = node[part]
                elif isinstance(node, list) and part.isdigit() and int(part) < len(node):
                    node = node[int(part)]
                else:
                    raise SchemaError(
                        "%s: unresolved pointer %r (no segment %r)" % (self.name, pointer, part)
                    )
        if not isinstance(node, (dict, bool)):
            raise SchemaError(
                "%s: pointer %r does not resolve to a schema object or boolean" % (self.name, pointer)
            )
        return node

    def resolve_ref(self, ref):
        if not isinstance(ref, str) or not ref.startswith("#"):
            raise SchemaError(
                "%s: unsupported $ref %r; only local references starting with '#' are supported"
                % (self.name, ref)
            )
        return self.resolve_pointer(ref)

    def _check(self, schema, path):
        if isinstance(schema, bool):
            return
        if not isinstance(schema, dict):
            raise SchemaError(
                "%s: schema at %s must be an object or boolean, got %s"
                % (self.name, path, _type_name(schema))
            )
        for keyword in schema:
            if keyword not in SUPPORTED_KEYWORDS:
                raise SchemaError(
                    "%s: schema at %s uses unsupported keyword %r; supported keywords: %s"
                    % (self.name, path, keyword, ", ".join(sorted(SUPPORTED_KEYWORDS)))
                )
        for keyword in ("$schema", "$id", "$comment", "title", "description"):
            if keyword in schema and not isinstance(schema[keyword], str):
                raise SchemaError(
                    "%s: %s at %s must be a string" % (self.name, keyword, path)
                )
        if "$ref" in schema:
            self.resolve_ref(schema["$ref"])
        if "$defs" in schema:
            if not isinstance(schema["$defs"], dict):
                raise SchemaError("%s: '$defs' at %s must be an object" % (self.name, path))
            for name, subschema in schema["$defs"].items():
                self._check(subschema, "%s/$defs/%s" % (path, name))
        if "type" in schema:
            spec = schema["type"]
            types = spec if isinstance(spec, list) else [spec]
            if (
                not isinstance(spec, (str, list))
                or not types
                or not all(isinstance(item, str) and item in JSON_TYPES for item in types)
            ):
                raise SchemaError(
                    "%s: 'type' at %s must be a JSON type name or a non-empty array of them, got %s"
                    % (self.name, path, _short(spec))
                )
        if "enum" in schema:
            if not isinstance(schema["enum"], list) or not schema["enum"]:
                raise SchemaError("%s: 'enum' at %s must be a non-empty array" % (self.name, path))
        for keyword in ("minimum", "maximum"):
            if keyword in schema and not _is_number(schema[keyword]):
                raise SchemaError(
                    "%s: %r at %s must be a number" % (self.name, keyword, path)
                )
        if "required" in schema:
            if not isinstance(schema["required"], list) or not all(
                isinstance(item, str) for item in schema["required"]
            ):
                raise SchemaError(
                    "%s: 'required' at %s must be an array of strings" % (self.name, path)
                )
        if "properties" in schema:
            if not isinstance(schema["properties"], dict):
                raise SchemaError(
                    "%s: 'properties' at %s must be an object" % (self.name, path)
                )
            for name, subschema in schema["properties"].items():
                self._check(subschema, "%s/properties/%s" % (path, name))
        if "additionalProperties" in schema:
            if not isinstance(schema["additionalProperties"], bool):
                raise SchemaError(
                    "%s: 'additionalProperties' at %s must be a boolean; schema-valued "
                    "additionalProperties is not supported" % (self.name, path)
                )
        if "items" in schema:
            if isinstance(schema["items"], list):
                raise SchemaError(
                    "%s: tuple-form 'items' at %s is not supported; use a single schema"
                    % (self.name, path)
                )
            self._check(schema["items"], "%s/items" % path)
        for keyword in ("allOf", "anyOf", "oneOf"):
            if keyword in schema:
                if not isinstance(schema[keyword], list) or not schema[keyword]:
                    raise SchemaError(
                        "%s: %r at %s must be a non-empty array of schemas"
                        % (self.name, keyword, path)
                    )
                for index, subschema in enumerate(schema[keyword]):
                    self._check(subschema, "%s/%s/%d" % (path, keyword, index))
        for keyword in ("not", "if", "then", "else"):
            if keyword in schema:
                self._check(schema[keyword], "%s/%s" % (path, keyword))
        if ("then" in schema or "else" in schema) and "if" not in schema:
            raise SchemaError(
                "%s: 'then'/'else' at %s require an 'if' schema in the same object"
                % (self.name, path)
            )
        for keyword in ("minItems", "maxItems"):
            if keyword in schema:
                value = schema[keyword]
                if isinstance(value, bool) or not isinstance(value, int) or value < 0:
                    raise SchemaError(
                        "%s: %r at %s must be a non-negative integer" % (self.name, keyword, path)
                    )
        if "uniqueItems" in schema and not isinstance(schema["uniqueItems"], bool):
            raise SchemaError("%s: 'uniqueItems' at %s must be a boolean" % (self.name, path))
        if "pattern" in schema:
            if not isinstance(schema["pattern"], str):
                raise SchemaError("%s: 'pattern' at %s must be a string" % (self.name, path))
            try:
                re.compile(schema["pattern"])
            except re.error as exc:
                raise SchemaError(
                    "%s: invalid 'pattern' at %s: %s" % (self.name, path, exc)
                ) from None

    # -- validation -----------------------------------------------------------------------

    def validate(self, instance, pointer="#", path=""):
        """Validate ``instance`` against the schema at ``pointer``; return a list of errors."""
        schema = self.resolve_pointer(pointer)
        errors = []
        _Validator(self).validate(instance, schema, path, errors)
        return errors


class _Validator:
    def __init__(self, doc):
        self.doc = doc
        self._patterns = {}

    def _is_valid(self, instance, schema, path):
        scratch = []
        return self.validate(instance, schema, path, scratch)

    def validate(self, instance, schema, path, errors):
        """Validate one instance; append ValidationError objects to ``errors``.

        Returns True when the schema matched, False otherwise.
        """
        if schema is True:
            return True
        if schema is False:
            errors.append(ValidationError(path, "not allowed here"))
            return False
        if not isinstance(schema, dict):
            raise SchemaError(
                "%s: schema at %s must be an object or boolean" % (self.doc.name, path)
            )
        ok = True

        if "$ref" in schema:
            target = self.doc.resolve_ref(schema["$ref"])
            if not self.validate(instance, target, path, errors):
                ok = False

        if "type" in schema:
            spec = schema["type"]
            types = spec if isinstance(spec, list) else [spec]
            if not any(_TYPE_CHECKS[item](instance) for item in types):
                expected = " or ".join(repr(item) for item in types)
                errors.append(
                    ValidationError(
                        path, "expected %s, got %r" % (expected, _type_name(instance))
                    )
                )
                ok = False

        if "const" in schema and not _json_equal(instance, schema["const"]):
            errors.append(ValidationError(path, "must equal %s" % _short(schema["const"])))
            ok = False

        if "enum" in schema and not any(
            _json_equal(instance, allowed) for allowed in schema["enum"]
        ):
            errors.append(
                ValidationError(path, "must be one of %s" % _short(schema["enum"]))
            )
            ok = False

        if "minimum" in schema and _is_number(instance) and instance < schema["minimum"]:
            errors.append(
                ValidationError(
                    path,
                    "value %s is below minimum %s"
                    % (_short(instance), _short(schema["minimum"])),
                )
            )
            ok = False

        if "maximum" in schema and _is_number(instance) and instance > schema["maximum"]:
            errors.append(
                ValidationError(
                    path,
                    "value %s is above maximum %s"
                    % (_short(instance), _short(schema["maximum"])),
                )
            )
            ok = False

        if "required" in schema and isinstance(instance, dict):
            for name in schema["required"]:
                if name not in instance:
                    errors.append(ValidationError(_join_path(path, name), "required"))
                    ok = False

        if isinstance(instance, dict):
            properties = schema.get("properties")
            if isinstance(properties, dict):
                for name, subschema in properties.items():
                    if name in instance:
                        if not self.validate(
                            instance[name], subschema, _join_path(path, name), errors
                        ):
                            ok = False
            if "additionalProperties" in schema:
                allowed = properties if isinstance(properties, dict) else {}
                additional = schema["additionalProperties"]
                for name in instance:
                    if name not in allowed:
                        if additional is False:
                            errors.append(
                                ValidationError(
                                    _join_path(path, name),
                                    "not allowed here (additional property)",
                                )
                            )
                            ok = False

        if isinstance(instance, list):
            if "items" in schema:
                items_schema = schema["items"]
                for index, item in enumerate(instance):
                    if not self.validate(
                        item, items_schema, "%s[%d]" % (path, index), errors
                    ):
                        ok = False
            if "minItems" in schema and len(instance) < schema["minItems"]:
                errors.append(
                    ValidationError(
                        path,
                        "array has %d item(s); minimum is %d"
                        % (len(instance), schema["minItems"]),
                    )
                )
                ok = False
            if "maxItems" in schema and len(instance) > schema["maxItems"]:
                errors.append(
                    ValidationError(
                        path,
                        "array has %d item(s); maximum is %d"
                        % (len(instance), schema["maxItems"]),
                    )
                )
                ok = False
            if schema.get("uniqueItems") is True:
                seen = []
                for index, item in enumerate(instance):
                    if any(_json_equal(item, earlier) for earlier in seen):
                        errors.append(
                            ValidationError(
                                "%s[%d]" % (path, index),
                                "duplicate item; uniqueItems is true",
                            )
                        )
                        ok = False
                        break
                    seen.append(item)

        if "pattern" in schema and isinstance(instance, str):
            pattern = schema["pattern"]
            compiled = self._patterns.get(pattern)
            if compiled is None:
                compiled = re.compile(pattern)
                self._patterns[pattern] = compiled
            if compiled.search(instance) is None:
                errors.append(
                    ValidationError(path, "does not match pattern %r" % (pattern,))
                )
                ok = False

        for subschema in schema.get("allOf", []):
            if not self.validate(instance, subschema, path, errors):
                ok = False

        if "anyOf" in schema:
            if not any(
                self._is_valid(instance, subschema, path) for subschema in schema["anyOf"]
            ):
                errors.append(ValidationError(path, "does not match any schema in anyOf"))
                ok = False

        if "oneOf" in schema:
            matches = sum(
                1 for subschema in schema["oneOf"] if self._is_valid(instance, subschema, path)
            )
            if matches == 0:
                errors.append(ValidationError(path, "does not match any schema in oneOf"))
                ok = False
            elif matches > 1:
                errors.append(
                    ValidationError(
                        path,
                        "matches %d schemas in oneOf; exactly one is required" % matches,
                    )
                )
                ok = False

        if "not" in schema:
            if self._is_valid(instance, schema["not"], path):
                errors.append(
                    ValidationError(path, "matches a schema that is forbidden here (not)")
                )
                ok = False

        if "if" in schema:
            if self._is_valid(instance, schema["if"], path):
                if "then" in schema and not self.validate(
                    instance, schema["then"], path, errors
                ):
                    ok = False
            elif "else" in schema:
                if not self.validate(instance, schema["else"], path, errors):
                    ok = False

        return ok


def load_schema(path):
    """Read, JSON-parse and keyword-check one schema file."""
    path = Path(path)
    try:
        text = path.read_text(encoding="utf-8")
    except OSError as exc:
        raise SchemaError("cannot read schema %s: %s" % (path, exc.strerror or exc)) from None
    try:
        data = json.loads(text, parse_constant=_reject_constant, parse_float=_parse_float)
    except json.JSONDecodeError as exc:
        raise SchemaError("schema %s is not valid JSON: %s" % (path, exc)) from None
    except ValueError as exc:
        raise SchemaError("schema %s contains a non-finite number: %s" % (path, exc)) from None
    return SchemaDocument(data, str(path))


class SchemaSet:
    """The two schema documents plus the record-type routing table."""

    def __init__(self, schema_dir):
        self.schema_dir = Path(schema_dir)
        self.lte_schema = load_schema(self.schema_dir / "scan-v2.json")
        self.nr_schema = load_schema(self.schema_dir / "nr-scan-v2.json")
        # Routes: lte -> scan-v2.json root, nr -> nr-scan-v2.json root,
        # summary -> scan-v2.json#/$defs/summary. Resolve the summary pointer up front so a
        # missing definition is a schema error even before any summary record is seen.
        self._routes = {
            "lte": (self.lte_schema, "#"),
            "nr": (self.nr_schema, "#"),
            "summary": (self.lte_schema, "#/$defs/summary"),
        }
        for record_type, (doc, pointer) in self._routes.items():
            doc.resolve_pointer(pointer)

    def route(self, record_type):
        """Return (SchemaDocument, pointer) for a record type; raises KeyError if unknown."""
        return self._routes[record_type]


class Report:
    """Result of validating a stream of log lines."""

    def __init__(self):
        self.records = 0
        self.counts = {"lte": 0, "nr": 0, "summary": 0}
        self.errors = []

    def merge(self, other):
        self.records += other.records
        for record_type in self.counts:
            self.counts[record_type] += other.counts[record_type]
        self.errors.extend(other.errors)


def validate_log(lines, schemas, source="<stdin>"):
    """Validate an iterable of log lines; return a Report.

    Record indexes in instance paths ("nr[2].plmn") count records of that type within this
    input, starting at 0. Errors carry "SOURCE:LINE: PATH: MESSAGE".
    """
    report = Report()
    counters = {"lte": 0, "nr": 0, "summary": 0}
    for line_number, raw_line in enumerate(lines, 1):
        try:
            record = parse_record_line(raw_line)
        except MalformedJSON as exc:
            report.errors.append(
                "%s:%d: malformed JSON: %s" % (source, line_number, exc)
            )
            continue
        if record is _NO_RECORD:
            continue
        if not isinstance(record, dict):
            report.errors.append(
                "%s:%d: record must be a JSON object, got %s"
                % (source, line_number, _type_name(record))
            )
            continue
        if "type" not in record:
            report.errors.append(
                "%s:%d: record has no 'type' discriminator (expected lte, nr or summary)"
                % (source, line_number)
            )
            continue
        record_type = record["type"]
        if not isinstance(record_type, str):
            report.errors.append(
                "%s:%d: record 'type' must be a string, got %s"
                % (source, line_number, _type_name(record_type))
            )
            continue
        if record_type not in ROUTES:
            report.errors.append(
                "%s:%d: unknown record type %r (expected one of: lte, nr, summary)"
                % (source, line_number, record_type)
            )
            continue

        doc, pointer = schemas.route(record_type)
        index = counters[record_type]
        counters[record_type] += 1
        report.counts[record_type] += 1
        report.records += 1
        root_path = "%s[%d]" % (record_type, index)
        for error in doc.validate(record, pointer=pointer, path=root_path):
            report.errors.append(
                "%s:%d: %s: %s" % (source, line_number, error.path, error.message)
            )
    return report


def _build_parser():
    parser = argparse.ArgumentParser(
        prog="validate_scan_schema.py",
        description=(
            "Validate cell_scan LTE/NR/summary JSON records (JSONL or console 'JSON ' lines) "
            "against docs/schema/scan-v2.json and docs/schema/nr-scan-v2.json."
        ),
        epilog=(
            "Records are routed by type: lte -> scan-v2.json, nr -> nr-scan-v2.json, "
            "summary -> scan-v2.json#/$defs/summary. Non-JSON noise lines (human tables, "
            "plain console text, blank lines) are ignored; malformed JSON-looking lines, "
            "unknown types or no records at all fail. Exit: 0 valid, 1 validation error, "
            "2 usage/schema error."
        ),
    )
    parser.add_argument(
        "--schema-dir",
        default=str(DEFAULT_SCHEMA_DIR),
        metavar="DIR",
        help="directory containing scan-v2.json and nr-scan-v2.json (default: %(default)s)",
    )
    parser.add_argument(
        "--quiet",
        "-q",
        action="store_true",
        help="suppress the success line (errors are still printed)",
    )
    parser.add_argument(
        "files",
        nargs="*",
        metavar="FILE",
        help="JSONL or console log files; '-' or no FILE reads stdin",
    )
    return parser


def main(argv=None):
    args = _build_parser().parse_args(argv)

    try:
        schemas = SchemaSet(args.schema_dir)
    except SchemaError as exc:
        print("validate_scan_schema: schema error: %s" % exc, file=sys.stderr)
        return EXIT_USAGE

    sources = args.files or ["-"]
    report = Report()
    for name in sources:
        if name == "-":
            part = validate_log(sys.stdin, schemas, "<stdin>")
            report.merge(part)
            continue
        try:
            with open(name, "r", encoding="utf-8", errors="replace") as handle:
                part = validate_log(handle, schemas, name)
        except OSError as exc:
            print(
                "validate_scan_schema: cannot read %s: %s" % (name, exc.strerror or exc),
                file=sys.stderr,
            )
            return EXIT_USAGE
        report.merge(part)

    for error in report.errors[:MAX_REPORTED_ERRORS]:
        print(error, file=sys.stderr)
    if len(report.errors) > MAX_REPORTED_ERRORS:
        print(
            "... %d more error(s) not shown" % (len(report.errors) - MAX_REPORTED_ERRORS),
            file=sys.stderr,
        )

    if report.records == 0 and not report.errors:
        print(
            "validate_scan_schema: no JSON records found (nothing to validate)",
            file=sys.stderr,
        )
        return EXIT_INVALID

    counts = "lte %d, nr %d, summary %d" % (
        report.counts["lte"],
        report.counts["nr"],
        report.counts["summary"],
    )
    if report.errors:
        print(
            "FAILED: %d record(s) checked, %d error(s) (%s)"
            % (report.records, len(report.errors), counts),
            file=sys.stderr,
        )
        return EXIT_INVALID

    if not args.quiet:
        print("OK: %d record(s) valid (%s)" % (report.records, counts))
    return EXIT_OK


if __name__ == "__main__":
    sys.exit(main())
