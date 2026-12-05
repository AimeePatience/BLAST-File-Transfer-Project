# BLAST over UDP — Final Project Report

**CSc412 Computer Networks (Prof. K. Ravindran), CCNY, Fall 2026**

Patience Divine Aimee IZERE (sender) · Hirwa Divin IRADUKUNDA (receiver) ·
Gaju Dorcas BWENGE (garbler, tests, report)

Source code: <https://github.com/AimeePatience/BLAST-File-Transfer-Project>
(branch `review-fixes`)

---

## 1. Introduction

BLAST moves a file of about 10–15 MB between two machines over UDP with
very little acknowledgement traffic. TCP gives ordering, retransmission
and connection management for free; UDP gives none of them. The
assignment is, in effect, to rebuild the parts of reliability that file
transfer needs, in a leaner form.

The protocol has three phases:

- **Phase 1 — setup:** `FILE_HDR` (file size, record size
  256/512/1024, destination name, proposed M) answered by
  `FILE_HDR_ACK` carrying the granted M.
- **Phase 2 — transfer:** blasts of up to M records. Each packet holds
  up to 16 records arranged in up to 16 segments `{(st_rec, end_rec),
  ...}`. After each blast the sender queries `IS_BLAST_OVER(Mst,Mfin)`;
  the receiver answers `REC_MISS` listing the missing record ranges,
  and only those records are resent, until the list is empty.
- **Phase 3 — disconnect:** the sender ends the session with `FIN`;
  the receiver lingers briefly to answer repeated queries.

We implemented the full system in C over UDP/IPv4 sockets, added a
garbler that injects controlled packet loss (and bit corruption), and
measured throughput versus loss rate on loopback and between two
physical machines.

## 2. Protocol and state machines

The protocol is easiest to reason about as two small state machines.

| Side | State | Event → action → next state |
|------|-------|------------------------------|
| Sender | SETUP | ACK → start first blast → BLAST. Timeout → resend header; give up after 10 tries. |
| Sender | BLAST | Records sent → send query → QUERY. |
| Sender | QUERY | Non-empty REC_MISS → resend, query again. Empty → next blast or FIN. Timeout → query again (with backoff). |
| Receiver | IDLE | FILE_HDR → open file, ACK → RECEIVING. |
| Receiver | RECEIVING | DATA → store and mark. Query → REC_MISS. FIN and file complete → LINGER. |
| Receiver | LINGER | Query → REC_MISS. Linger period over → exit. |

## 3. Design challenges and solutions

The specification leads a newcomer to the following difficulties. This
section explains our response to each.

### 3.1 Unreliable datagrams

The natural first idea is to write data in arrival order. One lost or
reordered packet then shifts everything after it. We instead identify
every piece of data by **record number**: the receiver writes record
`r` at byte offset `r × record_size` and sets one bit for it in a
bitmap. A duplicate rewrites the same bytes and changes nothing; a late
packet still lands in the right place; a lost packet leaves a zero bit.
The same bitmap produces the `REC_MISS` answer. The final record is
usually short, so the write is clipped to the file size.

### 3.2 Timeouts and lost control packets

Data loss needs no timer of its own — the end-of-blast query discovers
it. Control packets do need timers. `FILE_HDR` is retransmitted every
1 s, at most 10 times. `IS_BLAST_OVER` starts at a 50 ms timeout and
doubles up to 400 ms on consecutive silences (20 tries), resetting after
each answer — a normal loss is repaired quickly and a dead receiver
does not hang the sender.

A subtler problem is a **stale answer**: a delayed `REC_MISS` from an
earlier round could be mistaken for the current one. Each query carries
a sequence number that the receiver echoes, and the sender ignores
answers that do not match the blast range and sequence number.

### 3.3 Agreeing on bytes

