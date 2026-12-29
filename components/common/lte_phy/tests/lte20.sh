#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# Host tests of the receive-only LTE downlink extensions (1/2/4 ports, 6..100 PRB):
#   cell_regs_extra: REG tables (counts, order, 4-symbol control region at 6 PRB, 1 port same as 2)
#   lte20_host:      synthetic 40 MS/s cells end-to-end through lte20 (control + PDSCH)
#   dl_rar_1p_host:  synthetic 16 MS/s 50 PRB cells through the legacy 10 MHz decoder (1/2/4 ports)
# Run from anywhere: sh components/common/lte_phy/tests/lte20.sh [-fsanitize=...]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../../.." && pwd)
phy=$root/components/common/lte_phy
enb=$root/components/tower/enb
cc=${CC:-cc}
extra="$*"
out=$(mktemp -d "${TMPDIR:-/tmp}/lte20test.XXXXXX")
trap 'rm -rf "$out"' EXIT
: > "$out/sdkconfig.h"
mkdir -p "$out/fft"
fft_c="$phy/dft_pruned.c"
if ! $cc -std=gnu11 -O2 -fsyntax-only -I"$phy" -I"$phy/include" -I"$root/components/common/esp_sdr/include" \
	-I"$root/components/common/sdr_os/include" "$fft_c" >/dev/null 2>&1; then
	python3 "$root/apps/cell_scan/tests/host_fft.py" "$out/fft" "$root"
	fft_c="$out/fft/dft_pruned.c"
fi
common="-O2 -g -D_GNU_SOURCE -fno-strict-aliasing -DPUSCH_ARENA_BYTES=65536 -include $here/host_lte20_stub.h \
 -I$out -I$here -I$enb/host/stub -I$enb/host -I$phy -I$phy/include -I$root/components/modem/lte20 \
 -I$root/components/modem/lte20/include -I$root/components/common/esp_sdr/include \
 -I$root/components/common/sdr_os/include -I$out/fft"

# 1. REG tables
$cc -std=c11 -O2 -Wall -Wextra $extra -I"$phy" -I"$phy/include" -I"$out" "$here/cell_regs_extra.c" "$phy/cell_regs.c" -o "$out/cell_regs_extra"
"$out/cell_regs_extra"

# 2. lte20 end-to-end
srcs="$here/lte20_host.c $root/components/modem/lte20/lte20_front.c $root/components/modem/lte20/lte20_pdcch.c \
 $root/components/modem/lte20/lte20_pdsch.c $phy/sequence.c $phy/ra.c $phy/cbsegm.c $phy/rm_turbo.c $phy/turbo.c \
 $phy/turbo_ref.c $phy/tc_interl_lte.c $phy/vecstub.c $phy/crc.c $phy/cell_regs.c $fft_c $enb/host/host_stubs.c"
# shellcheck disable=SC2086
$cc $common $extra $srcs -lm -o "$out/lte20_host"
"$out/lte20_host"

# 3. legacy 10 MHz decoder, 50 PRB, 1/2/4 ports
srcs="$here/dl_rar_1p_host.c $phy/dl_rar.c $phy/sequence.c $phy/ra.c $phy/cbsegm.c $phy/rm_turbo.c $phy/turbo.c \
 $phy/turbo_ref.c $phy/tc_interl_lte.c $phy/vecstub.c $phy/crc.c $phy/cell_regs.c $fft_c $enb/host/host_stubs.c"
# shellcheck disable=SC2086
$cc $common $extra $srcs -lm -o "$out/dl_rar_1p_host"
"$out/dl_rar_1p_host"
