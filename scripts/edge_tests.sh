#!/usr/bin/env bash
# edge_tests.sh - correctness matrix: odd sizes, every record size, M range,
# loss, corruption, and receiver/sender failure behaviour.
# Run from anywhere:  make test    (or scripts/edge_tests.sh)
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
make -s -C "$ROOT" all || exit 1
PORT=${PORT:-17000}
FAILS=0

mkdir -p "$WORK/rx"
head -c 0        /dev/zero    > "$WORK/empty.bin"
head -c 1        /dev/urandom > "$WORK/one.bin"
head -c 511      /dev/urandom > "$WORK/s511.bin"
head -c 512      /dev/urandom > "$WORK/s512.bin"
head -c 513      /dev/urandom > "$WORK/s513.bin"
head -c 3000001  /dev/urandom > "$WORK/odd.bin"
head -c 12582912 /dev/urandom > "$WORK/big.bin"

# transfer FILE REC M [ENV...]  -> prints PASS/FAIL
transfer() {
    local f=$1 rec=$2 m=$3; shift 3
    local name; name=$(basename "$f")
    rm -f "$WORK/rx/$name"; PORT=$((PORT+1))
    ( cd "$WORK/rx" && env "$@" timeout 120 "$ROOT/receiver" $PORT 1 \
        >"$WORK/r.log" 2>&1 ) &
    local rp=$!
    sleep 0.2
    env "$@" timeout 120 "$ROOT/sender" "$f" 127.0.0.1 $PORT "$rec" "$m" \
        >"$WORK/s.log" 2>&1
    local src=$?
    wait $rp; local rrc=$?
    if cmp -s "$f" "$WORK/rx/$name" && [ $src -eq 0 ] && [ $rrc -eq 0 ]; then
        echo "PASS  $name rec=$rec M=$m $*"
    else
        echo "FAIL  $name rec=$rec M=$m $* (sender rc=$src receiver rc=$rrc)"
        FAILS=$((FAILS+1))
    fi
}

for f in empty one s511 s512 s513 odd; do
    for rec in 256 512 1024; do transfer "$WORK/$f.bin" $rec 2000 BLAST_LOSS=0; done
done
for m in 200 777 10000; do transfer "$WORK/odd.bin" 512 $m BLAST_LOSS=0; done
transfer "$WORK/big.bin" 1024 10000 BLAST_LOSS=0
transfer "$WORK/odd.bin" 512 2000 BLAST_LOSS=0.10
transfer "$WORK/odd.bin" 256 500  BLAST_LOSS=0.30
transfer "$WORK/odd.bin" 512 2000 BLAST_LOSS=0 BLAST_CORRUPT=0.05
transfer "$WORK/odd.bin" 512 2000 BLAST_LOSS=0.10 BLAST_CORRUPT=0.10

# check DESCRIPTION CONDITION...
check() {
    local what=$1; shift
    if "$@"; then echo "PASS  $what"; else echo "FAIL  $what"; FAILS=$((FAILS+1)); fi
}

# --- M negotiation: the receiver's grant is what the sender uses ---
transfer "$WORK/odd.bin" 512 2000 BLAST_MAX_M=300
check "M reduced to the receiver's limit (300)" \
    grep -q "M=300, proposed 2000" "$WORK/s.log"
transfer "$WORK/odd.bin" 512 500 BLAST_MAX_M=5000
check "M never exceeds the proposal (500)" \
    grep -q "M=500, proposed 500" "$WORK/s.log"
transfer "$WORK/odd.bin" 512 2000 BLAST_MAX_M=1
check "grant never below the spec minimum (200)" \
    grep -q "M=200, proposed 2000" "$WORK/s.log"

# --- asynchronous buffering: slow disks on both sides, with loss ---
head -c 400000 /dev/urandom > "$WORK/slow.bin"
transfer "$WORK/slow.bin" 256 200 BLAST_DISK_DELAY_US=200
check "slow disk: sender ships partial packets instead of waiting" \
    grep -q "early_flushes=[1-9]" "$WORK/s.log"
transfer "$WORK/slow.bin" 256 200 BLAST_DISK_DELAY_US=200 BLAST_LOSS=0.15

# --- a failed disk write must fail BOTH sides ---
mkdir -p "$WORK/full"; PORT=$((PORT+1))
( cd "$WORK/full" && ulimit -f 100 && timeout 60 "$ROOT/receiver" $PORT 1 \
    >"$WORK/r.log" 2>&1 ) &
rp=$!
sleep 0.2
timeout 60 "$ROOT/sender" "$WORK/odd.bin" 127.0.0.1 $PORT 512 2000 \
    >"$WORK/s.log" 2>&1
src=$?
wait $rp; rrc=$?
check "write failure reported by receiver and sender" \
    test $src -ne 0 -a $rrc -ne 0

