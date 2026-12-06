#!/bin/sh
# Copy the muro-http books into a temp directory, emit Cortex-M assembly, and
# install it under core/. A temp path in a generated header is rewritten to a
# book-relative path so the files do not depend on the machine.
#
# MURO_SRC   Muro checkout used as the Mix project. Default: ../muro
#            next to this repo. Until unsigned division and flat boxed data
#            are in a release, point this at the asm-div-boxed branch.
# MURO_HTTP  muro-http checkout. Default: ../muro-http next to this repo.
#            Books are read from priv/muro/http/.
# MIX_ENV, MIX_BUILD_PATH, and MIX_DEPS_PATH are passed through. A prod build
# outside the Muro tree is the expected setup.

set -eu
root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
MURO_SRC=${MURO_SRC:-"$root/../muro"}
MURO_HTTP=${MURO_HTTP:-"$root/../muro-http"}
: "${TMPDIR:=/tmp}"
work=$(mktemp -d "$TMPDIR/muro-http-emit.XXXXXX")
trap 'rm -rf "$work"' EXIT

for book in request conn step; do
  cp "$MURO_HTTP/priv/muro/http/$book.muro" "$work/$book.muro"
done

(
  cd "$MURO_SRC"
  for book in request conn step; do
    mix muro.emit "$work/$book.muro" --backend asm --fuel 5000000
  done
)

python3 - "$work" "$root/core" << 'PY'
import pathlib
import sys

work = pathlib.Path(sys.argv[1])
core = pathlib.Path(sys.argv[2])
needle = str(work)
for name in ("request.s", "conn.s", "step.s"):
    text = (work / name).read_text(encoding="utf-8")
    text = text.replace(needle + "/", "http/")
    text = text.replace(needle, "http")
    (core / name).write_text(text, encoding="utf-8")
    print("core/" + name)
PY
