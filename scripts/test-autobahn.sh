#!/bin/sh
# Boot build/http.elf on QEMU mps2-an385 and run the Autobahn|Testsuite
# WebSocket fuzzing client subset that fits MURO_WS_MAX_MESSAGE (2048).
#
#   sh scripts/test-autobahn.sh                       # docker
#   WSTEST=/path/to/wstest sh scripts/test-autobahn.sh # local wstest
#   AUTOBAHN_CASES='["1.*","2.*"]' sh scripts/test-autobahn.sh
#
# Covered categories: 1.* (text/binary up to 128 B; 1.1.6-1.1.8 and
# 1.2.6-1.2.8 send 64 KiB+ and are excluded), 2.* (ping/pong), 3.* (RSV),
# 4.* (reserved opcodes), 5.* (fragmentation), 6.* (UTF-8), 7.* (close),
# 8.* (misc). 9.* and 10.* send 64 KiB-16 MiB payloads past the 2048-byte
# static cap. 12.* and 13.* test permessage-deflate, which is not negotiated.
#
# Exits non-zero unless every planned case completes with behavior and
# close behavior in (OK, INFORMATIONAL), and QEMU prints no fault or fuse.

set -eu
root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
cd "$root"

OUT=${AUTOBAHN_OUT:-"$root/build/autobahn-out"}
IMAGE=${AUTOBAHN_IMAGE:-"crossbario/autobahn-testsuite:25.10.1"}
CASES=${AUTOBAHN_CASES:-'["1.*", "2.*", "3.*", "4.*", "5.*", "6.*", "7.*", "8.*"]'}
EXCLUDE=${AUTOBAHN_EXCLUDE:-'["1.1.6", "1.1.7", "1.1.8", "1.2.6", "1.2.7", "1.2.8"]'}
if [ -z "${AUTOBAHN_CASES:-}" ] && [ -z "${AUTOBAHN_EXCLUDE:-}" ]; then
  EXPECTED_CASES=${AUTOBAHN_EXPECTED_CASES:-240}
else
  EXPECTED_CASES=${AUTOBAHN_EXPECTED_CASES:-0}
fi
WSTEST=${WSTEST:-""}
PORT=${PORT:-18090}

if [ ! -f build/http.elf ]; then
  echo "autobahn: build/http.elf is missing (run make first)" >&2
  exit 1
fi

if [ -z "$WSTEST" ] && ! docker info >/dev/null 2>&1; then
  echo "autobahn: docker is not usable (start docker, or set WSTEST)" >&2
  exit 1
fi

PORT=$(python3 - "$PORT" << 'PY'
import socket
import sys
start = int(sys.argv[1])
for port in range(start, start + 20):
    sock = socket.socket()
    sock.settimeout(0.2)
    try:
        rc = sock.connect_ex(("127.0.0.1", port))
    finally:
        sock.close()
    if rc != 0:
        print(port)
        raise SystemExit(0)
sys.stderr.write("autobahn: no free port\n")
raise SystemExit(1)
PY
)

BIND="127.0.0.1"
URL_HOST="127.0.0.1"
DOCKER_HOST_NET=1
if [ -z "$WSTEST" ] && [ "$(uname -s)" = "Darwin" ]; then
  # Docker Desktop on macOS runs containers inside a Linux VM, so --network host
  # cannot reach macOS 127.0.0.1. Binding QEMU to 0.0.0.0 lets the container
  # connect via host.docker.internal, which briefly exposes this test port on
  # the local network while the suite runs. Set WSTEST to keep it on 127.0.0.1.
  BIND="0.0.0.0"
  URL_HOST="host.docker.internal"
  DOCKER_HOST_NET=0
fi

rm -rf "$OUT"
mkdir -p "$OUT/reports"

qemu-system-arm \
  -machine mps2-an385 \
  -nographic \
  -monitor none \
  -kernel build/http.elf \
  -nic user,mac=52:54:00:12:34:56,hostfwd=tcp:"$BIND":"$PORT"-:80 \
  > "$OUT/uart.log" 2>&1 &
qpid=$!

cleanup() {
  if [ -n "${qpid:-}" ]; then
    kill "$qpid" 2>/dev/null || true
    wait "$qpid" 2>/dev/null || true
  fi
}
trap cleanup EXIT

ready=0
i=0
while [ "$i" -lt 75 ]; do
  if [ -f "$OUT/uart.log" ] && tr -d '\r' < "$OUT/uart.log" | grep -q '^ready$'; then
    ready=1
    break
  fi
  if ! kill -0 "$qpid" 2>/dev/null; then
    break
  fi
  i=$((i + 1))
  sleep 0.2