Two programs share only a stream of bytes. We use a packed 24-byte
header, convert multi-byte integers to little-endian explicitly
(`htole*`), and follow the header with the segment list and then the
record data — so the format does not depend on host byte order. Input
from the network is never trusted: segment ranges and lengths are
checked before anything is written, the file name must be terminated
and is reduced to its base name, and the sender checks that a `REC_MISS`
is long enough for the segments it claims. We also added a 16-bit
Internet checksum (RFC 1071, beyond the assignment's requirements); a
damaged datagram is discarded and recovered like a lost one. The garbler
can inject bit flips (`BLAST_CORRUPT`) to exercise this path. A 16-bit
checksum is not cryptographic; it catches accidental corruption only.

The `file_size` field is 32 bits, so files must be under 4 GiB. The
sender refuses larger files instead of silently truncating them.

### 3.4 Packing records and segments

A packet may hold at most 16 records and several segments; we additionally
cap the UDP payload at 1400 bytes so it fits in a typical Ethernet frame
without IP fragmentation (losing one fragment would lose the whole
datagram). A packet builder adds one record at a time: a record that
continues the previous one extends the current segment, otherwise it
opens a new segment. When the next record would break any limit, the
packet is sent and a new one is started. The same builder serves first
transmissions and retransmissions, where gaps naturally create several
segments.

The trade-off: with this cap a packet carries about 5 records of 256 B,
2 of 512 B, or 1 of 1024 B — well under the 16 allowed. Larger datagrams
would reduce per-packet overhead but would rely on fragmentation.

**Worked example of recovery.** Suppose a blast covers records 0–9 and
the packets holding records 2–3 and 8 are lost:

```
sender   DATA records 0..9
sender   IS_BLAST_OVER(0,9) query #1
receiver REC_MISS {(2,3), (8,8)} #1
sender   DATA segments {(2,3), (8,8)}
sender   IS_BLAST_OVER(0,9) query #2
receiver REC_MISS {} #2        → blast complete
```

### 3.5 Asynchronous disk, network and disk

Reading, sending and writing run at different speeds, and the
specification asks for them to proceed asynchronously. We put a bounded
buffer and a disk thread at each end.

- **Sender** (`reader.c`): a reader thread fills a ring of 2M records —
  the current blast, so retransmissions need no disk access, plus one
  blast of read-ahead. If the next record is not ready, the packet is
  sent with what it has.
- **Receiver** (`writer.c`): a writer thread drains a bounded queue of M
  segments with `pwrite()`; if the queue fills, the network thread waits
  and any datagrams the kernel drops are recovered by `REC_MISS`. The
  last blast is confirmed only after the queue is written, so a failed
  write fails both programs.

On our machine the disk cache normally stays ahead, so we test this path
by slowing the disk threads deliberately (`BLAST_DISK_DELAY_US`).

### 3.6 Setting up and tearing down

If `FILE_HDR_ACK` is lost, the sender repeats `FILE_HDR`. The receiver
must answer again without recreating the file — our first version
reopened and truncated the file on every header, which a delayed
duplicate could have used to erase received data; it now only re-sends
the ACK.

**M negotiation:** the sender proposes M in `FILE_HDR`; the receiver
grants `min(proposed, limit)` clamped to 200–10000, where the limit is
`max_M`/`BLAST_MAX_M` if set, otherwise an estimate of how many datagrams
the socket receive buffer holds (buffer size / 2304 bytes) times the
records per datagram. The sender then uses the granted value.

At the end there is no acknowledgement for the final message. The sender
sends `FIN` five times, 20 ms apart. The receiver accepts it only if
every record has arrived, then lingers 5 s by default to answer
retransmitted queries. If the sender disappears mid-transfer, the
receiver gives up after 30 s of silence, and it serves only the address
that sent the first header.

### 3.7 Bursts and kernel buffers

Sending a whole blast at once can fill the receiver's socket buffer
faster than the program empties it, so the kernel drops packets,
possibly including the query. We request 4 MB socket buffers, which the
kernel caps at `net.core.rmem_max` (7.5 MB on our test machine), and use
the size actually obtained to limit M. A Raspberry Pi we tested has the
small default (208 KB), and the receiver there granted M = 368 instead
of 2000.

### 3.8 Testing and measuring

A local network rarely loses packets, so the garbler drops each outgoing
datagram with probability p on both sides — affecting data and control
messages — and can flip bits to test the checksum. Correctness is
checked by comparing the sent and received files, never by trusting a
success message.

Measurement had its own trap. An early version slept 600 ms after
sending FIN and counted that time. For a 12 MB transfer taking under
0.1 s on loopback, the sleep dominated, and the reported rate was around
6 MB/s instead of well over 100 MB/s. We now stop the clock before
teardown, run each loss rate five times and report the median with the
spread.

### 3.9 Working as a team

A shared header and a single network layer let the three roles proceed
separately, but integration still needs care. Moving sources into
folders once left the Makefile pointing at the old paths, so a fresh
clone did not build. Lessons: build from a fresh clone, keep one command
that runs all tests (`make test`), and make sure every claim in the
report can be traced to code or recorded data.

## 4. Implementation details

### Wire format (`proto.h`)

Packed 24-byte little-endian header:

```
{type, nseg, record_size, file_size, blast_start, blast_end,
 param, flags, checksum}
```

followed by `nseg` segment records `{st_rec, end_rec}` and, for DATA
packets, `nrec × record_size` bytes of payload. `param` carries M
during setup and a per-blast query sequence number during recovery.
Packet types: `FILE_HDR`, `FILE_HDR_ACK`, `DATA`, `IS_BLAST_OVER`,
`REC_MISS`, `FIN`.

### Packet packing (sender)

Up to 16 records and 16 segments per packet; whole datagram capped at
1400 bytes. Consecutive records merge into one segment; non-contiguous
ranges (retransmits) form additional segments. Socket buffers are
requested at 4 MB; the kernel caps this at `net.core.rmem_max`.

### Receiver

Writes each segment with a single `pwrite()` at `st_rec × record_size`
and keeps a 1-bit-per-record received bitmap plus a count of distinct
records. `IS_BLAST_OVER(Mst,Mfin)` is answered by scanning the bitmap
and grouping missing records into ranges — up to 128 per `REC_MISS`.
`REC_MISS` echoes the query sequence number so the sender ignores stale
answers. The receiver accepts traffic only from the address that sent
the first `FILE_HDR`; a duplicate `FILE_HDR` for the transfer in
progress is re-ACKed without touching the file; a `FIN` is honoured
only when every record has arrived; and a sender silent for 30 s makes
the receiver abort with a non-zero status.

### Loss recovery

`FILE_HDR` is retransmitted every 1 s (10 tries). `IS_BLAST_OVER`
starts at a 50 ms timeout and doubles up to 400 ms on consecutive
silences (20 tries), resetting after each answer. DATA loss is detected
implicitly by the blast-end query — only missing record ranges are
resent. The garbler drops UDP payloads with probability p on both
peers, covering data and control packets.

### Teardown

There is no FIN acknowledgement in the protocol, so the sender sends
`FIN` five times 20 ms apart. Elapsed time in the experiments is taken
before this burst, so fixed teardown delay does not distort throughput.

## 5. Experimental setup

- Sender and receiver as separate processes on one Linux machine over
  loopback UDP/IPv4 (kernel 7.2.15, `net.core.rmem_max` = 7,500,000;
  recorded in `results/env.txt`). A smaller two-machine run is reported
  in section 6.1.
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

## 6. Results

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
  single control packet is lost in a ~0.08 s transfer decides whether
  the run takes 0.08 s or 0.13+ s. Medians are more representative than
  means there, and 5 runs per point is still a small sample.
- The garbler's counters match the configured rates, and all 35
  transfers were byte-identical.
- Buffering: on this machine the page cache is faster than the network
  path, so a normal run sends no early packets; they appear when the
  disk is slowed with `BLAST_DISK_DELAY_US`.
- Negotiation: with `rmem_max` = 7.5 MB, a proposal of M = 10000 is
  granted as 3640 for 1024-byte records and 10000 for 256-byte records.
  The ~208 KB default case was measured on a Raspberry Pi (section 6.1).

### 6.1 Two machines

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
- Those repeated queries suggest the 50 ms first timeout is shorter
  than the time a 2000-record blast takes to cross this link, so the
  answer is still on its way when the sender asks again.

## 7. Correctness testing

Beyond the throughput runs, a dedicated test matrix
(`scripts/edge_tests.sh`, `make test`) exercises the protocol's edges:

- File sizes 0, 1, 511, 512, 513 and 3,000,001 bytes — including files
  whose size is not a multiple of the record size and the empty file.
- Record sizes 256/512/1024 and M = 200, 777, 2000, 10000.
- 10 % and 30 % loss, and 5–10 % bit corruption.
- Failure modes: rejected arguments, a sender with no receiver, a
  duplicate `FILE_HDR` during a transfer, a premature `FIN`, a failing
  disk write.
- Slow disks on both sides, with and without loss (`BLAST_DISK_DELAY_US`).

All 41 checks pass. The code was also built and run under
ThreadSanitizer and AddressSanitizer/UBSan with no reports.

## 8. Pseudocode

```
Sender
------
repeat up to 10 times:
    send FILE_HDR(file_size, record_size, name, M)
    if FILE_HDR_ACK(granted M) arrives within 1 s:
        M = granted; break
else abort

for each blast [first .. last] of at most M records:
    for r in first .. last:
        builder.add(r, buffer.get(r))
    builder.flush()                    // may flush early

    wait = 50 ms; silent = 0; q = 0
    loop:
        q = q + 1
        send IS_BLAST_OVER(first, last, q)
        if matching REC_MISS(q) arrives within wait:
            if list is empty: break   // blast delivered
            for each (s, e) in list, r in s..e:
                builder.add(r, buffer.get(r))
            builder.flush()
            wait = 50 ms; silent = 0
        else:
            silent = silent + 1
            if silent == 20: abort
            wait = min(2 * wait, 400 ms)

stop clock; send FIN five times, 20 ms apart

Packet builder
--------------
add(r, data):
    new_segment = packet is empty OR r != last_record + 1
    if records == 16 OR segments + new_segment > 16
       OR size_with(data) > 1400 bytes:
        flush(); new_segment = true
    if new_segment: append segment (r, r)
    else:           current_segment.end = r
    append data; last_record = r

Receiver
--------
on each datagram with a valid checksum:

    FILE_HDR from the current peer, or when idle:
        if same transfer already active: re-send ACK   // keep the data
        else: open file; grant M; clear bitmap; start writer; send ACK(M)
    ignore everything else not from the peer

    DATA:
        check every segment range and the length for each segment;
        queue for writer; mark records in bitmap

    IS_BLAST_OVER:
        list = runs of zero bits in [first, last]  // at most 128
        if last blast and list empty: drain writer first
        send REC_MISS(list, same q)

    FIN:
        if every record is marked: go to LINGER, else ignore

LINGER: keep answering queries until the linger period ends;
        exit if sender is silent for 30 s during a transfer: abort with error

Garbler (inside the single send function)
-----------------------------------------
net_send(packet):
    if random() < p: count a drop; return "sent"   // caller cannot tell
    [or: flip bits with prob BLAST_CORRUPT]
    add checksum; transmit
```

## 9. Limitations and future work

- **M estimation and adaptation.** The granted-M estimate from the
  receive-buffer size was conservative on the Pi test (368 vs. the
  2000 that still worked). M could adapt during a transfer from
  observed loss and queue occupancy instead of being fixed at setup.
- **Query timeout vs. RTT.** The 50 ms first timeout appears short for
  large blasts on a ~12 ms Wi-Fi link; an RTT-adaptive timeout (or
  piggybacking the answer on data) would cut spurious queries.
- **FIN acknowledgement** is outside the specified packet set; the
  five-times FIN burst is a workaround. A proper teardown would need a
  protocol change.
- **File size field** is 32 bits; files above 4 GiB are rejected.
  A 64-bit field or a negotiation extension would lift this.
- **More two-host data.** The LAN experiment was one direction, three
  runs per point, two M values. More runs, both directions, and other M
  values would strengthen the throughput-vs-loss curve on real links.
- **Bigger picture.** The results quantify the central trade-off:
  BLAST's minimal ACK traffic pays off at low loss (hundreds of MB/s on
  loopback), while at high loss the per-blast query barrier makes
  recovery latency — not bandwidth — the bottleneck.

