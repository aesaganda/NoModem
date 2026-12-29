#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Host tests for the receive-only cell scanner. Run from anywhere; uses CC (default cc), and SAN=1 for ASan/UBSan.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../../.." && pwd)
cc=${CC:-cc}
san=
if [ "${SAN:-0}" != 0 ]; then san="-fsanitize=address,undefined -fno-sanitize-recover=all"; fi
out=$(mktemp -d "${TMPDIR:-/tmp}/cell_scan_test.XXXXXX")
trap 'rm -rf "$out"' EXIT INT TERM

run() {
	echo "== $*"
	"$@"
}

# Pure-C policy, SIB1 parser, candidates (no radio or FFT dependencies).
for t in candidates_test bands_test sib1_test policy_test report_test; do
	src="$here/$t.c"
	if [ "$t" = policy_test ]; then src="$src $here/../main/scan_sched.c"; fi
	if [ "$t" = sib1_test ]; then src="$src $here/../main/sib1.c"; fi
	if [ "$t" = bands_test ]; then src="$src"; fi
	if [ "$t" = report_test ]; then src="$src $here/../main/scan_report.c $here/../main/plmn_names.c"; fi
	# shellcheck disable=SC2086
	$cc -std=c11 -O2 -Wall -Wextra -Werror $san -I"$here/../main" -I"$repo/components/common/esp_sdr/include" \
		-I"$repo/components/common/nr/include" \
		$src -o "$out/$t" -lm
	if [ "$t" = report_test ]; then
		run "$out/$t" "$out"
	else
		run "$out/$t"
	fi
done

# Validate report_test's JSONL files with python3's json.loads (rejecting NaN/Infinity and raw control characters).
python3 - "$out" <<'PY'
import json
import math
import pathlib
import sys

out = pathlib.Path(sys.argv[1])


def reject_constant(token):
    raise ValueError(f"non-finite JSON constant {token!r}")


def load_lines(name):
    text = (out / name).read_text()
    objs = []
    for line in text.splitlines():
        assert line, f"blank line in {name}"
        assert all(ord(ch) >= 0x20 for ch in line), f"raw control character in {name}: {line!r}"
        objs.append(json.loads(line, parse_constant=reject_constant))
    return objs


def check_finite(obj, where):
    if isinstance(obj, float):
        assert math.isfinite(obj), f"non-finite number in {where}: {obj}"
    elif isinstance(obj, dict):
        for value in obj.values():
            check_finite(value, where)
    elif isinstance(obj, list):
        for value in obj:
            check_finite(value, where)


lte = load_lines("report_lte.jsonl")
assert len(lte) == 10, len(lte)
for i, c in enumerate(lte):
    check_finite(c, f"lte[{i}]")
    assert c["type"] == "lte"
    for key in ("mhz", "band", "pci", "duplex", "cp", "signal_db", "snr_db", "sib1", "weak", "sss"):
        assert key in c, (i, key)
assert lte[0]["duplex"] == "TDD" and lte[0]["band"] == 41 and lte[0]["barred"] is True
assert lte[0]["tdd_config"] == 0 and lte[0]["tdd_ssp"] == 0 and lte[0]["tdd_special"] == 0
assert lte[1]["tdd_config"] == 6 and lte[1]["tdd_ssp"] == 8 and lte[1]["tdd_special"] == 8
assert lte[2]["sib1"] is False and "prb" not in lte[2] and "plmn" not in lte[2] and lte[2]["weak"] is True
assert lte[3]["tdd_config"] == 3 and lte[3]["tdd_special"] == 2
assert "tdd_config" not in lte[4] and "tdd_ssp" not in lte[4] and lte[4]["sib1"] is False
assert lte[5]["plmn"] == []
assert lte[6]["plmn"] == [f"262-0{i}" for i in range(1, 7)]
assert lte[7]["signal_db"] == 0.0 and lte[7]["snr_db"] == 0.0
assert lte[7]["sss"] == 0.0 and lte[7]["offset_hz"] == 0
for i, c in enumerate(lte):
    if c["sib1"]:
        for key in ("plmn", "tac", "cell_id", "barred"):
            assert key in c, (i, key)
    else:
        for key in ("plmn", "tac", "cell_id", "barred"):
            assert key not in c, (i, key)

