# BLAST Project Report — CSc412 Computer Networks

## 1. Introduction

BLAST transfers large files over UDP datagrams with minimal
acknowledgement overhead, in contrast to TCP's conservative
retransmission/ACK policy. The protocol has three phases: connection
setup (`FILE_HDR`/`FILE_HDR_ACK`), blast transfer with
`IS_BLAST_OVER`/`REC_MISS` recovery, and disconnect (`FIN` + receiver
linger). We implemented the full system in C over UDP/IPv4 sockets and
measured throughput under controlled packet loss injected by a garbler
module.

## 2. Design

- **Wire format** (`proto.h`): packed 24-byte little-endian header
  `{type, nseg, record_size, file_size, blast_start, blast_end, param,
  flags, checksum}` followed by `nseg` segment records
  `{st_rec, end_rec}` and, for DATA packets, `nrec * record_size` bytes
  of record payload. `param` carries M during setup and a per-blast
  query sequence number during recovery. Integers are converted
  explicitly (`htole*`), so the format does not depend on host byte
  order. `file_size` is 32 bits, so files are limited to 4 GiB − 1; the
  sender rejects larger files.
- **Integrity**: every datagram carries an RFC 1071 16-bit checksum
  (stamped in `net_send`, verified in `net_recv`). A datagram that fails
  verification is dropped, which the recovery loop treats exactly like a
  lost packet. The garbler can inject bit flips (`BLAST_CORRUPT`) to
  exercise this path. A 16-bit checksum is not cryptographic; it catches
  accidental corruption only.
- **Packet packing** (sender): up to 16 records and 16 segments per
  packet, whole datagram capped at 1400 bytes (so 512-byte records give
  2 records per packet). Consecutive records merge into one segment;
  non-contiguous ranges (retransmits) form additional segments. Socket
  buffers are requested at 4 MB; the kernel caps this at
  `net.core.rmem_max`.
- **Receiver**: writes each segment with a single `pwrite()` at
  `st_rec * record_size` and keeps a 1-bit-per-record received bitmap
  plus a count of distinct records. `IS_BLAST_OVER(Mst,Mfin)` is
  answered by scanning the bitmap and grouping missing records into
  ranges — up to 128 per `REC_MISS`. `REC_MISS` echoes the query
  sequence number so the sender ignores stale answers. The receiver
  accepts traffic only from the address that sent the first `FILE_HDR`;
  a duplicate `FILE_HDR` for the transfer in progress is re-ACKed
  without touching the file; a `FIN` is honoured only when every record
  has arrived; and a sender silent for 30 s makes the receiver abort
  with a non-zero status.
- **Loss recovery**: `FILE_HDR` is retransmitted every 1 s (10 tries).
  `IS_BLAST_OVER` starts at a 50 ms timeout and doubles up to 400 ms on
  consecutive silences (20 tries), resetting after each answer. DATA
  loss is detected implicitly by the blast-end query — only missing
  record ranges are resent. The garbler drops UDP payloads with
  probability p on both peers, covering data and control packets.
- **I/O**: the sender reads records with `pread()` while packing and the
  receiver writes with `pwrite()` on arrival. Both are ordinary blocking
  calls; the protocol does not depend on any ordering between disk and
  network activity, because everything is keyed by record number.
- **Teardown**: there is no FIN acknowledgement in the protocol, so the
  sender sends `FIN` five times 20 ms apart. Elapsed time in the
  experiments is taken before this burst, so fixed teardown delay does
  not distort throughput.

## 3. Experimental setup

- Sender and receiver as separate processes on one Linux machine over
  loopback UDP/IPv4 (kernel 7.2.15, `net.core.rmem_max` = 7,500,000;
  recorded in `results/env.txt`). All experiments are loopback only; no
  two-host run was performed for this report.
- Test file: 12 MiB of `/dev/urandom` data; record size 512 B; M = 2000
  records/blast; loss rates 0, 1, 2, 5, 10, 20, 30 %, **five runs each**
  (35 transfers).
- Loss injection: `BLAST_LOSS=p`; every UDP payload is dropped
  independently with probability p on both peers.
