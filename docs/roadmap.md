# Roadmap

What comes next, roughly in order. Items marked **good first issue** need no lab and no transmitting: a board, an
antenna and a PC are enough.

## Cell scanner (`apps/cell_scan`)

| Item | Notes | |
|---|---|---|
| SIB1 details for 20 MHz cells | Done with lte20's decoders; their work memory goes to PSRAM (boards without PSRAM: not enough internal RAM yet) | |
| SIB1 details for 5 MHz cells (and 3 / 1.4 MHz) | Done: lte20 decodes 6, 15, 25, 50, 75 and 100 PRB cells (host-tested end to end on synthetic cells; device-tested on 10/15/20 MHz) | |
| SIB1 for 1-port cells | Done: explicit single-port MRC path in both the 10 MHz decoder and lte20 (host-tested on synthetic 1-port cells; not yet seen on air) | |
| Weak cells: MIB over several frames | Done in the scanner: up to 4 frames of the 40 ms PBCH TTI are combined as soft symbols (+3..6 dB; on the host at -12 dB 8/8 four-frame groups decode, where 1/8 single-frame groups did) | |
| TDD cells | MIB of TDD cells (normal CP) done, SIB1 of all widths (6-100 PRB, 1/2/4 ports) through lte20, with the UL/DL configuration. Extended CP: not supported | |
| Extended cyclic prefix | Rare; detection is weak today and there are no details | |
| 5G NR: SIB1 and the operator name | Done for 15 kHz SSB + CORESET0 48 PRB x 1 symbol (kssb <= 23) cells: the scanner reads SIB1 receive-only, prints PLMN/TAC/NCI and a built-in operator lookup (JSON too). Other CORESET0/30 kHz cells: not yet | |
| More bands | Only what the S3 radio tunes to (1840-2690 MHz in parts); a board that reaches more, or a report of what yours reaches | good first issue (board report) |
| Faster full scan | About 3000 points; the search per point could skip quiet points earlier | |
| Re-measure the crystal while signed in | The connecting firmwares start from the stored value but do not store what they learn | |

## Connecting (lab only)

| Item | Status |
|---|---|
| 20 MHz: sockets, with the same API | work: 10 of 10 runs of the example on a lab's cell |
| 20 MHz: links that last | address kept through 8 of 10 runs of 10 minutes, 363 of 379 name lookups answered; open: a rare crash, and a faster first answer after a quiet time (about 3 s) |
| 20 MHz: faster downloads | open; the phone cannot answer a data block in time, so what it misses comes again only later |
| Longer links (no reconnect every minute) | built, being tested |
| Faster uplink | |
| 10 MHz: signing in without per-cell tables | built, being tested |
| IPv6 | |

## Test cell (`apps/cell_tower`, lab only)

| Item | Status |
|---|---|
| A phone signs in with a test SIM | done with one Android phone, over a cable |
| Power control from the cell | works for the phone's data blocks; not for its scheduling requests |
| Timing corrections from the cell (the timing advance stays 0; a cabled phone holds 15 minutes without them) | next |
| Several phones at a time | tried in the lab with two phones; one of them still loses requests, so it is not in this code |
| Ping and DNS answered over the radio | works with one Android phone |
| Internet through a PC (`scripts/lab/internet.py`) | works with one Android phone, about 6 kB/s down and 4 kB/s up |
| Text messages, back from idle | work with one Android phone, over a cable |
| Our own S3 phone on our own cell | works over a cable with two build options of the cell ([how to](getting-started.md)): sign-in, name lookups, text messages both ways, back from idle; earlier one link of 12 minutes |

## 5G (`apps/nr_cell`, `apps/nr_phone`, lab only)

| Item | Status |
|---|---|
| Cell: sign-in, encryption, internet through a PC, text messages, back from idle | done with one commercial 5G modem, over a cable |
| Cell: really wider than 10 MHz | open; 20 and 30 MHz are only announced |
| Cell: a call with a commercial phone | open; needs a call server (IMS), which nobody has written here |
| Phone: sign in to a cell that is not ours | open; so far it signs in to our own cell only |
| Phone: what other cells ask for (channel reports, second bandwidth part, 30 MHz) | open |
| Phone: internet and text messages on boards | open; text messages work in the test on the PC |
| Test call: S3 phone, S3 cell, PC | works over a cable, with a made-up voice ([how to](getting-started.md#the-5g-test-call)) |

## 3G

A cell's signal went out over a cable in a first short test. No phone has seen it. The code is not published yet.

Reports help too: a [scan report](../.github/ISSUE_TEMPLATE/scan-report.yml) or a
[board report](../.github/ISSUE_TEMPLATE/board-report.yml) tells which boards, antennas and bands work.
