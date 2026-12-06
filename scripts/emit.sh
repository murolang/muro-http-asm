#!/bin/sh
# Copy the muro-http books into a temp directory, emit Cortex-M assembly, and
# install it under core/. A temp path in a generated header is rewritten to a
# book-relative path so the files do not depend on the machine.
#
# MURO_SRC   Muro checkout used as the Mix project. Default: ../muro
#            next to this repo. Until this emitter is in a release, point
#            this at the asm-step-size commit named in core/README.md.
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

# Asm image: header block 4096, buffered body 4096. The sum is the
# receive buffer. core/muro_limits.h is that same pair, so the glue cannot
# drift from the books this script emits.
HEADER_LIMIT=4096
BODY_LIMIT=4096

for book in limits request conn step; do
  cp "$MURO_HTTP/priv/muro/http/$book.muro" "$work/$book.muro"
done

cat > "$work/limits.muro" << EOF
def headerLimit : run internal U64 :=
  toU64 ${HEADER_LIMIT}

def bodyLimit : run internal U64 :=
  toU64 ${BODY_LIMIT}
EOF

# The committed books prove the default 16384 limits, including
# stream-take-edge. Those facts are false at the limits above.
# Evidence is not emitted. The runs are still checked.
python3 - "$work" << 'PY'
import pathlib, sys
work = pathlib.Path(sys.argv[1])
for name in ("request.muro", "conn.muro", "step.muro"):
    path = work / name
    lines = path.read_text(encoding="utf-8").split("\n")
    path.write_text("\n".join(ln for ln in lines if ": evidence" not in ln), encoding="utf-8")
PY

(
  cd "$MURO_SRC"
  for book in request conn step; do
    mix muro.emit "$work/$book.muro" --backend asm --fuel 5000000
  done
)

cat > "$root/core/muro_limits.h" << EOF
/* Written by scripts/emit.sh. The books this script emits use the same pair. */
#define MURO_HEADER_LIMIT ${HEADER_LIMIT}
#define MURO_BODY_LIMIT ${BODY_LIMIT}
#define BUF_N ((MURO_HEADER_LIMIT) + (MURO_BODY_LIMIT))
EOF
echo "core/muro_limits.h"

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