prefixed = (out / "report_lte_prefixed.txt").read_text().splitlines()
assert len(prefixed) == len(lte)
for line, obj in zip(prefixed, lte):
    assert line.startswith("JSON ")
    assert json.loads(line[5:], parse_constant=reject_constant) == obj

redacted_lte = load_lines("report_lte_redacted.jsonl")
assert len(redacted_lte) == len(lte)
for i, c in enumerate(redacted_lte):
    check_finite(c, f"lte_redacted[{i}]")
    assert c["redacted"] is True
    for key in ("plmn", "tac", "cell_id"):
        assert key not in c, (i, key)
    if c["sib1"]:
        assert "barred" in c, i

nr = load_lines("report_nr.jsonl")
assert len(nr) == 3, len(nr)
for i, c in enumerate(nr):
    check_finite(c, f"nr[{i}]")
    assert c["type"] == "nr"
assert nr[0]["mib"] is True and nr[0]["sfn"] == 456 and nr[0]["ssb"] == 2
assert nr[0]["sib1_present"] is True and nr[0]["kssb"] == 0
assert nr[0]["sib1_state"] == "ok" and nr[0]["sib1_bytes"] == 48
assert nr[0]["plmn"] == ["286-01", "310-260"] and nr[0]["tac"] == 1234 and nr[0]["nci"] == 56789
assert nr[0]["operator"] == "Turkcell" and nr[0]["operator_reserved"] is False and nr[0]["reserved_other"] is False
assert nr[1]["mib"] is False and "sfn" not in nr[1] and "kssb" not in nr[1]
assert "sib1_state" not in nr[1] and "plmn" not in nr[1]
assert nr[2]["kssb"] == 24 and nr[2]["sib1_present"] is False and nr[2]["sib1_scs"] == 30
assert nr[2]["sib1_state"] == "unsupported"
for key in ("sib1_bytes", "plmn", "tac", "nci", "operator", "operator_reserved", "reserved_other"):
    assert key not in nr[2], key
assert nr[2]["signal_db"] == 0.0 and nr[2]["snr_db"] == 0.0 and nr[2]["hz"] == 0.0

nr_redacted = load_lines("report_nr_redacted.jsonl")
assert len(nr_redacted) == len(nr)
assert nr_redacted[0]["sib1_state"] == "ok" and nr_redacted[0]["sib1_bytes"] == 48
assert nr_redacted[2]["sib1_state"] == "unsupported"
for i, c in enumerate(nr_redacted):
    check_finite(c, f"nr_redacted[{i}]")
    assert c["redacted"] is True
    for key in ("plmn", "tac", "nci", "operator", "operator_reserved", "reserved_other"):
        assert key not in c, (i, key)

summary = load_lines("report_summary.jsonl")
assert len(summary) == 1
s = summary[0]
check_finite(s, "summary")
assert s["type"] == "summary" and s["points"] == 340 and s["cells"] == 12
assert s["xtal_ppb"] == 1234 and s["stages"]["mib_ms"] == 90.0
print("report JSONL validated with python3 json.loads")
PY

# Validate the same fixtures against the published JSON Schemas, including redacted records.
python3 "$repo/scripts/validate_scan_schema.py" "$out/report_lte.jsonl" "$out/report_nr.jsonl" \
	"$out/report_summary.jsonl"
python3 "$repo/scripts/validate_scan_schema.py" "$out/report_lte_redacted.jsonl" "$out/report_nr_redacted.jsonl"

