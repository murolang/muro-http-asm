#!/bin/sh
# Boot QEMU, check the HTTP behavior and the /ws WebSocket upgrade, then stop that QEMU.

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
  if [ -f build/uart.log ] && tr -d '\r' < build/uart.log | grep -q '^ready$'; then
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
if ! grep -qi '^Date: Thu, 01 Jan 1970 00:00:00 GMT' build/hdr200.txt; then
  echo "FAIL 200 missing Date"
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
import re
import socket
import sys
port = int(sys.argv[1])
limits = open("core/muro_limits.h", encoding="utf-8").read()
body = int(re.search(r"#define MURO_BODY_LIMIT (\d+)", limits).group(1))
req = ("GET / HTTP/1.1\r\nHost: h\r\nContent-Length: %d\r\n\r\n" % (body + 1)).encode()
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

# A GET that declares a body of exactly the buffered body limit, and sends
# it, is served with 200 and keep-alive. The body is consumed, so a second
# request on the same connection is answered too.
python3 - "$PORT" << 'PY'
import re
import socket
import sys
import time

port = int(sys.argv[1])
limits = open("core/muro_limits.h", encoding="utf-8").read()
body = int(re.search(r"#define MURO_BODY_LIMIT (\d+)", limits).group(1))

def read_response(sock, deadline):
    data = b""
    closed = False
    while time.time() < deadline:
        sock.settimeout(0.5)
        try:
            chunk = sock.recv(4096)
        except socket.timeout:
            continue
        if not chunk:
            closed = True
            break
        data += chunk
        mark = data.find(b"\r\n\r\n")
        if mark < 0:
            continue
        head = data[:mark].decode("latin1")
        length = 0
        for line in head.split("\r\n"):
            if line.lower().startswith("content-length:"):
                length = int(line.split(":", 1)[1].strip())
        end = mark + 4 + length
        if len(data) >= end:
            return data[:end], data[end:], closed
    return data, b"", closed

first = (
    "GET / HTTP/1.1\r\nHost: h\r\nContent-Length: %d\r\n\r\n" % body
).encode() + b"x" * body
sock = socket.create_connection(("127.0.0.1", port), 5)
sock.sendall(first)
resp1, rest, closed = read_response(sock, time.time() + 8)
if not resp1.startswith(b"HTTP/1.1 200") or b"connection: keep-alive" not in resp1.lower():
    sys.stderr.write("FAIL body-limit first got %r\n" % resp1[:200])
    raise SystemExit(1)
if closed or rest:
    sys.stderr.write("FAIL body-limit first closed=%s rest=%r\n" % (closed, rest[:200]))
    raise SystemExit(1)
print("PASS body-limit %d buffered" % body)

sock.sendall(b"GET / HTTP/1.1\r\nHost: h\r\n\r\n")
resp2, rest, closed = read_response(sock, time.time() + 8)
sock.close()
if not resp2.startswith(b"HTTP/1.1 200") or b"hello" not in resp2:
    sys.stderr.write("FAIL body-limit second got %r\n" % resp2[:200])
    raise SystemExit(1)
print("PASS body-limit keep-alive")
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

python3 - "$PORT" << 'PY'
import socket
import sys
import time

port = int(sys.argv[1])
req = b"GET / HTTP/1.1\r\nHost: h\r\n\r\n"

def read_http(sock, limit, deadline):
    data = b""
    sock.settimeout(0.5)
    while len(data) < limit and time.time() < deadline:
        try:
            chunk = sock.recv(2048)
        except socket.timeout:
            if data:
                break
            continue
        if not chunk:
            break
        data += chunk
    return data

def responses(data):
    out = []
    buf = data
    while buf.startswith(b"HTTP/1."):
        mark = buf.find(b"\r\n\r\n")
        if mark < 0:
            break
        head = buf[:mark].decode("latin1", "replace")
        body_at = mark + 4
        status = head.split("\r\n", 1)[0]
        length = 0
        for line in head.split("\r\n"):
            if line.lower().startswith("content-length:"):
                length = int(line.split(":", 1)[1].strip())
        if body_at + length > len(buf):
            break
        out.append((status, head, buf[body_at:body_at + length]))
        buf = buf[body_at + length:]
    return out

sock = socket.create_connection(("127.0.0.1", port), 5)
sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
for i in range(len(req)):
    sock.sendall(req[i:i + 1])
    time.sleep(0.01)
data = read_http(sock, 4096, time.time() + 8)
sock.close()
got = responses(data)
if len(got) != 1 or not got[0][0].startswith("HTTP/1.1 200") or got[0][2] != b"hello":
    sys.stderr.write("FAIL split got %r\n" % data[:300])
    raise SystemExit(1)
print("PASS split")
PY

python3 - "$PORT" << 'PY'
import socket
import sys
import time

port = int(sys.argv[1])

def read_some(sock, deadline):
    data = b""
    sock.settimeout(0.5)
    while time.time() < deadline:
        try:
            chunk = sock.recv(2048)
        except socket.timeout:
            if data:
                break
            continue
        if not chunk:
            break
        data += chunk
        if data.count(b"HTTP/1.1 ") >= 3 and data.endswith(b"hello"):
            break
    return data

one = (
    b"GET / HTTP/1.1\r\nHost: h\r\n\r\n"
    b"GET / HTTP/1.1\r\nHost: h\r\n\r\n"
    b"GET / HTTP/1.1\r\nHost: h\r\n\r\n"
)
sock = socket.create_connection(("127.0.0.1", port), 5)
sock.sendall(one)
data = read_some(sock, time.time() + 8)
sock.close()
codes = []
rest = data
while rest.startswith(b"HTTP/1."):
    line, _, rest = rest.partition(b"\r\n")
    codes.append(line)
    # Skip to the next status line. Bodies here are "hello" or empty.
    nxt = rest.find(b"HTTP/1.")
    if nxt < 0:
        break
    rest = rest[nxt:]
if codes != [b"HTTP/1.1 200 OK", b"HTTP/1.1 200 OK", b"HTTP/1.1 200 OK"]:
    sys.stderr.write("FAIL pipeline got %r\n" % data[:500])
    raise SystemExit(1)
print("PASS pipeline")

mid = (
    b"GET / HTTP/1.1\r\nHost: h\r\n\r\n"
    b"GET /missing HTTP/1.1\r\nHost: h\r\n\r\n"
    b"GET / HTTP/1.1\r\nHost: h\r\n\r\n"
)
sock = socket.create_connection(("127.0.0.1", port), 5)
sock.sendall(mid)
sock.settimeout(0.5)
data = b""
end = time.time() + 8
closed = False
while time.time() < end:
    try:
        chunk = sock.recv(2048)
    except socket.timeout:
        if data:
            break
        continue
    if not chunk:
        closed = True
        break
    data += chunk
    if b"404" in data:
        # Drain the close.
        try:
            sock.settimeout(5)
            extra = sock.recv(2048)
        except socket.timeout:
            extra = b"timeout"
        if extra == b"":
            closed = True
        else:
            data += extra
        break
sock.close()
first = data.find(b"HTTP/1.1 200")
second = data.find(b"HTTP/1.1 404")
third = data.find(b"HTTP/1.1 200", second + 1 if second >= 0 else 0)
if first < 0 or second < 0 or first > second or third >= 0:
    sys.stderr.write("FAIL pipeline-404 got %r\n" % data[:500])
    raise SystemExit(1)
if b"Connection: close" not in data and b"connection: close" not in data.lower():
    sys.stderr.write("FAIL pipeline-404 missing close\n")
    raise SystemExit(1)
if not closed:
    sys.stderr.write("FAIL pipeline-404 socket stayed open\n")
    raise SystemExit(1)
print("PASS pipeline-404")

close_req = b"GET / HTTP/1.1\r\nHost: h\r\nConnection: close\r\n\r\n"
sock = socket.create_connection(("127.0.0.1", port), 5)
sock.sendall(close_req)
sock.settimeout(5)
data = b""
while b"hello" not in data and len(data) < 4096:
    chunk = sock.recv(1024)
    if not chunk:
        break
    data += chunk
