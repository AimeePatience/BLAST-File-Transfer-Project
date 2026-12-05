# BLAST over UDP — Final Project Report

**CSc412 Computer Networks (Prof. K. Ravindran), CCNY, Fall 2026**

Patience Divine Aimee IZERE (sender) · Hirwa Divin IRADUKUNDA (receiver) ·
Gaju Dorcas BWENGE (garbler, tests, report)

Source code: <https://github.com/AimeePatience/BLAST-File-Transfer-Project>
(branch `review-fixes`)

---

## 1. Introduction

BLAST moves a 10–15 MB file between two machines over UDP with minimal
acknowledgement traffic. TCP provides ordering, retransmission and
connection management for free; UDP provides none, so we rebuilt the
parts of reliability that file transfer needs, in a leaner form.

- **Phase 1 — setup:** `FILE_HDR` (file size, record size
  256/512/1024, name, proposed M) → `FILE_HDR_ACK` with granted M.
- **Phase 2 — transfer:** blasts of ≤ M records; each packet holds ≤ 16
  records in ≤ 16 segments `{(st_rec, end_rec), ...}`. Each blast ends
  with `IS_BLAST_OVER(Mst,Mfin)` → `REC_MISS` (missing ranges) → resend
  only those, until the list is empty.
- **Phase 3 — disconnect:** `FIN`, then the receiver lingers to answer
  repeated queries.

## 2. Protocol state machines

| Side | State | Event → action → next state |
|------|-------|------------------------------|
| Sender | SETUP | ACK → first blast → BLAST. Timeout → resend header (≤10 tries). |
| Sender | BLAST | Records sent → send query → QUERY. |
| Sender | QUERY | Non-empty REC_MISS → resend, query again. Empty → next blast or FIN. Timeout → query again (backoff). |
| Receiver | IDLE | FILE_HDR → open file, ACK → RECEIVING. |
| Receiver | RECEIVING | DATA → store/mark. Query → REC_MISS. FIN + complete → LINGER. |
| Receiver | LINGER | Query → REC_MISS. Linger over → exit. |

## 3. Design: challenges and solutions

**3.1 Unreliable datagrams.** Data is keyed by record number, never
arrival order: the receiver `pwrite()`s record `r` at offset `r × record_size`
and sets a bitmap bit. Duplicates rewrite identical bytes, late packets
land correctly, lost packets leave zero bits, and the same bitmap
generates `REC_MISS`. The short final record is clipped to file size.

**3.2 Timeouts and stale answers.** DATA loss needs no timer, the
blast-end query finds it. `FILE_HDR` retries every 1 s (10 tries);
`IS_BLAST_OVER` starts at 50 ms, doubling to 400 ms on consecutive
silence (20 tries). A delayed `REC_MISS` from an earlier round could be
mistaken for the current one, so each query carries a sequence number
the receiver echoes; mismatched answers are ignored.

**3.3 Wire format.** A packed 24-byte little-endian header
`{type, nseg, record_size, file_size, blast_start, blast_end, param,
flags, checksum}` (`htole*` conversions, host byte order independent),
then `nseg` segment records, then payload. Network input is never
trusted: ranges and lengths are validated before writing, filenames are
basename-reduced, and `REC_MISS` length is checked. A 16-bit RFC 1071
checksum is not cryptographic, it catches accidental corruption only;
the garbler's `BLAST_CORRUPT` mode exercises this path. `file_size` is
32-bit,
files ≥ 4 GiB are rejected, not truncated.

**3.4 Packing.** Datagrams are capped at 1400 bytes (no IP fragmentation,
one lost fragment would lose the whole datagram). A builder adds one
record at a time, extending the current segment when contiguous and
opening a new one otherwise, flushing when any limit (16 records, 16
segments, 1400 bytes) would break. The same builder serves first
transmissions and retransmissions. Trade-off: ~5 records/packet at
256 B, 2 at 512 B, 1 at 1024 B, under the 16-record spec maximum, in
exchange for fragmentation-free delivery.

Worked example — blast 0–9 loses records 2–3 and 8:

