#!/bin/sh
# Boot QEMU, check 200 / 404 / 400 / 413 / 414 / 417 / 431 / 501 / 100 Continue / keep-alive, then stop that QEMU.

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
sock = socket.create_connection(("127.0.0.1", port), 5)
sock.sendall(req)
data, closed = read_closed(sock)
if not data.startswith(b"HTTP/1.1 414"):
    sys.stderr.write("FAIL oversize got %r\n" % data[:300])
    raise SystemExit(1)
if b"connection: close" not in data.lower():
    sys.stderr.write("FAIL oversize missing Connection: close\n")
    raise SystemExit(1)
if not closed:
    sys.stderr.write("FAIL oversize socket stayed open\n")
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
if data != b"HTTP/1.1 100 Continue\r\n\r\n":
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
if data != b"HTTP/1.1 100 Continue\r\n\r\n":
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

sleep 0.3
sh scripts/size-report.sh --check-readme "$root/README.md" build/http.elf build/http.map build/uart.log
echo "PASS http"
