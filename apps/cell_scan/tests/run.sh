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
for t in candidates_test bands_test sib1_test policy_test; do
	src="$here/$t.c"
	if [ "$t" = policy_test ]; then src="$src $here/../main/scan_sched.c"; fi
	if [ "$t" = sib1_test ]; then src="$src $here/../main/sib1.c"; fi
	if [ "$t" = bands_test ]; then src="$src"; fi
	# shellcheck disable=SC2086
	$cc -std=c11 -O2 -Wall -Wextra -Werror $san -I"$here/../main" -I"$repo/components/common/esp_sdr/include" \
		$src -o "$out/$t" -lm
	run "$out/$t"
done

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
	-I"$repo/components/common/esp_sdr/include" -I"$repo/components/common/sdr_os/include" \
	"$here/nr_test.c" "$here/../main/nr.c" "$here/../main/pss.c" "$repo/components/common/nr/nr_code.c" \
	"$repo/components/common/lte_phy/sequence.c" "$repo/components/common/lte_phy/crc.c" \
	"$fft_c" "$repo/components/tower/enb/host/host_stubs.c" -lm -o "$out/nr_test"
run "$out/nr_test"
echo "cell_scan host tests passed"
