#!/usr/bin/env bash
# run_tests.sh - BLAST throughput vs. packet-loss experiment (Person C)
#
# Generates a test file, then for each loss rate in LOSS_RATES runs
# RECEIVER_RUNS transfers on 127.0.0.1 and records elapsed time,
# packets sent/dropped/retransmitted and throughput to results.csv.
# Verifies each transfer with sha256sum.
#
# Usage: ./run_tests.sh [file_size_mb] [record_size] [M]
# Env:   LOSS_RATES, RECEIVER_RUNS, PORT
# Requires: gcc, bash, coreutils, sha256sum (python3+matplotlib for plot.py)

set -u
ROOT=$(cd "$(dirname "$0")" && pwd)
cd "$ROOT"

FILE_SIZE_MB=${1:-12}
REC_SIZE=${2:-512}
M=${3:-2000}
PORT=${PORT:-15555}
RECEIVER_RUNS=${RECEIVER_RUNS:-2}
LOSS_RATES=${LOSS_RATES:-"0 0.01 0.02 0.05 0.10 0.20 0.30"}
LINGER=3

TESTFILE=test_input.bin
RECV_DIR=received
CSV=results.csv

make -s all || { echo "build failed"; exit 1; }

# ---- test file: deterministic pseudo-random content ----
if [ ! -f "$TESTFILE" ] || [ "$(stat -c%s "$TESTFILE")" -ne "$((FILE_SIZE_MB*1024*1024))" ]; then
    echo "generating ${FILE_SIZE_MB}MB test file..."
    dd if=/dev/urandom of="$TESTFILE" bs=1M count="$FILE_SIZE_MB" status=none
fi
SRC_SUM=$(sha256sum "$TESTFILE" | cut -d' ' -f1)
mkdir -p "$RECV_DIR"

printf "loss_rate,run,elapsed_s,mbps,sent,dropped,recv,retrans,sha_ok\n" > "$CSV"

for LOSS in $LOSS_RATES; do
    for RUN in $(seq 1 "$RECEIVER_RUNS"); do
        # receiver runs inside $RECV_DIR so it cannot clobber $TESTFILE
        rm -f "$RECV_DIR/test_input.bin"
        ( cd "$RECV_DIR" && BLAST_LOSS=$LOSS "$ROOT/receiver" "$PORT" "$LINGER" \
            >"$ROOT/recv_${LOSS}_${RUN}.log" 2>&1 ) &
        RPID=$!
        sleep 0.3    # let the receiver bind

        T0=$(date +%s%N)
        BLAST_LOSS=$LOSS ./sender "$TESTFILE" 127.0.0.1 "$PORT" \
            "$REC_SIZE" "$M" >"send_${LOSS}_${RUN}.log" 2>&1
        SRC=$?
        T1=$(date +%s%N)
        wait $RPID 2>/dev/null

        read ELAPSED MBPS <<<"$(awk -v a="$T0" -v b="$T1" -v mb="$FILE_SIZE_MB" \
            'BEGIN{e=(b-a)/1e9; printf "%.3f %.4f", e, mb/e}')"

        GOT=$(sha256sum "$RECV_DIR/test_input.bin" 2>/dev/null | cut -d' ' -f1)
        SHA_OK=FAIL
        [ "$GOT" = "$SRC_SUM" ] && SHA_OK=ok

        S=$(grep '\[sender\]' "send_${LOSS}_${RUN}.log" | tail -1)
        SENT=$(echo "$S" | sed -n 's/.* sent=\([0-9]*\).*/\1/p')
        DROP=$(echo "$S" | sed -n 's/.* dropped=\([0-9]*\).*/\1/p')
        RECV=$(echo "$S" | sed -n 's/.* recv=\([0-9]*\).*/\1/p')
        RETR=$(echo "$S" | sed -n 's/.* retrans=\([0-9]*\).*/\1/p')

        echo "$LOSS,$RUN,$ELAPSED,$MBPS,${SENT:-0},${DROP:-0},${RECV:-0},${RETR:-0},$SHA_OK" >> "$CSV"
        echo "loss=$LOSS run=$RUN ${MBPS}MB/s sha=$SHA_OK src_rc=$SRC"
        rm -f "$RECV_DIR/test_input.bin"
    done
done

# per-loss averages for plot.py: loss_rate,mean_mbps
awk -F, 'NR>1{s[$1]+=$4;n[$1]++}END{for(k in s)print k","s[k]/n[k]}' \
    "$CSV" | sort -n > results_avg.csv

echo "done. results in $CSV (averages in results_avg.csv)"
echo "plot with: python3 plot.py   (produces throughput_vs_loss.png)"
