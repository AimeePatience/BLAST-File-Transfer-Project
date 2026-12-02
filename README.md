# BLAST File Transfer over UDP — CSc412 Project

Fast, acknowledgement-light file transfer between two hosts using UDP
datagrams, per the BLAST specification (CSc412_file_tfr_pjct.pdf).

## Team

| Role | Member | Files |
|------|--------|-------|
| A — Sender | Patience Divine Aimee IZERE | `sender.c`, `proto.h` |
| B — Receiver | Hirwa Divin IRADUKUNDA | `receiver.c` |
| C — Garbler / tests / report | Gaju Dorcas BWENGE | `garbler.c`, `stats.c`, `run_tests.sh`, `plot.py` |

Shared: `proto.h`, `proto.c`, `net.c`, `net.h`, `Makefile`.

## Protocol summary

- **Phase 1** — sender emits `FILE_HDR` (file size, record size
  256/512/1024, destination filename, M) until `FILE_HDR_ACK` arrives;
  2 s timeout with retransmission.
- **Phase 2** — file is sent in *blasts* of up to `M` records. Each UDP
  payload carries up to 16 records packed into up to 16 segments
  `{(st_rec, end_rec), ...}`; the whole datagram is capped at 1400
  bytes. After each blast the sender queries `IS_BLAST_OVER(Mst,Mfin)`;
  the receiver answers `REC_MISS` with the missing record ranges and
  the sender retransmits only those until the list is empty.
- **Phase 3** — after the final empty `REC_MISS` the sender emits `FIN`;
  the receiver lingers a few seconds answering retransmitted
  `IS_BLAST_OVER` queries, then exits.

Everything is keyed by record number — never arrival order — so
duplicates, reordering and loss are all tolerated.

## Build & run (Linux)

```sh
make

# terminal 1 (receiver writes the file named in FILE_HDR into cwd)
./receiver 15555

# terminal 2
./sender bigfile.bin 127.0.0.1 15555 512 2000
```

Optional trailing argument on either binary (or `BLAST_LOSS` env var)
sets the garbler's packet-drop probability, e.g. `0.1` = 10% loss.

## Experiments

```sh
./run_tests.sh 12 512 2000     # 12 MB file, 512 B records, M=2000
# writes results.csv; then:
python3 plot.py                 # -> throughput_vs_loss.png
```

`results.csv` columns:
`loss_rate, run, elapsed_s, mbps, sent, dropped, recv, retrans, sha_ok`.

See `REPORT.md` for the write-up template.
