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
| Report formats, schemas and safe sharing | Done: one report layer for LTE and NR (table, JSONL, CSV, summary), JSON Schema-validated output with redaction rules, `scan share`/`nr share` for privacy-safe copies, and `scripts/scan_report.py` for summaries, diffs and redaction on a PC | |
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

`apps/umts_cell`, `apps/umts_phone`, lab only.

| Item | Status |
|---|---|
| Cell on one board: sign-in, encryption, text messages | done with one Android phone, over a cable |
| Cell on two boards: the same, and phone calls | done with one Android phone, over a cable: 5 of 5 calls to the phone, 4 of 5 from it |
| Calls from the phone, every time | open; once the hearing board did not find the phone on the call's channel, and the call was given up after 12 s |
| Cell on two boards: internet | done with the same phone: 38 kB/s down for one file, 5.8 kB/s up, small web pages after 1 s |
| Internet: websites in the phone's browser | done: readable after 3 to 17 s; the first one after the sign-in 26 to 45 s before the faster channel, open |
| Internet: runs over 6 minutes | open |
| Internet: a second phone at the same time | open; one phone has the data channel, and the hearing board hears no other meanwhile |
| Internet on one board, at a usable speed | open; about 0.6 kB/s up |
| Internet: faster still | open; the phone's way up is the next limit, it needs a turbo decoder |
| Cell on two boards without a PC between them | open; the PC carries the hearing board's lines |
| Cell on one board: long runs | open; 2 minutes without a limit in sight on one board, on another the run ended at 95 C after 80 s |
| Two commercial phones at once | open; one together with our own phone worked with an older test program |
| Calls with encryption, or beside mobile data | open; the cell refuses them |
| Phone: sign in to a cell that is not ours | open; it knows our own cell's timetable only |
| Phone: text messages, calls | open |

Reports help too: a [scan report](../.github/ISSUE_TEMPLATE/scan-report.yml) or a
[board report](../.github/ISSUE_TEMPLATE/board-report.yml) tells which boards, antennas and bands work.