# PSS/SSS search: the real dft_pruned.c on Linux GCC, a constant-table copy of it on compilers that reject the
# header's __builtin_lround / .dram1 section.
fft_c="$repo/components/common/lte_phy/dft_pruned.c"
if ! $cc -std=gnu11 -O2 -fsyntax-only -I"$repo/components/common/lte_phy" -I"$repo/components/common/lte_phy/include" \
	-I"$repo/components/common/esp_sdr/include" -I"$repo/components/common/sdr_os/include" "$fft_c" >/dev/null 2>&1; then
	python3 "$here/host_fft.py" "$out/fft" "$repo"
	fft_c="$out/fft/dft_pruned.c"
fi
# shellcheck disable=SC2086
$cc -std=gnu11 -O2 -ffast-math -DCS_REF_LEN=NR_PSS_LEN -D_GNU_SOURCE -fno-strict-aliasing -Wall -Wextra -Werror \
	$san \
	-I"$repo/components/tower/enb/host/stub" -I"$repo/components/tower/enb/host" \
	-I"$here/../main" -I"$repo/components/common/lte_phy" -I"$repo/components/common/lte_phy/include" \
	-I"$repo/components/common/esp_sdr/include" -I"$repo/components/common/sdr_os/include" \
	"$here/search_test.c" "$here/../main/pss.c" "$here/../main/sss.c" "$here/../main/sss_table.c" \
	"$here/../main/synth.c" "$fft_c" "$repo/components/tower/enb/host/host_stubs.c" -lm -o "$out/search_test"
run "$out/search_test"

# Upstream sync-layout regression (FDD/TDD x normal/extended CP), with the generated SSS table.
# shellcheck disable=SC2086
$cc -std=gnu11 -O2 -ffast-math -DCS_REF_LEN=NR_PSS_LEN -D_GNU_SOURCE -fno-strict-aliasing -Wall -Wextra -Werror \
	$san \
	-I"$repo/components/tower/enb/host/stub" -I"$repo/components/tower/enb/host" \
	-I"$here/../main" -I"$repo/components/common/lte_phy" -I"$repo/components/common/lte_phy/include" \
	-I"$repo/components/common/esp_sdr/include" -I"$repo/components/common/sdr_os/include" \
	"$here/sync_test.c" "$here/../main/pss.c" "$here/../main/sss.c" "$here/../main/sss_table.c" \
	"$here/../main/synth.c" "$fft_c" "$repo/components/tower/enb/host/host_stubs.c" -lm -o "$out/sync_test"
run "$out/sync_test"

# 5G NR: sequence/mixer checks and link coverage of nr.c (PBCH, SSS, MIB).
# shellcheck disable=SC2086
$cc -std=gnu11 -O2 -ffast-math -DCS_REF_LEN=NR_PSS_LEN -D_GNU_SOURCE -fno-strict-aliasing -Wall -Wextra -w \
	$san \
	-I"$repo/components/tower/enb/host/stub" -I"$repo/components/tower/enb/host" \
	-I"$here/../main" -I"$repo/components/common/lte_phy" -I"$repo/components/common/lte_phy/include" \
	-I"$repo/components/common/nr" -I"$repo/components/common/nr/include" \
	-I"$repo/components/common/nr_l3/include" -I"$repo/components/modem/lte_ue" \
	-I"$repo/components/common/esp_sdr/include" -I"$repo/components/common/sdr_os/include" \
	"$here/nr_test.c" "$here/../main/nr.c" "$here/../main/pss.c" "$here/../main/plmn_names.c" \
	"$repo/components/common/nr/nr_code.c" "$repo/components/common/nr_l3/nr_rrc.c" \
	"$repo/components/common/lte_phy/sequence.c" "$repo/components/common/lte_phy/crc.c" \
	"$fft_c" "$repo/components/tower/enb/host/host_stubs.c" -lm -o "$out/nr_test"
run "$out/nr_test"
echo "cell_scan host tests passed"
