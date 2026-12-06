#!/bin/sh
# Boot the image. PORT is the host side of hostfwd (default 18080).
# The guest listens on port 80. Serial goes to stdout.

set -eu
root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
PORT=${PORT:-18080}
exec qemu-system-arm \
  -machine mps2-an385 \
  -nographic \
  -monitor none \
  -kernel "$root/build/http.elf" \
  -nic user,mac=52:54:00:12:34:56,hostfwd=tcp:127.0.0.1:"$PORT"-:80