done
if [ "$ready" -ne 1 ]; then
  echo "FAIL autobahn qemu did not print ready" >&2
  tail -n 40 "$OUT/uart.log" >&2 || true
  exit 1
fi

cat > "$OUT/fuzzingclient.json" << JSON
{
  "outdir": "./reports",
  "servers": [{ "agent": "muro-http-asm", "url": "ws://${URL_HOST}:${PORT}/ws" }],
  "cases": ${CASES},
  "exclude-cases": ${EXCLUDE},
  "exclude-agent-cases": {}
}
JSON

echo "autobahn: QEMU listening on ${BIND}:${PORT} (/ws); running fuzzingclient..."
if [ -n "$WSTEST" ]; then
  (cd "$OUT" && "$WSTEST" -m fuzzingclient -s fuzzingclient.json > "$OUT/wstest.log" 2>&1)
elif [ "$DOCKER_HOST_NET" -eq 1 ]; then
  docker run --rm --network host \
    -v "$OUT:/work" -w /work \
    "$IMAGE" wstest -m fuzzingclient -s fuzzingclient.json > "$OUT/wstest.log" 2>&1
else
  docker run --rm --platform linux/amd64 \
    -v "$OUT:/work" -w /work \
    "$IMAGE" wstest -m fuzzingclient -s fuzzingclient.json > "$OUT/wstest.log" 2>&1
fi

if tr -d '\r' < "$OUT/uart.log" | grep -Eq '^(fault|fuse)$'; then
  echo "FAIL autobahn guest printed fault or fuse:" >&2
  tr -d '\r' < "$OUT/uart.log" | grep -E '^(fault|fuse)$' | head -n 10 >&2
  exit 1
fi

python3 - "$OUT/reports/index.json" "$OUT/wstest.log" "$EXPECTED_CASES" << 'PY'
import collections
import json
import re
import sys

idx_path, log_path, expected = sys.argv[1], sys.argv[2], int(sys.argv[3])
idx = json.load(open(idx_path, encoding="utf-8"))
bad = 0
if not idx or not any(idx.values()):
    print("FAIL autobahn: no results (see wstest.log)", file=sys.stderr)
    sys.exit(1)

log = open(log_path, encoding="utf-8", errors="replace").read()
fails = re.findall(r"^Connection to .* failed.*$", log, re.M)
planned = None
m = re.search(r"^Cases = (\[.*\])\s*$", log, re.M)
if m:
    try:
        planned = json.loads(m.group(1).replace("'", '"'))
    except json.JSONDecodeError:
        planned = None

for agent, cases in idx.items():
    counts = collections.Counter(c["behavior"] for c in cases.values())
    close = collections.Counter(c["behaviorClose"] for c in cases.values())
    total = len(cases)
    print(f"autobahn {agent}: {total} cases")
    print("  behavior: " + ", ".join(f"{k} {v}" for k, v in sorted(counts.items())))
    print("  close:    " + ", ".join(f"{k} {v}" for k, v in sorted(close.items())))

    def key(c):
        return tuple(int(x) for x in c.split("."))

    allowed = ("OK", "INFORMATIONAL")
    for cid in sorted(cases, key=key):
        c = cases[cid]
        if c["behavior"] not in allowed or c["behaviorClose"] not in allowed:
            bad += 1
            print(f"  FAIL {cid}: behavior={c['behavior']} close={c['behaviorClose']}")
    passed = sum(
        1
        for c in cases.values()
        if c["behavior"] in allowed and c["behaviorClose"] in allowed
    )
    print(f"  passed {passed}/{total}, failed {total - passed}")
    if expected > 0 and total != expected:
        print(f"  incomplete: got {total} cases, expected {expected}", file=sys.stderr)
        bad += 1
    if planned is None:
        if expected == 0:
            print("  FAIL autobahn: could not parse planned Cases = [...] from wstest.log", file=sys.stderr)
            bad += 1
    else:
        if expected > 0 and len(planned) != expected:
            print(f"  unexpected plan: {len(planned)} planned cases, expected {expected}", file=sys.stderr)
            bad += 1
        missing = [c for c in planned if c not in cases]
        if missing:
            print(f"  incomplete: {total} of {len(planned)} planned cases", file=sys.stderr)
            extra = "..." if len(missing) > 20 else ""
            print("  missing: " + ", ".join(missing[:20]) + extra, file=sys.stderr)
            bad += 1

if fails:
    for line in fails:
        print("FAIL autobahn: " + line, file=sys.stderr)
    bad += 1

if bad:
    sys.exit(1)
print("PASS autobahn")
PY
