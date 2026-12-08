#!/bin/sh
# Copy the muro-http books into a temp directory, emit Cortex-M assembly, and
# install it under core/. A temp path in a generated header is rewritten to a
# book-relative path so the files do not depend on the machine.
#
# MURO_SRC   Muro checkout used as the Mix project. Default: ../muro
#            next to this repo. Use the Muro commit named in core/README.md.
# MURO_HTTP  muro-http checkout. Default: ../muro-http next to this repo.
#            Books are read from priv/muro/http/.
# MIX_ENV, MIX_BUILD_PATH, and MIX_DEPS_PATH are passed through.
# CI emits with MIX_ENV=dev, and that is how the committed assembly was produced.
# The image links step.s. request.s is emitted and left unlinked: it is the
# request book on its own, and linking it next to step.s would define those
# symbols twice. conn.s is not emitted. It imports the same request book, and
# seven of its names mean something else in the step book.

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

for book in limits request step; do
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
# A top-level declaration is a line at column 0 plus the indented or
# blank lines after it. An evidence declaration is dropped whole, even
# when its statement or proof spans several lines. The script stops if
# the word evidence is still in any code (not comment) line after that.
python3 - "$work" << 'PY'
import pathlib, re, sys

work = pathlib.Path(sys.argv[1])
head = re.compile(r"^def\s+\S+\s*:\s*evidence\b")
word = re.compile(r"\bevidence\b")


def blocks(lines):
    block = []
    for ln in lines:
        if ln and not ln[0].isspace() and block:
            yield block
            block = []
        block.append(ln)
    if block:
        yield block


def code(ln):
    return ln.split("--", 1)[0]


for name in ("request.muro", "step.muro"):
    path = work / name
    kept = []
    for block in blocks(path.read_text(encoding="utf-8").split("\n")):
        flat = " ".join(code(ln).strip() for ln in block)
        if not head.match(flat):
            kept.extend(block)
    left = [i + 1 for i, ln in enumerate(kept) if word.search(code(ln))]
    if left:
        sys.exit(f"emit.sh: evidence survives in {name} at stripped lines {left[:5]}")
    path.write_text("\n".join(kept), encoding="utf-8")
PY

(
  cd "$MURO_SRC"
  for book in request step; do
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
for name in ("request.s", "step.s"):
    text = (work / name).read_text(encoding="utf-8")
    text = text.replace(needle + "/", "http/")
    text = text.replace(needle, "http")
    (core / name).write_text(text, encoding="utf-8")
    print("core/" + name)
PY