## 10. Team roles

- **A — Sender** (`src/sender.c`, `src/reader.c`): connection setup
  with FILE_HDR retransmission and M negotiation, disk-reader thread
  and 2M-record buffer, blast construction with variable-size
  segments, IS_BLAST_OVER/REC_MISS recovery loop with query sequencing
  and backoff, FIN disconnect.
- **B — Receiver** (`src/receiver.c`, `src/writer.c`): FILE_HDR
  handling and output-file creation, M grant, bitmap-based reception
  tracking with distinct-record count, disk-writer thread and bounded
  queue, REC_MISS generation (up to 128 ranges), peer locking,
  completeness check on FIN, idle abort, post-FIN linger.
- **C — Garbler / tests / report** (`src/garbler.c`, `src/stats.c`,
  `scripts/run_tests.sh`, `scripts/edge_tests.sh`, `scripts/plot.py`):
  loss and bit-flip injection inside `net_send()`, statistics
  collection, automated loss-rate sweep producing
  `results/results.csv` / `results_avg.csv` / `throughput_vs_loss.png`,
  the correctness test matrix, and this report.

Shared by all: `src/proto.h` / `src/proto.c` (wire format), `src/net.c`
/ `src/net.h` (socket layer + checksum), `Makefile`, `README.md`.
