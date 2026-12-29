#!/usr/bin/env python3
"""Host-only fallback for components/common/lte_phy/fft_table.h on non-Linux compilers (e.g. macOS clang).

The real header computes its twiddle constants with __builtin_lround and places the table in .dram1.lte_fft,
both GCC/Xtensa extensions. On Linux GCC the tests compile the real header; here we emit the same constants
with the ESP-IDF macros expanded and a plain aligned attribute, so pss.c/sss.c tests also run on macOS.
Usage: host_fft.py <out_dir> <repo_root>
"""
import math
import os
import sys

def rnd(v):
    return int(math.floor(v + 0.5)) if v >= 0 else int(math.ceil(v - 0.5))

def cs(one, k, h):
    return (max(-32768, min(32767, rnd(one * math.cos(math.pi * k / h)))),
            max(-32768, min(32767, rnd(one * math.sin(math.pi * k / h)))))

def turns(n, k, d, h):
    out = []
    for j in range(n):
        out.extend(cs(16384, k + j * d, h))
    return out

def back4(k, h):
    out = []
    for j in range(4):
        out.extend(cs(32767, -(k + j), h))
    return out

def back16(k, h):
    out = []
    for j in range(4):
        out.extend(back4(k + 4 * j, h))
    return out

def main():
    out, root = sys.argv[1], sys.argv[2]
    os.makedirs(out, exist_ok=True)
    t = []
    for n, k, d, h in [(256, 1, 2, 512), (256, 0, 1, 256), (128, 0, 1, 128), (64, 0, 1, 64),
                       (32, 0, 1, 32), (16, 0, 1, 16), (8, 0, 1, 8), (4, 0, 1, 4), (2, 0, 1, 2)]:
        t += turns(n, k, d, h)
    t += cs(16384, 0, 1)
    t += [0] * (1536 - len(t))
    coarse = []
    for k in (0, 16, 32, 48):
        coarse += back16(k, 64)
    fine = back16(0, 1024)
    hdr = ["#pragma once", "#include <stdint.h>",
           "static const int16_t fft_table[1536] __attribute__((aligned(16))) = {" + ",".join(map(str, t)) + "};",
           "static const int16_t fft_coarse[128] __attribute__((aligned(16))) = {" + ",".join(map(str, coarse)) + "};",
           "static const int16_t fft_fine[32] __attribute__((aligned(16))) = {" + ",".join(map(str, fine)) + "};"]
    with open(os.path.join(out, "fft_table.h"), "w") as f:
        f.write("\n".join(hdr) + "\n")
    with open(os.path.join(root, "components/common/lte_phy/dft_pruned.c")) as f:
        src = f.read()
    with open(os.path.join(out, "dft_pruned.c"), "w") as f:
        f.write(src)

if __name__ == "__main__":
    main()
