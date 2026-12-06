#!/bin/sh
# Boot QEMU, check 200 / 404 / 400 / keep-alive, then stop that QEMU.

set -eu
root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
cd "$root"
mkdir -p build
PORT=${PORT:-18080}
PORT=$(python3 - "$PORT" << 'PY'
import socket
import sys
start = int(sys.argv[1])
for port in range(start, start + 10):
    sock = socket.socket()
    sock.settimeout(0.2)
    try:
        rc = sock.connect_ex(("127.0.0.1", port))
    finally:
        sock.close()
    if rc != 0:
        print(port)
        raise SystemExit(0)
sys.stderr.write("no free port\n")
raise SystemExit(1)
PY
)

rm -f build/uart.log build/qemu.pid
qemu-system-arm \
  -machine mps2-an385 \
  -nographic \
  -monitor none \
  -kernel build/http.elf \
  -nic user,mac=52:54:00:12:34:56,hostfwd=tcp:127.0.0.1:"$PORT"-:80 \
  > build/uart.log 2>&1 &
echo $! > build/qemu.pid
pid=$(cat build/qemu.pid)

cleanup() {
  if [ -f build/qemu.pid ]; then
    qpid=$(cat build/qemu.pid)
    kill "$qpid" 2>/dev/null || true
    wait "$qpid" 2>/dev/null || true
    rm -f build/qemu.pid
  fi
}
trap cleanup EXIT

ready=0
i=0
while [ "$i" -lt 75 ]; do
  # uart_puts writes CR before LF, so the line is "ready\r".
  if tr -d '\r' < build/uart.log | grep -q '^ready$'; then
    ready=1
    break
  fi
  if ! kill -0 "$pid" 2>/dev/null; then
    break
  fi
  i=$((i + 1))
  sleep 0.2
done
if [ "$ready" -ne 1 ]; then
  echo "FAIL qemu did not print ready"
  tail -n 40 build/uart.log || true
  exit 1
fi

code=$(curl -sS --http1.1 --max-time 5 -D build/hdr200.txt -o build/body200.txt -w '%{http_code}' "http://127.0.0.1:$PORT/")
body=$(cat build/body200.txt)
if [ "$code" != "200" ] || [ "$body" != "hello" ]; then
  echo "FAIL GET / code=$code body=$body"
  exit 1
fi
if ! grep -qi '^Content-Length: 5' build/hdr200.txt; then
  echo "FAIL 200 missing Content-Length"
  exit 1
fi
if ! grep -qi '^Connection: keep-alive' build/hdr200.txt; then
  echo "FAIL 200 missing keep-alive"
  exit 1
fi
echo "PASS 200"

code=$(curl -sS --http1.1 --max-time 5 -o /dev/null -D build/hdr404.txt -w '%{http_code}' "http://127.0.0.1:$PORT/missing")
if [ "$code" != "404" ]; then
  echo "FAIL 404 code=$code"
  exit 1
fi
if ! grep -qi '^Content-Length:' build/hdr404.txt; then
  echo "FAIL 404 missing Content-Length"
  exit 1
fi
echo "PASS 404"

python3 - "$PORT" << 'PY'
import socket
import sys
port = int(sys.argv[1])
sock = socket.create_connection(("127.0.0.1", port), 5)
sock.sendall(b"GET/feed HTTP/1.1\r\n\r\n")
sock.settimeout(5)
data = b""
while b"\r\n\r\n" not in data and len(data) < 4096:
    chunk = sock.recv(1024)
    if not chunk:
        break
    data += chunk
sock.close()
head = data.split(b"\r\n", 1)[0]
if not head.startswith(b"HTTP/1.1 400"):
    sys.stderr.write("FAIL 400 got %r\n" % data[:200])
    raise SystemExit(1)
if b"Content-Length:" not in data and b"content-length:" not in data.lower():
    sys.stderr.write("FAIL 400 missing Content-Length\n")
    raise SystemExit(1)
print("PASS 400")
PY

code=$(curl -sS --http1.1 --max-time 5 -o /dev/null -D build/hdr501.txt -w '%{http_code}' -X POST "http://127.0.0.1:$PORT/")
if [ "$code" != "501" ]; then
  echo "FAIL 501 code=$code"
  exit 1
fi
if ! grep -qi '^Content-Length:' build/hdr501.txt; then
  echo "FAIL 501 missing Content-Length"
  exit 1
fi
echo "PASS 501"

python3 - "$PORT" << 'PY'
import socket
import sys
port = int(sys.argv[1])
req = b"GET / HTTP/1.1\r\nHost: h\r\nContent-Length: 20000\r\n\r\n"
sock = socket.create_connection(("127.0.0.1", port), 5)
sock.sendall(req)
sock.settimeout(5)
data = b""
while b"\r\n\r\n" not in data and len(data) < 4096:
    chunk = sock.recv(1024)
    if not chunk:
        break
    data += chunk
sock.close()
if not data.startswith(b"HTTP/1.1 413"):
    sys.stderr.write("FAIL 413 got %r\n" % data[:200])
    raise SystemExit(1)
print("PASS 413")
PY

# -o applies to one URL. Repeat it so later bodies do not mix into -w.
curl -sS --http1.1 --max-time 8 \
  -o /dev/null -w '%{http_code} %{num_connects}\n' "http://127.0.0.1:$PORT/" \
  -o /dev/null -w '%{http_code} %{num_connects}\n' "http://127.0.0.1:$PORT/" \
  -o /dev/null -w '%{http_code} %{num_connects}\n' "http://127.0.0.1:$PORT/" \
  > build/keepalive.txt
python3 - << 'PY'
lines = open("build/keepalive.txt", encoding="utf-8").read().split()
# Three "code connects" pairs. A reused connection adds no further connect.
if len(lines) != 6:
    raise SystemExit("FAIL keep-alive output %r" % lines)
codes = lines[0::2]
connects = [int(n) for n in lines[1::2]]
if codes != ["200", "200", "200"] or sum(connects) != 1:
    raise SystemExit("FAIL keep-alive codes=%s connects=%s" % (codes, connects))
print("PASS keep-alive")
PY

sleep 0.3
sh scripts/size-report.sh build/http.elf build/http.map build/uart.log
echo "PASS http"