```
sender   DATA records 0..9
sender   IS_BLAST_OVER(0,9) query #1
receiver REC_MISS {(2,3), (8,8)} #1
sender   DATA segments {(2,3), (8,8)}
sender   IS_BLAST_OVER(0,9) query #2
receiver REC_MISS {} #2        → blast complete
```

**3.5 Asynchronous I/O.** A reader thread (`reader.c`) keeps a 2M-record
ring, the current blast (for disk-free retransmission) plus one blast
of read-ahead; the blast's records are released only after the empty
`REC_MISS`, so retransmissions never need disk access; packets flush
early rather than wait for the disk. A writer thread (`writer.c`)
drains a bounded M-segment queue with `pwrite()`; overflow
back-pressures the network thread and any kernel drops are recovered
by `REC_MISS`. The receiver also counts *distinct* records in its
bitmap, and the last blast is confirmed only after the queue is
written, so a disk error fails both sides. We test
this path with `BLAST_DISK_DELAY_US` since the page cache normally
stays ahead.

**3.6 Setup and teardown.** A duplicate `FILE_HDR` is re-ACKed *without*
reopening the file (our first version truncated on every header, a
delayed duplicate could have erased received data). M is negotiated:
the receiver grants `min(proposed, limit)` clamped to 200–10000, the
limit being `max_M`/`BLAST_MAX_M` or an estimate of socket-buffer
capacity (buffer size / 2304 × records/datagram). There is no FIN ack,
so `FIN` is sent five times 20 ms apart; the receiver honours it only
when every record arrived, then lingers 5 s. It serves only the first
sender's address and aborts after 30 s of silence.

**3.7 Buffers.** We request 4 MB socket buffers (kernel caps at
`net.core.rmem_max`, 7.5 MB on our machine) and use the granted size
for the M estimate. A Raspberry Pi test unit has the 208 KB default
and granted M = 368 for a proposal of 2000.

**3.8 Measuring.** A local network rarely loses packets, so the garbler
drops each outgoing datagram with probability p on *both* peers
(data and control) and can flip bits. Correctness is verified by
sha256 of sent vs. received files, never by trusting a success
message. Trap we hit: an early version slept 600 ms after FIN and
counted it, a ~0.08 s transfer reported ~6 MB/s instead of 160+. We
now stop the clock before teardown and report medians over 5 runs.

## 4. Experimental setup

- Sender/receiver as separate processes on one Linux machine over
  loopback UDP/IPv4 (kernel 7.2.15, `net.core.rmem_max` = 7,500,000;
  `results/env.txt`). A two-machine run is in §5.1.
- 12 MiB `/dev/urandom` file; 512 B records; M = 2000; loss rates
  0–30 %; **five runs each** (35 transfers).
- Loss: `BLAST_LOSS=p`, independent per datagram on both peers.
- Correctness matrix (`make test`, `scripts/edge_tests.sh`): file sizes
  0/1/511/512/513/3,000,001 B; record sizes 256/512/1024; M = 200/777/
  2000/10000; 10 %/30 % loss; 5–10 % bit corruption; no receiver,
  duplicate `FILE_HDR`, premature `FIN`, failing disk write, slow disks
  both sides. **All 41 checks pass**, also under ThreadSanitizer and
  ASan/UBSan.

## 5. Results

![BLAST throughput vs. packet loss rate](results/throughput_vs_loss.png)

| loss % | median MB/s | mean MB/s | std dev | mean retransmits | sha256 |
|--------|-------------|-----------|---------|------------------|--------|
| 0      | 162.9       | 158.9     | 11.2    | 0.0              | 5/5 ok |
| 1      | 119.4       | 121.1     | 25.0    | 0.2              | 5/5 ok |
| 2      | 65.4        | 83.2      | 39.9    | 1.8              | 5/5 ok |
| 5      | 63.5        | 55.3      | 26.9    | 3.2              | 5/5 ok |
| 10     | 12.7        | 11.9      | 3.4     | 15.0             | 5/5 ok |
| 20     | 3.2         | 4.0       | 2.0     | 33.0             | 5/5 ok |
| 30     | 1.25        | 1.20      | 0.19    | 87.2             | 5/5 ok |