# The book forces close when the request asks for it. Only an empty
# read (EOF) or a reset counts as the peer closing.
tail = b""
sock.settimeout(5)
try:
    tail = sock.recv(1024)
except socket.timeout:
    tail = b"timeout"
except ConnectionResetError:
    tail = b""
sock.close()
if not data.startswith(b"HTTP/1.1 200") or b"Connection: close" not in data:
    sys.stderr.write("FAIL close got %r\n" % data[:300])
    raise SystemExit(1)
if tail != b"":
    sys.stderr.write("FAIL close socket stayed open, extra %r\n" % tail[:200])
    raise SystemExit(1)
print("PASS close")
PY

python3 - "$PORT" << 'PY'
import re
import socket
import sys
import time

port = int(sys.argv[1])
limits = open("core/muro_limits.h", encoding="utf-8").read()
header = int(re.search(r"#define MURO_HEADER_LIMIT (\d+)", limits).group(1))
# A finished header block of exactly headerLimit bytes is still legal.
prefix = b"GET / HTTP/1.1\r\nHost: h\r\nX-Pad: "
suffix = b"\r\n\r\n"
pad = header - len(prefix) - len(suffix)
if pad <= 0:
    sys.stderr.write("FAIL limit-fit setup %d\n" % pad)
    raise SystemExit(1)
req = prefix + (b"a" * pad) + suffix
if len(req) != header:
    sys.stderr.write("FAIL limit-fit len %d\n" % len(req))
    raise SystemExit(1)
sock = socket.create_connection(("127.0.0.1", port), 5)
sock.sendall(req)
sock.settimeout(5)
data = b""
while b"hello" not in data and len(data) < 8192:
    chunk = sock.recv(1024)
    if not chunk:
        break
    data += chunk
sock.close()
if not data.startswith(b"HTTP/1.1 200"):
    sys.stderr.write("FAIL limit-fit got %r\n" % data[:300])
    raise SystemExit(1)
print("PASS limit-fit")

def read_closed(sock):
    # closed is true only when the peer closed: an empty read (EOF) or a
    # reset. A timeout means the socket stayed open.
    data = b""
    closed = False
    sock.settimeout(20)
    try:
        while len(data) < 4096:
            chunk = sock.recv(1024)
            if not chunk:
                closed = True
                break
            data += chunk
    except socket.timeout:
        pass
    except ConnectionResetError:
        closed = True
    try:
        sock.close()
    except OSError:
        pass
    return data, closed

def keep_alive(label):
    req = b"GET / HTTP/1.1\r\nHost: h\r\n\r\n"
    sock = socket.create_connection(("127.0.0.1", port), 5)
    sock.sendall(req + req)
    sock.settimeout(5)
    data = b""
    while data.count(b"hello") < 2 and len(data) < 4096:
        chunk = sock.recv(1024)
        if not chunk:
            break
        data += chunk
    sock.close()
    if data.count(b"HTTP/1.1 200") < 2 or data.count(b"hello") < 2:
        sys.stderr.write("FAIL %s keep-alive got %r\n" % (label, data[:400]))
        raise SystemExit(1)
    if b"connection: keep-alive" not in data.lower():
        sys.stderr.write("FAIL %s keep-alive missing keep-alive\n" % label)
        raise SystemExit(1)
    print("PASS %s keep-alive" % label)

# Request line longer than headerLimit: no LF in the window, and a SP,
# so the step answers 414 and closes. The whole send stays under BUF_N.
req = b"GET / " + (b"A" * (header - 5))
if len(req) != header + 1:
    sys.stderr.write("FAIL oversize setup %d\n" % len(req))
    raise SystemExit(1)
if b"\n" in req or b" " not in req:
    sys.stderr.write("FAIL oversize shape\n")
    raise SystemExit(1)
# The read waits 45 s, past the 30 s HTTP idle timeout, so a request
# whose tail never arrived ends with the idle close instead of a read
# timeout, and the failure text names how the TCP connection ended.
def read_oversize(sock, timeout):
    data = b""
    end = "open"
    started = time.monotonic()
    sock.settimeout(timeout)
    try:
        while len(data) < 4096:
            chunk = sock.recv(1024)
            if not chunk:
                end = "eof"
                break
            data += chunk
    except socket.timeout:
        end = "timeout"
    except ConnectionResetError:
        end = "reset"
    try:
        sock.close()
    except OSError:
        pass
    return data, end, time.monotonic() - started


sock = socket.create_connection(("127.0.0.1", port), 5)
sock.sendall(req)
data, end, elapsed = read_oversize(sock, 45)
if not data.startswith(b"HTTP/1.1 414"):
    if not data and end == "timeout":
        how = "timeout with no bytes"
    elif not data and end == "reset":
        how = "reset with no bytes"
    elif not data and end == "eof":
        how = "EOF with no bytes"
    else:
        how = "%s, got %r" % (end, data[:300])
    sys.stderr.write("FAIL oversize after %.2f s: %s\n" % (elapsed, how))
    raise SystemExit(1)
if b"connection: close" not in data.lower():
    sys.stderr.write("FAIL oversize missing Connection: close\n")
    raise SystemExit(1)
if end not in ("eof", "reset"):
    sys.stderr.write("FAIL oversize socket stayed open after %.2f s: %s\n" % (elapsed, end))
    raise SystemExit(1)
print("PASS oversize")

# The listener still accepts the next connection.
sock = socket.create_connection(("127.0.0.1", port), 5)
sock.sendall(b"GET / HTTP/1.1\r\nHost: h\r\n\r\n")
sock.settimeout(5)
data = b""
while b"hello" not in data and len(data) < 4096:
    chunk = sock.recv(1024)
    if not chunk:
        break
    data += chunk
sock.close()
if not data.startswith(b"HTTP/1.1 200"):
    sys.stderr.write("FAIL after-oversize got %r\n" % data[:200])
    raise SystemExit(1)
print("PASS after-oversize")
keep_alive("after-414")

# Request line fits. The header block is one byte past headerLimit and
# has no blank line, so the step answers 431 and closes.
prefix = b"GET / HTTP/1.1\r\nHost: h\r\nX-Pad: "
pad = header + 1 - len(prefix)
if pad <= 0:
    sys.stderr.write("FAIL 431 setup %d\n" % pad)
    raise SystemExit(1)
req = prefix + (b"B" * pad)
if len(req) != header + 1 or b"\n" not in req or b"\r\n\r\n" in req:
    sys.stderr.write("FAIL 431 shape %d\n" % len(req))
    raise SystemExit(1)
sock = socket.create_connection(("127.0.0.1", port), 5)
sock.sendall(req)
data, closed = read_closed(sock)
if not data.startswith(b"HTTP/1.1 431"):
    sys.stderr.write("FAIL 431 got %r\n" % data[:300])
    raise SystemExit(1)
if b"connection: close" not in data.lower():
    sys.stderr.write("FAIL 431 missing Connection: close\n")
    raise SystemExit(1)
if not closed:
    sys.stderr.write("FAIL 431 socket stayed open\n")
    raise SystemExit(1)
print("PASS 431")

sock = socket.create_connection(("127.0.0.1", port), 5)
sock.sendall(b"GET / HTTP/1.1\r\nHost: h\r\n\r\n")
sock.settimeout(5)
data = b""
while b"hello" not in data and len(data) < 4096:
    chunk = sock.recv(1024)
    if not chunk:
        break
    data += chunk
sock.close()
if not data.startswith(b"HTTP/1.1 200"):
    sys.stderr.write("FAIL after-431 got %r\n" % data[:200])
    raise SystemExit(1)
print("PASS after-431")
keep_alive("after-431")
PY

python3 - "$PORT" << 'PY'
import re
import socket
import sys