- Correctness: `sha256sum` of source vs. received file after every
  run, and the sender's exit status must be 0. A separate matrix
  (`scripts/edge_tests.sh`, `make test`) covers file sizes 0, 1, 511,
  512, 513 and 3,000,001 B at record sizes 256/512/1024, M = 200, 777,
  2000, 10000, a 12 MiB file, 10 % and 30 % loss, 5–10 % bit
  corruption, rejected arguments, a sender with no receiver, a
  duplicate `FILE_HDR` during a transfer, and a premature `FIN`.
  All 31 cases pass.

## 4. Results

![BLAST throughput vs. packet loss rate](results/throughput_vs_loss.png)

Per-loss statistics over 5 runs (raw data in `results/results.csv`,
summary in `results/results_avg.csv`):

| loss % | median MB/s | mean MB/s | std dev | mean retransmits | sha256 |
|--------|-------------|-----------|---------|------------------|--------|
| 0      | 152.0       | 148.9     | 7.5     | 0.0              | 5/5 ok |
| 1      | 92.7        | 108.6     | 33.7    | 0.8              | 5/5 ok |
| 2      | 62.7        | 75.0      | 39.6    | 2.0              | 5/5 ok |
| 5      | 39.7        | 33.0      | 14.0    | 4.6              | 5/5 ok |
| 10     | 14.8        | 15.8      | 5.3     | 9.2              | 5/5 ok |
| 20     | 3.8         | 3.6       | 0.4     | 35.2             | 5/5 ok |
| 30     | 0.83        | 0.83      | 0.14    | 97.0             | 5/5 ok |

Throughput is `file size / sender elapsed time` and excludes FIN
teardown. Retransmits count `FILE_HDR` and `IS_BLAST_OVER`
retransmissions.

Observations:

- With no loss, a 12 MiB file transfers in about 0.08 s (~150 MB/s on
  loopback): the protocol itself adds almost no overhead, since each
  blast needs only one query/answer round.
- Throughput falls steadily and roughly exponentially with loss
  (about 150 → 40 → 15 → 3.8 → 0.8 MB/s at 0 / 5 / 10 / 20 / 30 %).
  Each lost `IS_BLAST_OVER` or `REC_MISS` costs a timeout of 50–400 ms,
  which is huge compared with the ~7 ms it takes to blast 1000 packets
  on loopback, so recovery waiting dominates elapsed time at high loss.
- A query round succeeds only if both the query and its answer
  survive, probability (1 − p)². At p = 0.3 that is about 49 %, so the
  expected number of rounds is about 2 per blast plus extra rounds for
  re-sent data that is itself lost. Mean retransmits therefore grow
  *faster than linearly* with p (0.8 → 4.6 → 9.2 → 35 → 97 for
  1 → 5 → 10 → 20 → 30 %), not linearly.
- Variance at low loss is large (std dev 34 MB/s at 1 %): whether a
  single control packet is lost in a ~0.08 s transfer decides whether the
  run takes 0.08 s or 0.13+ s. Medians are more representative than
  means there, and 5 runs per point is still a small sample.
- The garbler's counters match the configured rates, and all 35
  transfers were byte-identical.
- Caveat: with the default `rmem_max` on many systems (~208 KB) the
  socket buffer cannot hold a whole blast, so tail packets (including
  the query) would be dropped by the kernel even at 0 % injected loss.
  This was not measured here; on such systems use a smaller M or raise
  `net.core.rmem_max`.

## 5. Possible future work

- Adaptive M / pacing from observed loss instead of a fixed blast size.
- A FIN acknowledgement (outside the specified packet set) to avoid
  repeating FIN.
- A 64-bit file size field for files above 4 GiB.
- Two-host measurements over a real network path.

## 6. Team roles

- **A — Sender** (`sender.c`): connection setup with FILE_HDR
  retransmission, blast construction with variable-size segments,
  IS_BLAST_OVER/REC_MISS recovery loop with query sequencing and
  backoff, FIN disconnect.
- **B — Receiver** (`receiver.c`): FILE_HDR handling and output-file
  creation, bitmap-based reception tracking, `pwrite()` to disk,
  REC_MISS generation (up to 128 ranges), peer locking, completeness
  check on FIN, idle abort, post-FIN linger.
- **C — Garbler/tests/report** (`garbler.c`, `stats.c`,
  `scripts/run_tests.sh`, `scripts/edge_tests.sh`, `scripts/plot.py`):
  loss and corruption injection in `net_send()`, statistics collection,
  automated loss-rate sweep producing `results/results.csv` /
  `results_avg.csv`, the throughput graph, the correctness test matrix
  and this report.