Throughput = file size / sender elapsed time, excluding FIN teardown.
Retransmits count `FILE_HDR` and `IS_BLAST_OVER` resends.
(`results/results.csv`, `results/results_avg.csv`)

- At 0 % loss a 12 MiB file takes ~0.08 s (~160 MB/s loopback): one
  query round per blast, near-zero protocol overhead.
- Throughput falls roughly exponentially with loss. Each lost query or
  answer costs a 50–400 ms timeout, huge versus the ~7 ms a 1000-packet
  blast takes, so recovery waiting, not bandwidth, dominates at high
  loss.
- A query round succeeds only if *both* directions survive, p = (1−p)²
  ≈ 49 % at 30 % loss; retransmits therefore grow faster than linearly
  (0.2 → 3.2 → 15 → 33 → 87).
- Low-loss variance is large (one lost control packet decides a ~0.1 s
  transfer's fate); medians are more representative, though 5 runs is a
  small sample.
- Negotiation check: M = 10000 proposed → granted 3640 (1024 B records)
  / 10000 (256 B) at `rmem_max` = 7.5 MB.

### 5.1 Two machines

Laptop (sender) → Raspberry Pi (receiver, aarch64, `rmem_max` =
212,992), Wi-Fi, ~12 ms ping, 12 MiB file, 512 B records, M = 2000
proposed, loss on both sides, 3 runs/row, one direction only
(`results/lan_results.csv`).
All 12 files SHA-256-identical.

| loss | M used | median MB/s | range MB/s | mean retransmits |
|------|--------|-------------|------------|------------------|
| 0 %  | 368 (granted) | 7.02   | 6.90–7.15  | 0.0  |
| 5 %  | 368 (granted) | 3.94   | 3.84–4.18  | 16.7 |
| 10 % | 368 (granted) | 2.38   | 1.94–2.69  | 46.0 |
| 0 %  | 2000 (forced) | 7.35   | 6.10–8.76  | 14.7 |

The receiver granted M = 368, matching its buffer estimate. Forcing
M = 2000 lost no data, only repeated queries, so the negotiated limit
was conservative on this link; it also suggests the 50 ms first timeout
is short for large blasts at ~12 ms RTT.

## 6. Limitations and future work

- **Adaptive M / RTT-aware timeout:** the buffer-size estimate was
  conservative on the Pi; M and the query timeout could adapt to
  observed loss and RTT instead of being fixed at setup.
- **FIN acknowledgement** is outside the specified packet set; the
  5× FIN burst is a workaround.
- **32-bit `file_size`** caps files at 4 GiB.
- **More LAN data:** one direction, 3 runs/point, two M values, more
  runs and both directions would strengthen the real-link curve.

## 7. Team roles

- **A — Sender** (`src/sender.c`, `src/reader.c`): setup + M
  negotiation, reader thread and 2M-record buffer, packet builder,
  blast recovery loop with query sequencing/backoff, FIN disconnect.
- **B — Receiver** (`src/receiver.c`, `src/writer.c`): file creation,
  M grant, bitmap tracking, writer thread and queue, REC_MISS
  generation (≤128 ranges), peer locking, FIN completeness check,
  idle abort, linger.
- **C — Garbler/tests/report** (`src/garbler.c`, `src/stats.c`,
  `scripts/`): loss/bit-flip injection in `net_send()`, statistics,
  loss sweep → `results/`, correctness matrix, graph, this report.

Shared: `src/proto.*` (wire format), `src/net.*` (sockets + checksum),
`Makefile`, `README.md`.

## Appendix A. Pseudocode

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
    builder.flush()                       // may flush early

    wait = 50 ms; silent = 0; q = 0
    loop:
        q = q + 1
        send IS_BLAST_OVER(first, last, q)
        if matching REC_MISS(q) arrives within wait:
            if list is empty: break       // blast delivered
            for each (s, e) in list, r in s..e:
                builder.add(r, buffer.get(r))
            builder.flush(); wait = 50 ms; silent = 0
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
        list = runs of zero bits in [first, last]      // at most 128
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