port = int(sys.argv[1])
limits = open("core/muro_limits.h", encoding="utf-8").read()
header = int(re.search(r"#define MURO_HEADER_LIMIT (\d+)", limits).group(1))
body = int(re.search(r"#define MURO_BODY_LIMIT (\d+)", limits).group(1))
buf_n = header + body
# More than the receive buffer. The glue stores the first BUF_N bytes
# and drops the rest. The stored window has a request line and no
# blank line, and it is longer than the header limit, so the step
# answers 431 with Connection: close.
req = b"GET / HTTP/1.1\r\nHost: h\r\nX-Pad: " + (b"A" * (buf_n + 1)) + b"\r\n\r\n"
if len(req) <= buf_n:
    sys.stderr.write("FAIL buffer-full setup %d\n" % len(req))
    raise SystemExit(1)
sock = socket.create_connection(("127.0.0.1", port), 5)
sock.settimeout(20)
try:
    sock.sendall(req)
except (BrokenPipeError, ConnectionResetError, OSError):
    pass
data = b""
try:
    while b"\r\n\r\n" not in data and len(data) < 4096:
        chunk = sock.recv(1024)
        if not chunk:
            break
        data += chunk
except (ConnectionResetError, socket.timeout, OSError):
    pass
# closed is true only when the peer closed: an empty read (EOF) or a
# reset. A timeout means the socket stayed open.
closed = False
try:
    sock.settimeout(5)
    while len(data) < 8192:
        extra = sock.recv(1024)
        if extra == b"":
            closed = True
            break
        data += extra
except socket.timeout:
    pass
except ConnectionResetError:
    closed = True
try:
    sock.close()
except OSError:
    pass
if not data.startswith(b"HTTP/1.1 431"):
    sys.stderr.write("FAIL buffer-full got %r\n" % data[:300])
    raise SystemExit(1)
if b"connection: close" not in data.lower():
    sys.stderr.write("FAIL buffer-full missing Connection: close\n")
    raise SystemExit(1)
if not closed:
    sys.stderr.write("FAIL buffer-full socket stayed open\n")
    raise SystemExit(1)
print("PASS buffer-full")

sock = socket.create_connection(("127.0.0.1", port), 5)
sock.sendall(b"GET / HTTP/1.1\r\nHost: h\r\n\r\n")
sock.settimeout(5)
data = b""
while b"hello" not in data and len(data) < 4096:
    chunk = sock.recv(1024)
    if not chunk:
        break
    data += chunk
sock.close()
if not data.startswith(b"HTTP/1.1 200"):
    sys.stderr.write("FAIL after-buffer-full got %r\n" % data[:200])
    raise SystemExit(1)
print("PASS after-buffer-full")
PY

python3 - "$PORT" << 'PY'
import re
import socket
import sys

port = int(sys.argv[1])
src = open("glue/httpd.c", encoding="utf-8").read()
n_conn = int(re.search(r"#define N_CONN (\d+)", src).group(1))
req = b"GET / HTTP/1.1\r\nHost: h\r\n\r\n"

def read_until(sock, needle, limit):
    data = b""
    sock.settimeout(5)
    while needle not in data and len(data) < limit:
        chunk = sock.recv(1024)
        if not chunk:
            break
        data += chunk
    return data

socks = []
try:
    for i in range(n_conn):
        sock = socket.create_connection(("127.0.0.1", port), 5)
        socks.append(sock)
        sock.sendall(req)
    bodies = []
    for sock in socks:
        bodies.append(read_until(sock, b"hello", 4096))
    for i, data in enumerate(bodies):
        if not data.startswith(b"HTTP/1.1 200") or b"hello" not in data:
            sys.stderr.write("FAIL conn %d got %r\n" % (i, data[:200]))
            raise SystemExit(1)
    print("PASS %d keep-alive" % n_conn)

    try:
        extra = socket.create_connection(("127.0.0.1", port), 5)
    except (ConnectionRefusedError, ConnectionResetError, OSError):
        extra = None
    if extra is not None:
        try:
            extra.sendall(req)
            extra.settimeout(3)
            data = b""
            while len(data) < 512:
                chunk = extra.recv(256)
                if not chunk:
                    break
                data += chunk
                if b"HTTP/" in data:
                    break
            if data.startswith(b"HTTP/"):
                sys.stderr.write("FAIL extra conn served %r\n" % data[:200])
                raise SystemExit(1)
            if data != b"":
                sys.stderr.write("FAIL extra conn data %r\n" % data[:200])
                raise SystemExit(1)
        except socket.timeout:
            sys.stderr.write("FAIL extra conn hung\n")
            raise SystemExit(1)
        except (ConnectionResetError, BrokenPipeError, OSError):
            pass
        finally:
            try:
                extra.close()
            except OSError:
                pass
    print("PASS %d+1 aborted" % n_conn)
finally:
    for sock in socks:
        try:
            sock.close()
        except OSError:
            pass

sock = socket.create_connection(("127.0.0.1", port), 5)
sock.sendall(req)
data = read_until(sock, b"hello", 4096)
sock.close()
if not data.startswith(b"HTTP/1.1 200"):
    sys.stderr.write("FAIL after-full got %r\n" % data[:200])
    raise SystemExit(1)
print("PASS after slots free")
PY

python3 - "$PORT" << 'PY'
import socket
import sys

port = int(sys.argv[1])
GET = b"GET / HTTP/1.1\r\nHost: h\r\n\r\n"


def fail(msg):
    sys.stderr.write("FAIL " + msg + "\n")
    raise SystemExit(1)


def conn():
    sock = socket.create_connection(("127.0.0.1", port), 5)
    sock.settimeout(5)
    return sock


def read_quiet(sock, want, label):
    """Read until the response count reaches want, or the peer is quiet."""
    data = b""
    closed = False
    while data.count(b"HTTP/1.1 ") < want and len(data) < 8192:
        try:
            chunk = sock.recv(4096)
        except socket.timeout:
            break
        if not chunk:
            closed = True
            break
        data += chunk
    return data, closed


def read_to_close(sock):
    """Read until the peer closes. closed is true only for an empty read
    (EOF) or a reset; a timeout means the socket stayed open."""
    data = b""
    closed = False
    while len(data) < 8192:
        try:
            chunk = sock.recv(4096)
        except socket.timeout:
            break
        except ConnectionResetError:
            closed = True
            break
        if not chunk:
            closed = True
            break
        data += chunk
    return data, closed


def statuses(data):
    return [int(part[:3]) for part in data.split(b"HTTP/1.1 ")[1:]]


def expect_req(method, cl, expect):
    return (
        b"%s / HTTP/1.1\r\nHost: h\r\nContent-Length: %d\r\nExpect: %s\r\n\r\n"
        % (method, cl, expect)
    )


def fresh_200(label):
    sock = conn()
    sock.sendall(GET)
    data, _ = read_quiet(sock, 1, label)
    sock.close()
    if statuses(data) != [200]:
        fail("%s fresh connection got %r" % (label, data[:200]))


# (a) POST, Expect: 100-continue, body sent after the interim.
# POST is 501 in this image, and a 5xx closes, so the connection
# does not stay open. The server must still accept a new one.
sock = conn()
sock.sendall(expect_req(b"POST", 5, b"100-continue"))
data, closed = read_quiet(sock, 2, "expect-split")
want_100 = b"HTTP/1.1 100 Continue\r\nDate: Thu, 01 Jan 1970 00:00:00 GMT\r\n\r\n"
if data != want_100:
    fail("expect-split interim got %r" % data[:300])
print("PASS expect-split 100")
sock.sendall(b"hello")
data, closed = read_to_close(sock)
sock.close()
if statuses(data) != [501] or b"connection: close" not in data.lower() or not closed:
    fail("expect-split final got %r closed=%r" % (data[:300], closed))
print("PASS expect-split 501 close")
fresh_200("after-expect-split")

# Same split flow on a method this image serves, so the final
# response keeps the connection and a later request on it works.
sock = conn()
sock.sendall(expect_req(b"GET", 3, b"100-continue"))
data, _ = read_quiet(sock, 2, "expect-split-get")
if data != want_100:
    fail("expect-split-get interim got %r" % data[:300])
