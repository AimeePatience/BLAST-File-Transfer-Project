# Changes by role (notes for the report write-up)

`REPORT.md` already reflects these changes and the new measurements.

## Shared (Makefile, proto, net)
- Build was broken after sources moved to `src/`; `make` now works from the root.
- Explicit little-endian wire format.
- 16-bit Internet checksum on every datagram; corrupted datagrams are dropped.

## A — Sender
- `IS_BLAST_OVER` timeout backs off 50 -> 400 ms (was a fixed 200 ms), 20 tries.
- Validates `REC_MISS` length before reading its segments.
- Rejects files over 4 GiB and bad port / record size arguments.
- Elapsed time excludes `FIN` teardown; `FIN` is sent 5 x 20 ms apart.

## B — Receiver
- Duplicate `FILE_HDR` no longer truncates the file.
- Serves only the first sender's address.
- Ignores `FIN` while records are missing; exits non-zero if incomplete.
- Aborts after 30 s of sender silence.

## C — Garbler, tests, report
- `BLAST_CORRUPT` bit-flip injection; new statistics counters.
- New `scripts/edge_tests.sh` (`make test`).
- Experiments re-run with 5 runs per loss rate; median and spread plotted.
- Report claims corrected to match the data.

## Asynchronous buffering and M negotiation
- A: disk-reader thread and ring buffer (`reader.c`); partial packets
  are sent when the disk is behind; retransmissions come from memory.
- B: disk-writer thread and bounded queue (`writer.c`); write errors now
  fail both sides; the receiver grants M and the sender uses it.
- Tests for both added; experiments re-run.

## Not verified
- Two-machine test is small: laptop to Raspberry Pi only, 3 runs per setting
  (`results/lan_results.csv`).
- No formal, line-by-line review against the specification.
