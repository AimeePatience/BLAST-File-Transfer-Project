#!/usr/bin/env bash
# run_tests.sh - BLAST throughput vs. packet-loss experiment
#
# Generates a random test file, then for each loss rate in LOSS_RATES runs
# RUNS transfers on 127.0.0.1 and records the sender-reported elapsed time
# (connection setup + blasts + recovery; FIN teardown excluded), packet
# counters and throughput to results/results.csv. Every transfer is
# verified with sha256sum. results/results_avg.csv holds per-loss
# mean/median/stddev.
#
# Usage: scripts/run_tests.sh [file_size_mb] [record_size] [M]
# Env:   LOSS_RATES, RUNS, PORT
# Requires: gcc, make, bash, coreutils, awk (python3+matplotlib for plot.py)

set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
RESULTS="$ROOT/results"
mkdir -p "$RESULTS"

FILE_SIZE_MB=${1:-12}
REC_SIZE=${2:-512}
M=${3:-2000}
PORT=${PORT:-15555}
RUNS=${RUNS:-5}
LOSS_RATES=${LOSS_RATES:-"0 0.01 0.02 0.05 0.10 0.20 0.30"}
LINGER=1

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
TESTFILE="$WORK/test_input.bin"
RECV_DIR="$WORK/received"
LOGS="$WORK/logs"
CSV="$RESULTS/results.csv"
mkdir -p "$RECV_DIR" "$LOGS"

make -s -C "$ROOT" all || { echo "build failed"; exit 1; }

dd if=/dev/urandom of="$TESTFILE" bs=1M count="$FILE_SIZE_MB" status=none
SRC_SUM=$(sha256sum "$TESTFILE" | cut -d' ' -f1)

{
    echo "date=$(date -u +%FT%TZ)"
    echo "kernel=$(uname -sr)"
    echo "rmem_max=$(cat /proc/sys/net/core/rmem_max 2>/dev/null || echo n/a)"
    echo "file_mb=$FILE_SIZE_MB record_size=$REC_SIZE M=$M runs=$RUNS"
} > "$RESULTS/env.txt"

printf "loss_rate,run,elapsed_s,mbps,sent,dropped,recv,retrans,sha_ok\n" > "$CSV"

for LOSS in $LOSS_RATES; do
    for RUN in $(seq 1 "$RUNS"); do
        rm -f "$RECV_DIR/test_input.bin"
        ( cd "$RECV_DIR" && BLAST_LOSS=$LOSS "$ROOT/receiver" "$PORT" "$LINGER" \
            >"$LOGS/recv_${LOSS}_${RUN}.log" 2>&1 ) &
        RPID=$!
        sleep 0.3    # let the receiver bind

        BLAST_LOSS=$LOSS "$ROOT/sender" "$TESTFILE" 127.0.0.1 "$PORT" \
            "$REC_SIZE" "$M" >"$LOGS/send_${LOSS}_${RUN}.log" 2>&1
        SRC=$?
        wait $RPID 2>/dev/null

        GOT=$(sha256sum "$RECV_DIR/test_input.bin" 2>/dev/null | cut -d' ' -f1)
        SHA_OK=FAIL
        [ "$GOT" = "$SRC_SUM" ] && [ "$SRC" -eq 0 ] && SHA_OK=ok

        S=$(grep '^\[sender\]' "$LOGS/send_${LOSS}_${RUN}.log" | tail -1)
        field() { echo "$S" | sed -n "s/.* $1=\([0-9.]*\).*/\1/p"; }
        ELAPSED=$(field elapsed); SENT=$(field sent); DROP=$(field dropped)
        RECV=$(field recv);       RETR=$(field retrans)
        MBPS=$(field throughput)

        echo "$LOSS,$RUN,${ELAPSED:-0},${MBPS:-0},${SENT:-0},${DROP:-0},${RECV:-0},${RETR:-0},$SHA_OK" >> "$CSV"
        echo "loss=$LOSS run=$RUN elapsed=${ELAPSED}s ${MBPS}MB/s retrans=${RETR} sha=$SHA_OK"
    done
done

# per-loss summary: loss_rate,mean_mbps,median_mbps,stddev_mbps,mean_retrans
awk -F, 'NR>1 && $9=="ok" {n[$1]++; v[$1,n[$1]]=$4; s[$1]+=$4; r[$1]+=$8}
END {
  for (k in n) {
    m=s[k]/n[k]; ss=0
    for (i=1;i<=n[k];i++) { a[i]=v[k,i]; ss+=(a[i]-m)^2 }
    for (i=1;i<=n[k];i++) for (j=i+1;j<=n[k];j++) if (a[j]<a[i]) {t=a[i];a[i]=a[j];a[j]=t}
    med = (n[k]%2) ? a[(n[k]+1)/2] : (a[n[k]/2]+a[n[k]/2+1])/2
    printf "%s,%.4f,%.4f,%.4f,%.2f\n", k, m, med, sqrt(ss/n[k]), r[k]/n[k]
  }
}' "$CSV" | sort -t, -k1,1n > "$RESULTS/results_avg.csv"

FAILED=$(grep -c ',FAIL$' "$CSV")
echo "done. raw: $CSV  summary: $RESULTS/results_avg.csv  (failed transfers: $FAILED)"
echo "plot with: python3 scripts/plot.py"
exit "$FAILED"