sock.sendall(b"abc" + GET)
data, closed = read_quiet(sock, 2, "expect-split-get")
if statuses(data) != [200, 200] or closed:
    fail("expect-split-get final got %r closed=%r" % (data[:400], closed))
print("PASS expect-split-get 100 then 200 and pipelined 200")

# (b) GET, Expect: 100-continue, body and a pipelined GET already
# sent with the headers. No interim is owed. The wrote of the first
# response must not hide the buffered tail.
sock.sendall(expect_req(b"GET", 3, b"100-continue") + b"abc" + GET)
data, closed = read_quiet(sock, 2, "expect-together")
sock.close()
if statuses(data) != [200, 200] or closed:
    fail("expect-together got %r closed=%r" % (data[:400], closed))
print("PASS expect-together 200 and pipelined 200")

# (b) POST variant: the body is with the headers. 501 closes.
sock = conn()
sock.sendall(expect_req(b"POST", 5, b"100-continue") + b"hello")
data, closed = read_to_close(sock)
sock.close()
if statuses(data) != [501] or b"connection: close" not in data.lower() or not closed:
    fail("expect-together-post got %r closed=%r" % (data[:300], closed))
print("PASS expect-together-post 501 close")

# (c) An unsupported Expect value is 417 and closes. The pipelined
# GET after it is not answered.
sock = conn()
sock.sendall(b"GET / HTTP/1.1\r\nHost: h\r\nExpect: foo\r\n\r\n" + GET)
data, closed = read_to_close(sock)
sock.close()
if statuses(data) != [417] or b"connection: close" not in data.lower() or not closed:
    fail("expect-417 got %r closed=%r" % (data[:300], closed))
print("PASS expect 417 close")

# (d) Keep-alive recovery on a new connection.
sock = conn()
sock.sendall(GET + GET)
data, closed = read_quiet(sock, 2, "after-expect")
sock.close()
if statuses(data) != [200, 200] or b"connection: keep-alive" not in data.lower():
    fail("after-expect keep-alive got %r" % data[:400])
print("PASS after-expect keep-alive")
PY

# Book-rendered HTTP/1.1 responses (core/render.s) and absolute-form
# request targets (muro-http 0.3.3+).
python3 - "$PORT" << 'PY'
import re
import socket
import sys

port = int(sys.argv[1])
DATE = b"Thu, 01 Jan 1970 00:00:00 GMT"
limits = open("core/muro_limits.h", encoding="utf-8").read()
header = int(re.search(r"#define MURO_HEADER_LIMIT (\d+)", limits).group(1))
body_limit = int(re.search(r"#define MURO_BODY_LIMIT (\d+)", limits).group(1))


def fail(msg):
    sys.stderr.write("FAIL " + msg + "\n")
    raise SystemExit(1)


def exchange_close(req):
    sock = socket.create_connection(("127.0.0.1", port), 5)
    sock.sendall(req)
    sock.settimeout(5)
    data = b""
    closed = False
    while len(data) < 8192:
        try:
            chunk = sock.recv(2048)
        except socket.timeout:
            break
        except ConnectionResetError:
            closed = True
            break
        if not chunk:
            closed = True
            break
        data += chunk
    sock.close()
    return data, closed


def exchange_one(req):
    sock = socket.create_connection(("127.0.0.1", port), 5)
    sock.sendall(req)
    sock.settimeout(5)
    data = b""
    while len(data) < 8192:
        chunk = sock.recv(2048)
        if not chunk:
            break
        data += chunk
        mark = data.find(b"\r\n\r\n")
        if mark < 0:
            continue
        head = data[:mark].decode("latin1")
        cl = 0
        for line in head.split("\r\n")[1:]:
            if line.lower().startswith("content-length:"):
                cl = int(line.split(":", 1)[1].strip())
        if len(data) >= mark + 4 + cl:
            break
    sock.close()
    return data


want_200_keep = (
    b"HTTP/1.1 200 OK\r\nDate: " + DATE + b"\r\n"
    b"Connection: keep-alive\r\nContent-Length: 5\r\n\r\nhello"
)
want_200_close = (
    b"HTTP/1.1 200 OK\r\nDate: " + DATE + b"\r\n"
    b"Connection: close\r\nContent-Length: 5\r\n\r\nhello"
)
want_404 = (
    b"HTTP/1.1 404 Not Found\r\nDate: " + DATE + b"\r\n"
    b"Connection: close\r\nContent-Length: 0\r\n\r\n"
)
want_400 = (
    b"HTTP/1.1 400 Bad Request\r\nDate: " + DATE + b"\r\n"
    b"Connection: close\r\nContent-Length: 9\r\n"
    b"Content-Type: text/plain; charset=utf-8\r\n\r\nmalformed"
)
want_413 = (
    b"HTTP/1.1 413 Content Too Large\r\nDate: " + DATE + b"\r\n"
    b"Connection: close\r\nContent-Length: 9\r\n"
    b"Content-Type: text/plain; charset=utf-8\r\n\r\ntoo large"
)
want_414 = (
    b"HTTP/1.1 414 URI Too Long\r\nDate: " + DATE + b"\r\n"
    b"Connection: close\r\nContent-Length: 12\r\n"
    b"Content-Type: text/plain; charset=utf-8\r\n\r\nuri too long"
)
want_417 = (
    b"HTTP/1.1 417 Expectation Failed\r\nDate: " + DATE + b"\r\n"
    b"Connection: close\r\nContent-Length: 11\r\n"
    b"Content-Type: text/plain; charset=utf-8\r\n\r\nexpectation"
)
want_431 = (
    b"HTTP/1.1 431 Request Header Fields Too Large\r\nDate: " + DATE + b"\r\n"
    b"Connection: close\r\nContent-Length: 13\r\n"
    b"Content-Type: text/plain; charset=utf-8\r\n\r\nheader fields"
)
want_501 = (
    b"HTTP/1.1 501 Not Implemented\r\nDate: " + DATE + b"\r\n"
    b"Connection: close\r\nContent-Length: 13\r\n"
    b"Content-Type: text/plain; charset=utf-8\r\n\r\nunimplemented"
)

got = exchange_one(b"GET / HTTP/1.1\r\nHost: h\r\n\r\n")
if got != want_200_keep:
    fail("render 200 keep got %r" % got)
print("PASS render 200 keep-alive")

got, closed = exchange_close(b"GET / HTTP/1.1\r\nHost: h\r\nConnection: close\r\n\r\n")
if got != want_200_close or not closed:
    fail("render 200 close got %r closed=%s" % (got, closed))
print("PASS render 200 close")

got, closed = exchange_close(b"GET /missing HTTP/1.1\r\nHost: h\r\n\r\n")
if got != want_404 or not closed:
    fail("render 404 got %r closed=%s" % (got, closed))
print("PASS render 404")

got, closed = exchange_close(b"GET/bad HTTP/1.1\r\n\r\n")
if got != want_400 or not closed:
    fail("render 400 got %r closed=%s" % (got, closed))
print("PASS render 400")

got, closed = exchange_close(
    ("GET / HTTP/1.1\r\nHost: h\r\nContent-Length: %d\r\n\r\n" % (body_limit + 1)).encode()
)
if got != want_413 or not closed:
    fail("render 413 got %r closed=%s" % (got, closed))
print("PASS render 413")

got, closed = exchange_close(b"GET / " + b"A" * (header - 5))
if got != want_414 or not closed:
    fail("render 414 got %r closed=%s" % (got, closed))
print("PASS render 414")

got, closed = exchange_close(b"GET / HTTP/1.1\r\nHost: h\r\nExpect: unknown\r\n\r\n")
if got != want_417 or not closed:
    fail("render 417 got %r closed=%s" % (got, closed))
print("PASS render 417")

prefix = b"GET / HTTP/1.1\r\nHost: h\r\nX-Pad: "
got, closed = exchange_close(prefix + b"B" * (header + 1 - len(prefix)))
if got != want_431 or not closed:
    fail("render 431 got %r closed=%s" % (got, closed))
