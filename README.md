# BLAST File Transfer over UDP — CSc412 Project

Fast, acknowledgement-light file transfer between two hosts using UDP
datagrams, per the BLAST specification (CSc412_file_tfr_pjct.pdf).

## Team

| Role | Member | Files |
|------|--------|-------|
| A — Sender | Patience Divine Aimee IZERE | `src/sender.c`, `src/reader.c`, `src/proto.h` |
| B — Receiver | Hirwa Divin IRADUKUNDA | `src/receiver.c`, `src/writer.c` |
| C — Garbler / tests / report | Gaju Dorcas BWENGE | `src/garbler.c`, `src/stats.c`, `scripts/`, `REPORT.md` |

Shared: `src/proto.h`, `src/proto.c`, `src/net.c`, `src/net.h`, `src/diskdelay.h`, `Makefile`.

## Layout

```
Makefile            builds ./sender and ./receiver (objects in build/)
src/                C sources
scripts/            edge_tests.sh, run_tests.sh, plot.py
results/            loopback results, lan_results.csv (two machines), env.txt, graph
REPORT.md           write-up
```

## Protocol summary

- **Phase 1** — sender emits `FILE_HDR` (file size, record size
  256/512/1024, destination filename, M) until `FILE_HDR_ACK` arrives;
  1 s timeout, up to 10 attempts. M is negotiated: the sender proposes
  it and `FILE_HDR_ACK` returns the value the receiver grants (never
  larger than proposed, never below 200), which the sender then uses.
- **Phase 2** — file is sent in *blasts* of up to `M` records. Each UDP
  payload carries up to 16 records packed into up to 16 segments
  `{(st_rec, end_rec), ...}`; the whole datagram is capped at 1400
  bytes. After each blast the sender queries `IS_BLAST_OVER(Mst,Mfin)`
  (timeout 50 ms, doubling to 400 ms on silence); the receiver answers
  `REC_MISS` with the missing record ranges and the sender retransmits
  only those until the list is empty.
- **Phase 3** — after the final empty `REC_MISS` the sender emits `FIN`
  (5 times, since FIN has no ack); the receiver checks that every record
  arrived, lingers a few seconds answering retransmitted `IS_BLAST_OVER`
  queries, then exits (status 0 only if the file is complete).

Disk and network run asynchronously. The sender has a disk-reader thread
filling a buffer of 2M records and sends whatever is available; the
receiver queues segments for a disk-writer thread (queue of M segments)
and confirms the last blast only after everything has been written.

Everything is keyed by record number — never arrival order — so
duplicates, reordering and loss are all tolerated. All header integers
are little-endian on the wire, and every datagram carries a 16-bit
Internet checksum; corrupted datagrams are discarded and recovered like
losses. Files are limited to 4 GiB − 1 (32-bit `file_size` field); the
sender refuses larger files.

## Build & run (Linux)

```sh
make

# terminal 1 (receiver writes the file named in FILE_HDR into cwd)
./receiver 15555

# terminal 2
./sender bigfile.bin 127.0.0.1 15555 512 2000
```

Usage: `sender <file> <host> <port> [record_size] [M] [loss]` and
`receiver <port> [linger_sec] [loss] [max_M]`. The optional `loss` argument (or
the `BLAST_LOSS` env var) sets the garbler's packet-drop probability,
e.g. `0.1` = 10 %. `BLAST_CORRUPT=p` additionally flips one bit in a
fraction `p` of sent datagrams.

`max_M` (or `BLAST_MAX_M`) caps the M the receiver grants; by default it
is estimated from the size of its socket receive buffer.
`BLAST_DISK_DELAY_US=n` simulates a slow disk (per record read, per
segment written) for testing the buffering.

The receiver serves one sender (the address of the first valid
`FILE_HDR`), handles one file, and aborts if that sender is silent for
30 s.

## Tests and experiments

```sh
make test                       # correctness matrix (scripts/edge_tests.sh)
scripts/run_tests.sh 12 512 2000   # 12 MB, 512 B records, M=2000, 5 runs/loss
python3 scripts/plot.py         # needs matplotlib -> results/throughput_vs_loss.png
```

`results/results.csv` columns:
`loss_rate, run, elapsed_s, mbps, sent, dropped, recv, retrans, sha_ok`.
`results/results_avg.csv` columns:
`loss_rate, mean_mbps, median_mbps, stddev_mbps, mean_retrans`.
`elapsed_s` is measured by the sender and excludes the FIN teardown.

See `REPORT.md` for the write-up and `BLAST_challenges_report.pdf` for the
challenges-and-pseudocode report.