# --- invalid arguments are rejected cleanly ---
"$ROOT/sender" "$WORK/odd.bin" 127.0.0.1 9 300 2>/dev/null \
    && { echo "FAIL  bad record size accepted"; FAILS=$((FAILS+1)); } \
    || echo "PASS  bad record size rejected"
"$ROOT/sender" /nonexistent 127.0.0.1 9 2>/dev/null \
    && { echo "FAIL  missing file accepted"; FAILS=$((FAILS+1)); } \
    || echo "PASS  missing file rejected"

# --- no receiver: sender must give up, not hang ---
if timeout 30 "$ROOT/sender" "$WORK/one.bin" 127.0.0.1 $((PORT+500)) \
        >/dev/null 2>&1; then
    echo "FAIL  sender succeeded with no receiver"; FAILS=$((FAILS+1))
else echo "PASS  sender aborts when nobody answers"; fi

# --- duplicate FILE_HDR mid/after transfer must not wipe the file ---
python3 - "$ROOT" "$WORK" $((PORT+600)) <<'PY' || { echo "FAIL  duplicate FILE_HDR test"; FAILS=$((FAILS+1)); }
import socket, struct, subprocess, sys, os, time
root, work, port = sys.argv[1], sys.argv[2], int(sys.argv[3])
def ck(b):
    s=0
    for i in range(0,len(b)-1,2): s+=b[i]|(b[i+1]<<8)
    if len(b)&1: s+=b[-1]
    while s>>16: s=(s&0xffff)+(s>>16)
    return (~s)&0xffff
def pkt(t,nseg,rs,fs,bs,be,param,body=b''):
    h=struct.pack('<BBHIIIIHH',t,nseg,rs,fs,bs,be,param,0,0)+body
    c=ck(h); return h[:22]+struct.pack('<H',c)+h[24:]
os.makedirs(work+'/dup',exist_ok=True)
rx=subprocess.Popen([root+'/receiver',str(port),'1'],cwd=work+'/dup',stderr=subprocess.DEVNULL)
time.sleep(0.3)
s=socket.socket(socket.AF_INET,socket.SOCK_DGRAM); s.settimeout(2)
data=bytes(range(256))*2
hdr=pkt(1,0,256,512,0,0,200,b'dup.bin\0')
s.sendto(hdr,('127.0.0.1',port)); assert s.recvfrom(2048)[0][0]==2
seg=struct.pack('<II',0,1)
s.sendto(pkt(3,1,256,512,0,1,0,seg+data),('127.0.0.1',port))
time.sleep(0.2)
s.sendto(hdr,('127.0.0.1',port)); assert s.recvfrom(2048)[0][0]==2   # dup
s.sendto(pkt(4,0,256,512,0,1,1),('127.0.0.1',port))
r=s.recvfrom(2048)[0]
assert r[0]==5 and r[1]==0, "records lost after duplicate FILE_HDR"
s.sendto(pkt(6,0,256,512,0,0,0),('127.0.0.1',port))
rx.wait(timeout=10)
assert rx.returncode==0
assert open(work+'/dup/dup.bin','rb').read()==data
PY
[ $? -eq 0 ] && echo "PASS  duplicate FILE_HDR keeps data"

# --- premature FIN must not report success; stranger packets ignored ---
python3 - "$ROOT" "$WORK" $((PORT+700)) <<'PY' || { echo "FAIL  premature FIN test"; FAILS=$((FAILS+1)); }
import socket, struct, subprocess, sys, os, time
root, work, port = sys.argv[1], sys.argv[2], int(sys.argv[3])
def ck(b):
    s=0
    for i in range(0,len(b)-1,2): s+=b[i]|(b[i+1]<<8)
    if len(b)&1: s+=b[-1]
    while s>>16: s=(s&0xffff)+(s>>16)
    return (~s)&0xffff
def pkt(t,nseg,rs,fs,bs,be,param,body=b''):
    h=struct.pack('<BBHIIIIHH',t,nseg,rs,fs,bs,be,param,0,0)+body
    c=ck(h); return h[:22]+struct.pack('<H',c)+h[24:]
os.makedirs(work+'/fin',exist_ok=True)
rx=subprocess.Popen([root+'/receiver',str(port),'1'],cwd=work+'/fin',stderr=subprocess.DEVNULL)
time.sleep(0.3)
s=socket.socket(socket.AF_INET,socket.SOCK_DGRAM); s.settimeout(2)
s.sendto(pkt(1,0,256,1024,0,0,200,b'fin.bin\0'),('127.0.0.1',port)); s.recvfrom(2048)
s.sendto(pkt(6,0,256,1024,0,0,0),('127.0.0.1',port))   # FIN, nothing received
time.sleep(0.5)
assert rx.poll() is None, "receiver accepted FIN with missing records"
rx.kill()
PY
[ $? -eq 0 ] && echo "PASS  premature FIN ignored"

echo
[ $FAILS -eq 0 ] && echo "ALL EDGE TESTS PASSED" || echo "$FAILS EDGE TEST(S) FAILED"
exit $FAILS