print("PASS render 431")

got, closed = exchange_close(b"POST / HTTP/1.1\r\nHost: h\r\n\r\n")
if got != want_501 or not closed:
    fail("render 501 got %r closed=%s" % (got, closed))
print("PASS render 501")

# Absolute-form request targets from muro-http 0.3.3+.
got = exchange_one(b"GET http://h/ HTTP/1.1\r\nHost: h\r\n\r\n")
if got != want_200_keep:
    fail("abs-form root got %r" % got)
print("PASS abs-form root 200")

got = exchange_one(b"GET http://h HTTP/1.1\r\nHost: h\r\n\r\n")
if got != want_200_keep:
    fail("abs-form empty path got %r" % got)
print("PASS abs-form empty path 200")

got = exchange_one(b"GET http://h/ HTTP/1.1\r\nHost: \r\n\r\n")
if got != want_200_keep:
    fail("abs-form empty host got %r" % got)
print("PASS abs-form empty host 200")

got, closed = exchange_close(b"GET http://h/missing HTTP/1.1\r\nHost: h\r\n\r\n")
if got != want_404 or not closed:
    fail("abs-form missing got %r closed=%s" % (got, closed))
print("PASS abs-form missing 404")

got, closed = exchange_close(b"GET http://u@h/ HTTP/1.1\r\nHost: h\r\n\r\n")
if got != want_400 or not closed:
    fail("abs-form userinfo got %r closed=%s" % (got, closed))
print("PASS abs-form userinfo 400")
PY

# RFC 6455 on /ws. The client is raw sockets. MURO_WS_MAX_MESSAGE is
# read from the header the image was built with.
python3 - "$PORT" << 'PY'
import re
import socket
import sys
import time

port = int(sys.argv[1])
limits = open("core/muro_limits.h", encoding="utf-8").read()
cap = int(re.search(r"#define MURO_WS_MAX_MESSAGE (\d+)", limits).group(1))
ACCEPT = b"s3pPLMBiTxaQ9kYGzzhZRbK+xOo="
KEY = b"dGhlIHNhbXBsZSBub25jZQ=="


def fail(msg):
    sys.stderr.write("FAIL " + msg + "\n")
    raise SystemExit(1)


def frame(op, payload, fin=1, mask=True, rsv=0):
    payload = bytes(payload)
    n = len(payload)
    head = bytearray()
    head.append(((fin & 1) << 7) | ((rsv & 7) << 4) | (op & 0x0F))
    maskbit = 0x80 if mask else 0
    if n < 126:
        head.append(maskbit | n)
    elif n < 65536:
        head.append(maskbit | 126)
        head.append((n >> 8) & 0xFF)
        head.append(n & 0xFF)
    else:
        head.append(maskbit | 127)
        for shift in (56, 48, 40, 32, 24, 16, 8, 0):
            head.append((n >> shift) & 0xFF)
    if mask:
        key = b"\x11\x22\x33\x44"
        head += key
        payload = bytes(b ^ key[i & 3] for i, b in enumerate(payload))
    return bytes(head) + payload


def connect():
    return socket.create_connection(("127.0.0.1", port), 5)


def http_exchange(raw, wait_close):
    sock = connect()
    sock.sendall(raw)
    sock.settimeout(3 if wait_close else 5)
    data = b""
    closed = False
    try:
        while True:
            chunk = sock.recv(1024)
            if not chunk:
                closed = True
                break
            data += chunk
            if not wait_close and b"\r\n\r\n" in data:
                head, rest = data.split(b"\r\n\r\n", 1)
                cl = 0
                for line in head.split(b"\r\n")[1:]:
                    if line.lower().startswith(b"content-length:"):
                        cl = int(line.split(b":", 1)[1].strip())
                while len(rest) < cl:
                    more = sock.recv(1024)
                    if not more:
                        closed = True
                        break
                    rest += more
                data = head + b"\r\n\r\n" + rest
                break
    except socket.timeout:
        pass
    except ConnectionResetError:
        closed = True
    try:
        sock.close()
    except OSError:
        pass
    return data, closed


def headers(data):
    head = data.split(b"\r\n\r\n", 1)[0]
    lines = head.split(b"\r\n")
    found = {}
    for line in lines[1:]:
        if b":" not in line:
            continue
        name, value = line.split(b":", 1)
        found[name.lower()] = value.strip()
    return lines[0], found


def upgrade_request(key=KEY, version=b"13"):
    lines = [
        b"GET /ws HTTP/1.1",
        b"Host: h",
        b"Upgrade: websocket",
        b"Connection: Upgrade",
    ]
    if key is not None:
        lines.append(b"Sec-WebSocket-Key: " + key)
    if version is not None:
        lines.append(b"Sec-WebSocket-Version: " + version)
    return b"\r\n".join(lines) + b"\r\n\r\n"


class Reader:
    def __init__(self, sock, pre=b""):
        self.sock = sock
        self.buf = pre

    def take(self, n, timeout):
        self.sock.settimeout(timeout)
        while len(self.buf) < n:
            chunk = self.sock.recv(n - len(self.buf) if n > len(self.buf) else 1)
            if not chunk:
                raise EOFError("eof before a whole frame")
            self.buf += chunk
        out = self.buf[:n]
        self.buf = self.buf[n:]
        return out

    def frame(self, timeout=5):
        b0, b1 = self.take(2, timeout)
        fin = b0 >> 7
        op = b0 & 0x0F
        masked = (b1 & 0x80) != 0
        ln = b1 & 0x7F
        if ln == 126:
            ln = int.from_bytes(self.take(2, timeout), "big")
        elif ln == 127:
            ln = int.from_bytes(self.take(8, timeout), "big")
        key = self.take(4, timeout) if masked else b""
        payload = self.take(ln, timeout) if ln else b""
        if masked:
            payload = bytes(b ^ key[i & 3] for i, b in enumerate(payload))
        return fin, op, masked, payload


def open_ws():
    sock = connect()
    sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    sock.sendall(upgrade_request())
    sock.settimeout(5)
    data = b""
    while b"\r\n\r\n" not in data:
        chunk = sock.recv(1024)
        if not chunk:
            fail("upgrade closed early, got %r" % data[:300])
        data += chunk
        if len(data) > 4096:
            fail("upgrade response too long %r" % data[:300])
    head, rest = data.split(b"\r\n\r\n", 1)
    status, hs = headers(head + b"\r\n\r\n")
    return sock, status, hs, rest


def expect_status(raw, code, label, extra=None, wait_close=True):
    data, closed = http_exchange(raw, wait_close)
    status, hs = headers(data)
    if not status.startswith(b"HTTP/1.1 " + str(code).encode()):
        fail("%s got %r" % (label, data[:300]))
    if extra is not None and not extra(hs, data, closed):
        fail("%s headers %r closed=%s" % (label, data[:300], closed))
    print("PASS " + label)
    return data


def tcp_closed(sock, timeout):
    sock.settimeout(timeout)
    try:
        while True:
            chunk = sock.recv(256)
            if not chunk:
                return True
    except socket.timeout:
        return False
    except (ConnectionResetError, OSError):
        return True


def finish_close(sock, label, timeout):
    try:
        sock.sendall(frame(0x8, b"\x03\xe8"))
    except OSError:
        pass
    if not tcp_closed(sock, timeout):
        fail(label + " tcp stayed open")
    try:
        sock.close()
    except OSError:
        pass


def expect_protocol_close(builder, code, label, answer=True, timeout=5):
    sock, status, hs, rest = open_ws()
    try:
        if status != b"HTTP/1.1 101 Switching Protocols":
            fail(label + " upgrade got %r" % status)
        sock.sendall(builder())
        rd = Reader(sock, rest)
        fin, op, masked, payload = rd.frame(timeout=timeout)
        if masked or fin != 1 or op != 0x8 or len(payload) < 2:
            fail("%s close frame fin=%s op=%s masked=%s payload=%r" % (label, fin, op, masked, payload))
        got = (payload[0] << 8) | payload[1]
        if got != code:
            fail("%s close code %d want %d" % (label, got, code))
        if answer:
            finish_close(sock, label, 4)
        else:
            if not tcp_closed(sock, timeout):
                fail(label + " tcp stayed open")
            try:
                sock.close()
            except OSError:
                pass
    except EOFError as exc:
        fail("%s %s" % (label, exc))
    print("PASS " + label)


