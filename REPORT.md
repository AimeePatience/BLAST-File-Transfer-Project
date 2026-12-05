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
- **Asynchronous I/O**: on the sender a reader thread (`reader.c`)
  fills a ring of 2M records: the unacknowledged blast, kept for
  retransmission from memory, plus one blast of read-ahead. The network
  thread sends a partly filled packet rather than wait for the disk, so
  packets carry a variable number of records. On the receiver a writer
  thread (`writer.c`) drains a bounded queue of M segments with
  `pwrite()`; if it fills, the network thread waits and any datagrams
  the kernel drops are recovered by `REC_MISS`. The last blast is
  confirmed only after the queue is written, so a disk error fails both
  sides.
- **M negotiation**: `FILE_HDR` proposes M and `FILE_HDR_ACK` returns the
  granted value, `min(proposed, limit)` clamped to 200–10000. The limit
  is `max_M`/`BLAST_MAX_M` if set, otherwise an estimate of how many
  datagrams the socket receive buffer holds (buffer size / 2304 bytes)
  times the records per datagram.
- **Teardown**: there is no FIN acknowledgement in the protocol, so the
  sender sends `FIN` five times 20 ms apart. Elapsed time in the
  experiments is taken before this burst, so fixed teardown delay does
  not distort throughput.

## 3. Experimental setup

- Sender and receiver as separate processes on one Linux machine over
  loopback UDP/IPv4 (kernel 7.2.15, `net.core.rmem_max` = 7,500,000;
  recorded in `results/env.txt`). A smaller two-machine run is reported
  in section 4.1.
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
  duplicate `FILE_HDR` during a transfer, a premature `FIN`, M
  negotiation, slow disks on both sides (with and without loss) and a
  failing disk write. All 41 checks pass, also when built with
  ThreadSanitizer and AddressSanitizer/UBSan.

## 4. Results

![BLAST throughput vs. packet loss rate](results/throughput_vs_loss.png)

Per-loss statistics over 5 runs (raw data in `results/results.csv`,
summary in `results/results_avg.csv`):

| loss % | median MB/s | mean MB/s | std dev | mean retransmits | sha256 |
|--------|-------------|-----------|---------|------------------|--------|
| 0      | 162.9       | 158.9     | 11.2    | 0.0              | 5/5 ok |
| 1      | 119.4       | 121.1     | 25.0    | 0.2              | 5/5 ok |
| 2      | 65.4        | 83.2      | 39.9    | 1.8              | 5/5 ok |
| 5      | 63.5        | 55.3      | 26.9    | 3.2              | 5/5 ok |
| 10     | 12.7        | 11.9      | 3.4     | 15.0             | 5/5 ok |
| 20     | 3.2         | 4.0       | 2.0     | 33.0             | 5/5 ok |
| 30     | 1.25        | 1.20      | 0.19    | 87.2             | 5/5 ok |

Throughput is `file size / sender elapsed time` and excludes FIN
teardown. Retransmits count `FILE_HDR` and `IS_BLAST_OVER`
retransmissions.

Observations:

- With no loss, a 12 MiB file transfers in about 0.08 s (~160 MB/s on
  loopback): the protocol itself adds almost no overhead, since each
  blast needs only one query/answer round.
- Throughput falls steadily and roughly exponentially with loss
  (median about 160 → 63 → 13 → 3.2 → 1.2 MB/s at 0 / 5 / 10 / 20 / 30 %).
  Each lost `IS_BLAST_OVER` or `REC_MISS` costs a timeout of 50–400 ms,
  which is huge compared with the ~7 ms it takes to blast 1000 packets
  on loopback, so recovery waiting dominates elapsed time at high loss.
- A query round succeeds only if both the query and its answer
  survive, probability (1 − p)². At p = 0.3 that is about 49 %, so the
  expected number of rounds is about 2 per blast plus extra rounds for
  re-sent data that is itself lost. Mean retransmits therefore grow
  *faster than linearly* with p (0.2 → 3.2 → 15 → 33 → 87 for
  1 → 5 → 10 → 20 → 30 %), not linearly.
- Variance at low loss is large (std dev 40 MB/s at 2 %): whether a
  single control packet is lost in a ~0.08 s transfer decides whether the
  run takes 0.08 s or 0.13+ s. Medians are more representative than
  means there, and 5 runs per point is still a small sample.
- The garbler's counters match the configured rates, and all 35
  transfers were byte-identical.
- Buffering: on this machine the page cache is faster than the network
  path, so a normal run sends no early packets; they appear when the
  disk is slowed with `BLAST_DISK_DELAY_US`.
- Negotiation: with `rmem_max` = 7.5 MB, a proposal of M = 10000 is
  granted as 3640 for 1024-byte records and 10000 for 256-byte records.
  The ~208 KB default case was measured on a Raspberry Pi (section 4.1).

### 4.1 Two machines

Laptop (sender) to Raspberry Pi (receiver, aarch64, 4 cores,
`rmem_max` = 212,992), both on Wi-Fi in different subnets of one
network, ping about 12 ms. Same 12 MiB file, 512-byte records, M = 2000
proposed, loss injected on both sides, **three runs** per row, one
direction only. Raw data: `results/lan_results.csv`. All 12 received
files had the same SHA-256 as the source.

| loss | M used          | median MB/s | range MB/s | mean retransmits |
|------|-----------------|-------------|------------|------------------|
| 0 %  | 368 (granted)   | 7.02        | 6.90–7.15  | 0.0              |
| 5 %  | 368 (granted)   | 3.94        | 3.84–4.18  | 16.7             |
| 10 % | 368 (granted)   | 2.38        | 1.94–2.69  | 46.0             |
| 0 %  | 2000 (forced)   | 7.35        | 6.10–8.76  | 14.7             |

- The receiver granted M = 368 for a proposal of 2000, matching the
  estimate from its buffer size.
- Without injected loss the network limits throughput to about 7 MB/s,
  far below loopback.
- Forcing M = 2000 did **not** lose data: packet counts show only
  repeated queries, no resent records. On this link the Pi emptied its
  buffer fast enough, so the negotiated limit was conservative and
  brought no measurable throughput gain.
- Those repeated queries suggest the 50 ms first timeout is shorter than
  the time a 2000-record blast takes to cross this link, so the answer
  is still on its way when the sender asks again.

## 5. Possible future work

- Adaptive M / pacing from observed loss instead of a fixed blast size.
- A FIN acknowledgement (outside the specified packet set) to avoid
  repeating FIN.
- A 64-bit file size field for files above 4 GiB.
- More two-host runs, in both directions and with other values of M.
- A query timeout that adapts to the measured round-trip time.

## 6. Team roles

- **A — Sender** (`sender.c`): connection setup with FILE_HDR
  retransmission, blast construction with variable-size segments,
  IS_BLAST_OVER/REC_MISS recovery loop with query sequencing and
  backoff, FIN disconnect, disk-reader thread and buffer (`reader.c`).
- **B — Receiver** (`receiver.c`): FILE_HDR handling and output-file
  creation, M negotiation, bitmap-based reception tracking, disk-writer
  thread and queue (`writer.c`),
  REC_MISS generation (up to 128 ranges), peer locking, completeness
  check on FIN, idle abort, post-FIN linger.
- **C — Garbler/tests/report** (`garbler.c`, `stats.c`,
  `scripts/run_tests.sh`, `scripts/edge_tests.sh`, `scripts/plot.py`):
  loss and corruption injection in `net_send()`, statistics collection,
  automated loss-rate sweep producing `results/results.csv` /
  `results_avg.csv`, the throughput graph, the correctness test matrix
  and this report.