# /ws with no Upgrade header stays ordinary HTTP.
expect_status(
    b"GET /ws HTTP/1.1\r\nHost: h\r\n\r\n",
    404,
    "ws plain http",
    extra=lambda hs, data, closed: b"content-length" in hs and not data.startswith(b"HTTP/1.1 101"),
    wait_close=False,
)


expect_status(
    upgrade_request(key=None),
    400,
    "ws missing key 400",
    extra=lambda hs, data, closed: hs.get(b"connection", b"").lower() == b"close" and closed,
)
expect_status(
    upgrade_request(version=b"8"),
    426,
    "ws version 426",
    extra=lambda hs, data, closed: hs.get(b"sec-websocket-version") == b"13"
    and hs.get(b"date") == b"Thu, 01 Jan 1970 00:00:00 GMT"
    and hs.get(b"connection", b"").lower() == b"close"
    and closed,
)

sock, status, hs, rest = open_ws()
if status != b"HTTP/1.1 101 Switching Protocols":
    fail("ws handshake got %r" % status)
if hs.get(b"upgrade") != b"websocket" or hs.get(b"connection") != b"Upgrade":
    fail("ws handshake headers %r" % hs)
if hs.get(b"sec-websocket-accept") != ACCEPT:
    fail("ws accept %r" % hs.get(b"sec-websocket-accept"))
print("PASS ws handshake accept")
sock.sendall(frame(0x1, b"hello"))
rd = Reader(sock, rest)
fin, op, masked, payload = rd.frame()
if masked or fin != 1 or op != 0x1 or payload != b"hello":
    fail("ws text echo fin=%s op=%s masked=%s payload=%r" % (fin, op, masked, payload))
print("PASS ws text echo")
try:
    sock.close()
except OSError:
    pass

sock, status, hs, rest = open_ws()
sock.sendall(frame(0x2, b"\x00\x01\xff"))
rd = Reader(sock, rest)
fin, op, masked, payload = rd.frame()
if masked or fin != 1 or op != 0x2 or payload != b"\x00\x01\xff":
    fail("ws binary echo fin=%s op=%s masked=%s payload=%r" % (fin, op, masked, payload))
print("PASS ws binary echo")
try:
    sock.close()
except OSError:
    pass

body = bytes(i % 256 for i in range(300))
sock, status, hs, rest = open_ws()
sock.sendall(frame(0x2, body))
rd = Reader(sock, rest)
fin, op, masked, payload = rd.frame()
if masked or fin != 1 or op != 0x2 or payload != body:
    fail("ws 126-form echo fin=%s op=%s masked=%s len=%d" % (fin, op, masked, len(payload)))
print("PASS ws 126-form echo")
try:
    sock.close()
except OSError:
    pass

sock, status, hs, rest = open_ws()
sock.sendall(frame(0x1, b"one", fin=0) + frame(0x9, b"Z") + frame(0x0, b"two", fin=0) + frame(0x0, b"three"))
rd = Reader(sock, rest)
fin, op, masked, payload = rd.frame()
if masked or fin != 1 or op != 0xA or payload != b"Z":
    fail("ws frag pong fin=%s op=%s masked=%s payload=%r" % (fin, op, masked, payload))
fin, op, masked, payload = rd.frame()
if masked or fin != 1 or op != 0x1 or payload != b"onetwothree":
    fail("ws frag text fin=%s op=%s masked=%s payload=%r" % (fin, op, masked, payload))
print("PASS ws fragmented text with ping")
try:
    sock.close()
except OSError:
    pass

sock, status, hs, rest = open_ws()
sock.sendall(frame(0x9, b"ping"))
rd = Reader(sock, rest)
fin, op, masked, payload = rd.frame()
if masked or fin != 1 or op != 0xA or payload != b"ping":
    fail("ws ping fin=%s op=%s masked=%s payload=%r" % (fin, op, masked, payload))
print("PASS ws ping pong")
try:
    sock.close()
except OSError:
    pass

sock, status, hs, rest = open_ws()
sock.sendall(frame(0xA, b"nope") + frame(0x1, b"hi"))
rd = Reader(sock, rest)
fin, op, masked, payload = rd.frame()
if masked or fin != 1 or op != 0x1 or payload != b"hi":
    fail("ws unsolicited pong fin=%s op=%s masked=%s payload=%r" % (fin, op, masked, payload))
print("PASS ws unsolicited pong")
try:
    sock.close()
except OSError:
    pass

sock, status, hs, rest = open_ws()
sock.sendall(frame(0x8, b"\x03\xe8"))
rd = Reader(sock, rest)
fin, op, masked, payload = rd.frame()
if masked or fin != 1 or op != 0x8 or payload != b"\x03\xe8":
    fail("ws close echo fin=%s op=%s masked=%s payload=%r" % (fin, op, masked, payload))
if not tcp_closed(sock, 4):
    fail("ws close 1000 tcp stayed open")
print("PASS ws close 1000")
try:
    sock.close()
except OSError:
    pass


# Idle: the server sends Close 1001 once the 30 s WebSocket idle budget
# runs out, then closes TCP after the 2 s peer-close wait if the client
# does not answer. The glue samples the clock from the 2 s TCP poll, so
# each deadline can fire up to one poll late, and the guest clock can
# lag wall-clock time, so the reads wait up to 90 s and only lower
# bounds are checked. Bounds apply to the arrival of the Close frame on
# the wire, not to the later TCP EOF. The first case sends nothing. The
# second case sends a text frame 15 s in, which restarts the budget when
# the server receives it. Its echo reaches the client no earlier than
# that restart, so the Close must arrive at least 30 s after the echo,
# and no Close may arrive before the echo. As a stronger check against
# guest clock lag, the second case also compares with the first: with
# the restart, the Close follows the echo by about as long as the idle
# Close of the first case follows its upgrade. Without the restart, it
# follows the echo about 15 s sooner. The Close must follow the echo by
# at least the first case's delay minus 5 s.
IDLE_CLOSE = b"\x88\x02\x03\xe9"


class WireLog:
    """Collect server bytes with the arrival time of each chunk."""

    def __init__(self, sock, pending):
        self.sock = sock
        self.data = pending
        now = time.monotonic()
        self.chunks = [(now, pending)] if pending else []
        self.end = None
        self.reason = None

    def pump(self, until):
        """Read until the TCP end or the monotonic time `until`."""
        while self.reason is None:
            left = until - time.monotonic()
            if left <= 0:
                return
            self.sock.settimeout(left)
            try:
                chunk = self.sock.recv(256)
            except socket.timeout:
                return
            except ConnectionResetError:
                self.reason = "reset"
                self.end = time.monotonic()
                return
            if not chunk:
                self.reason = "eof"
                self.end = time.monotonic()
                return
            self.chunks.append((time.monotonic(), chunk))
            self.data += chunk

    def arrival(self, offset):
        """Arrival time of the byte at `offset`, or None if not received."""
        pos = 0
        for at, chunk in self.chunks:
            pos += len(chunk)
            if offset < pos:
                return at
        return None


def check_idle_tail(log, offset, label):
    """The bytes from `offset` are one Close 1001, then a clean TCP EOF."""
    if log.reason != "eof":
        fail("%s tcp end is %s, got %r" % (label, log.reason or "timeout", log.data[:64]))
    if log.data[offset:] != IDLE_CLOSE:
        fail("%s want one unmasked Close 1001 frame, got %r" % (label, log.data[offset:][:64]))
    if log.end < log.arrival(offset):
        fail("%s tcp eof before the Close frame" % label)


sock, status, hs, rest = open_ws()
if status != b"HTTP/1.1 101 Switching Protocols":
    fail("ws idle 1001 upgrade got %r" % status)
upgraded = time.monotonic()
idle = WireLog(sock, rest)
idle.pump(upgraded + 90)
check_idle_tail(idle, 0, "ws idle 1001")
idle_delay = idle.arrival(0) - upgraded
if idle_delay < 30:
    fail("ws idle 1001 Close frame arrived after %.1f s, before the 30 s idle budget" % idle_delay)
print("PASS ws idle 1001")
try:
    sock.close()
except OSError:
    pass

sock, status, hs, rest = open_ws()
if status != b"HTTP/1.1 101 Switching Protocols":
    fail("ws idle restart upgrade got %r" % status)
log = WireLog(sock, rest)
log.pump(time.monotonic() + 15)
if log.data or log.reason is not None:
    fail("ws idle restart server sent %r (%s) before the text frame" % (log.data[:64], log.reason))
sock.sendall(frame(0x1, b"alive"))
echo = frame(0x1, b"alive", mask=False)
deadline = time.monotonic() + 10
while len(log.data) < len(echo) and log.reason is None and time.monotonic() < deadline:
    log.pump(deadline)
if not log.data.startswith(echo):
    fail("ws idle restart echo got %r" % log.data[:64])
echoed = log.arrival(len(echo) - 1)
if log.data != echo or log.reason is not None:
    fail("ws idle restart got %r (%s) with the echo, before the idle budget" % (log.data[:64], log.reason))
log.pump(echoed + 90)
check_idle_tail(log, len(echo), "ws idle restart")
after_echo = log.arrival(len(echo)) - echoed
if after_echo < 30:
    fail("ws idle restart Close frame arrived %.1f s after the echo, before the 30 s idle budget" % after_echo)
if after_echo < idle_delay - 5:
    fail(
        "ws idle restart Close frame arrived %.1f s after the echo, the idle Close came %.1f s after its upgrade, the text frame did not restart the idle budget"
        % (after_echo, idle_delay)
    )
print("PASS ws idle restart 1001")
try:
    sock.close()
except OSError:
    pass

expect_protocol_close(lambda: frame(0x1, b"hi", mask=False), 1002, "ws unmasked 1002")
expect_protocol_close(lambda: frame(0x1, b"hi", rsv=1), 1002, "ws rsv 1002")
expect_protocol_close(lambda: frame(0x3, b"hi"), 1002, "ws reserved opcode 1002")
expect_protocol_close(lambda: frame(0x9, b"Z", fin=0), 1002, "ws fragmented ping 1002")
expect_protocol_close(lambda: frame(0x9, b"x" * 126), 1002, "ws control 126 1002")


def oversize_header():
    # 126-form, masked, length cap+1. Header only: the payload is not
    # buffered, and a following Close would be counted as that payload.
    n = cap + 1
    return bytes([0x81, 0xFE, (n >> 8) & 0xFF, n & 0xFF, 0x11, 0x22, 0x33, 0x44])


expect_protocol_close(oversize_header, 1009, "ws oversize 1009", answer=False, timeout=8)
expect_protocol_close(lambda: frame(0x0, b"x"), 1002, "ws continuation 1002")
expect_protocol_close(lambda: frame(0x1, b"\xff"), 1007, "ws bad utf-8 1007")
expect_protocol_close(lambda: frame(0x8, b"\x03\xed"), 1002, "ws bad close code 1002")
expect_protocol_close(lambda: frame(0x8, b"\x00"), 1002, "ws one-byte close 1002")

expect_protocol_close(lambda: frame(0x8, b"\x03\xe8\xff"), 1007, "ws close bad reason 1007")
# One write. The first fragment is buffered, then the continuation
# header is over the cap. The continuation payload is already in that
# write, so this does not show that the header alone is enough.
expect_protocol_close(
    lambda: frame(0x1, b"x" * 1500, fin=0) + frame(0x0, b"y" * 1000),
    1009,
    "ws message over cap 1009",
)
expect_protocol_close(
    lambda: frame(0x2, b"z" * (cap + 1)),
    1009,
    "ws oversize payload skipped 1009",
)


def echo_check(send, want_op, want, label):
    sock, status, hs, rest = open_ws()
    if status != b"HTTP/1.1 101 Switching Protocols":
        fail(label + " upgrade got %r" % status)
    sock.sendall(send)
    rd = Reader(sock, rest)
    try:
        fin, op, masked, payload = rd.frame(timeout=8)
    except EOFError as exc:
        fail("%s %s" % (label, exc))
    if masked or fin != 1 or op != want_op or payload != want:
        fail("%s fin=%s op=%s masked=%s len=%d" % (label, fin, op, masked, len(payload)))
    print("PASS " + label)
    try:
        sock.close()
    except OSError:
        pass


full = bytes((i * 7) % 256 for i in range(cap))
echo_check(frame(0x2, full), 0x2, full, "ws cap-size echo")
echo_check(
    frame(0x2, full[:1024], fin=0) + frame(0x0, full[1024:]),
    0x2,
    full,
    "ws cap-size fragmented echo",
)

# A frame in the same segment as the upgrade request is the first
# WebSocket input.
sock = connect()
sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
sock.sendall(upgrade_request() + frame(0x1, b"early"))
sock.settimeout(5)
data = b""
while b"\r\n\r\n" not in data:
    chunk = sock.recv(1024)
    if not chunk:
        fail("ws early frame closed, got %r" % data[:300])
    data += chunk
head, rest = data.split(b"\r\n\r\n", 1)
if not head.startswith(b"HTTP/1.1 101"):
    fail("ws early frame upgrade got %r" % head[:200])
rd = Reader(sock, rest)
fin, op, masked, payload = rd.frame()
if masked or fin != 1 or op != 0x1 or payload != b"early":
    fail("ws early frame fin=%s op=%s masked=%s payload=%r" % (fin, op, masked, payload))
print("PASS ws frame with the upgrade")
try:
    sock.close()
except OSError:
    pass

# UTF-8 across fragments. U+00E9 is C3 A9.
split_text = frame(0x1, b"\xc3", fin=0) + frame(0x0, b"\xa9")
echo_check(split_text, 0x1, b"\xc3\xa9", "ws utf-8 split across fragments")
expect_protocol_close(
    lambda: frame(0x1, b"\xc3", fin=0) + frame(0x0, b"A"),
    1007,
    "ws utf-8 bad continuation across fragments 1007",
)

sock, status, hs, rest = open_ws()
for i, byte in enumerate(split_text):
    sock.sendall(bytes([byte]))
    time.sleep(0.02)
rd = Reader(sock, rest)
fin, op, masked, payload = rd.frame(timeout=5)
if masked or fin != 1 or op != 0x1 or payload != b"\xc3\xa9":
    fail("ws utf-8 byte-wise fin=%s op=%s masked=%s payload=%r" % (fin, op, masked, payload))
print("PASS ws utf-8 split across fragments and TCP writes")
try:
    sock.close()
except OSError:
    pass


def quiet_for(sock, label, pause):
    sock.settimeout(pause)
    try:
        early = sock.recv(64)
    except socket.timeout:
        return
    fail(label + " server sent %r before the continuation" % early[:40])


def read_close(rd, code, label, timeout):
    fin, op, masked, payload = rd.frame(timeout=timeout)
    if masked or fin != 1 or op != 0x8 or len(payload) < 2:
        fail("%s close frame fin=%s op=%s masked=%s payload=%r" % (label, fin, op, masked, payload))
    got = (payload[0] << 8) | payload[1]
    if got != code:
        fail("%s close code %d want %d" % (label, got, code))


def raw_head(op, form, n, fin=1):
    # A masked frame header with a chosen length form, whatever n is.
    out = bytearray([((fin & 1) << 7) | (op & 0x0F)])
    if form == 7:
        out.append(0x80 | n)
    elif form == 16:
        out += bytes([0x80 | 126, (n >> 8) & 0xFF, n & 0xFF])
    else:
        out.append(0x80 | 127)
        out += n.to_bytes(8, "big")
    return bytes(out) + b"\x11\x22\x33\x44"


# The open fragment is buffered before the continuation is written.
# The whole continuation is in the second write. Peer Close, then TCP close.
label = "ws continuation over cap on a later write 1009"
sock, status, hs, rest = open_ws()
try:
    if status != b"HTTP/1.1 101 Switching Protocols":
        fail(label + " upgrade got %r" % status)
    if rest:
        fail(label + " bytes before the frames %r" % rest[:40])
    sock.sendall(frame(0x1, b"x" * 1500, fin=0))
    quiet_for(sock, label, 0.4)
    sock.sendall(frame(0x0, b"y" * 1000))
    read_close(Reader(sock, b""), 1009, label, 5)
    finish_close(sock, label, 4)
except EOFError as exc:
    fail("%s %s" % (label, exc))
print("PASS " + label)

# The continuation header is enough. Close 1009 arrives before any
# continuation payload byte. The payload then arrives in two writes
# and is skipped, and the peer Close ends TCP.
label = "ws continuation header over cap before payload 1009"
sock, status, hs, rest = open_ws()
try:
    if status != b"HTTP/1.1 101 Switching Protocols":
        fail(label + " upgrade got %r" % status)
    if rest:
        fail(label + " bytes before the frames %r" % rest[:40])
    sock.sendall(frame(0x1, b"x" * 1500, fin=0))
    quiet_for(sock, label, 0.4)
    sock.sendall(raw_head(0x0, 16, 600))
    read_close(Reader(sock, b""), 1009, label, 4)
    sock.sendall(b"z" * 200)
    time.sleep(0.05)
    sock.sendall(b"z" * 400)
    finish_close(sock, label, 4)
except EOFError as exc:
    fail("%s %s" % (label, exc))
print("PASS " + label)

# 1024 + 1024 is the echoed cap. A full first fragment plus one byte is 2049.
expect_protocol_close(
    lambda: frame(0x2, bytes((i * 3) % 256 for i in range(cap)), fin=0) + frame(0x0, b"y"),
    1009,
    "ws continuation one past cap 1009",
)
expect_protocol_close(
    lambda: frame(0x2, b"x" * 1500, fin=0) + frame(0x0, b"y" * 600),
    1009,
    "ws binary continuation over cap 1009",
)
expect_protocol_close(
    lambda: frame(0x1, b"a" * 800, fin=0) + frame(0x0, b"b" * 800, fin=0) + frame(0x0, b"c" * 500),
    1009,
    "ws three fragments over cap 1009",
)


# Length forms. A 64-bit length is minimal only from 65536, which is
# over the cap here, so it is refused with 1009 from the header.
expect_protocol_close(
    lambda: raw_head(0x2, 64, 65536),
    1009,
    "ws 64-bit length 1009",
    answer=False,
    timeout=8,
)
expect_protocol_close(lambda: raw_head(0x2, 16, 10) + b"x" * 10, 1002, "ws non-minimal 16-bit length 1002")
expect_protocol_close(lambda: raw_head(0x2, 64, 300) + b"x" * 300, 1002, "ws non-minimal 64-bit length 1002")
# The length is not a count the image can skip, so it cannot find the
# peer Close and closes TCP after the 2 s wait, which a poll can delay.
expect_protocol_close(
    lambda: raw_head(0x2, 64, 1 << 63),
    1002,
    "ws 64-bit length with the top bit 1002",
    answer=False,
    timeout=8,
)
for reserved in (0xB, 0xC, 0xD, 0xE, 0xF):
    expect_protocol_close(lambda reserved=reserved: frame(reserved, b""), 1002, "ws reserved control opcode %X 1002" % reserved)
for reserved in (0x4, 0x5, 0x6, 0x7):
    expect_protocol_close(lambda reserved=reserved: frame(reserved, b"hi"), 1002, "ws reserved data opcode %X 1002" % reserved)


sock = connect()
sock.sendall(b"GET / HTTP/1.1\r\nHost: h\r\n\r\n")
sock.settimeout(5)
data = b""
while b"hello" not in data:
    chunk = sock.recv(1024)
    if not chunk:
        break
    data += chunk
sock.close()
if not data.startswith(b"HTTP/1.1 200") or b"hello" not in data:
    fail("ws recovery 200 got %r" % data[:200])
print("PASS ws recovery 200")

sock, status, hs, rest = open_ws()
if hs.get(b"sec-websocket-accept") != ACCEPT:
    fail("ws recovery upgrade accept %r" % hs.get(b"sec-websocket-accept"))
sock.sendall(frame(0x1, b"ok"))
rd = Reader(sock, rest)
fin, op, masked, payload = rd.frame()
if masked or op != 0x1 or payload != b"ok":
    fail("ws recovery echo %r" % payload)
print("PASS ws recovery upgrade")
try:
    sock.close()
except OSError:
    pass

sock, status, hs, rest = open_ws()
raw = frame(0x1, b"hi")
for i, byte in enumerate(raw):
    sock.sendall(bytes([byte]))
    if i + 1 != len(raw):
        time.sleep(0.02)
rd = Reader(sock, rest)
fin, op, masked, payload = rd.frame(timeout=5)
if masked or fin != 1 or op != 0x1 or payload != b"hi":
    fail("ws split frame fin=%s op=%s masked=%s payload=%r" % (fin, op, masked, payload))
print("PASS ws split frame")
try:
    sock.close()
except OSError:
    pass

# Regression tests from Autobahn|Testsuite findings (must finish well before
# the 2 s TCP poll / close-wait timer).
sock, status, hs, rest = open_ws()
msg125 = b"*" * 125
t0 = time.monotonic()
sock.sendall(frame(0x1, msg125))
rd = Reader(sock, rest)
fin, op, masked, payload = rd.frame(timeout=0.8)
dt = time.monotonic() - t0
if masked or fin != 1 or op != 0x1 or payload != msg125 or dt > 0.8:
    fail("ws prompt 125-byte echo dt=%.2f len=%d" % (dt, len(payload)))
print("PASS ws prompt 125-byte echo")
try:
    sock.close()
except OSError:
    pass

# Bad RSV frame sent byte-by-byte (header arrives across chunks smaller than
# hlen), followed by peer Close 1000: remember_skip must skip the exact
# remaining frame bytes so peer Close ends TCP promptly.
sock, status, hs, rest = open_ws()
bad_rsv = frame(0x1, b"Hello, world!", rsv=4)
for b in bad_rsv:
    sock.sendall(bytes([b]))
    time.sleep(0.005)
rd = Reader(sock, rest)
read_close(rd, 1002, "ws octet-chopped rsv 1002", 1.0)
t0 = time.monotonic()
sock.sendall(frame(0x8, b"\x03\xe8"))
if not tcp_closed(sock, 0.8):
    fail("ws octet-chopped rsv 1002 tcp stayed open after %.2f s" % (time.monotonic() - t0))
print("PASS ws octet-chopped rsv 1002")
try:
    sock.close()
except OSError:
    pass

# Invalid peer Close frames close TCP immediately after replying, without
# waiting for a second peer Close.
for label, raw_close, want_code in (
    ("ws bad close code 0 prompt close", frame(0x8, b"\x00\x00"), 1002),
    ("ws oversize close 126 prompt close", frame(0x8, b"\x03\xe8" + b"x" * 124), 1002),
):
    sock, status, hs, rest = open_ws()
    sock.sendall(raw_close)
    rd = Reader(sock, rest)
    read_close(rd, want_code, label, 0.8)
    if not tcp_closed(sock, 0.8):
        fail(label + " tcp stayed open")
    print("PASS " + label)
    try:
        sock.close()
    except OSError:
        pass
PY

sleep 0.3
sh scripts/size-report.sh --check-readme "$root/README.md" build/http.elf build/http.map build/uart.log
echo "PASS http"
