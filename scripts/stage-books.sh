#!/bin/sh
# Stage the muro-http HTTP and WebSocket books into a temp directory with
# limits.muro derived from core/muro_limits.h and all evidence declarations
# stripped. Shared by scripts/emit.sh and scripts/emit-c-ref.sh so the two
# cannot drift apart.
#
# Usage: sh scripts/stage-books.sh <MURO_HTTP_DIR> <WORK_DIR>
# Optional env overrides: HEADER_LIMIT, BODY_LIMIT (default: parsed from
# core/muro_limits.h).

set -eu
if [ "$#" -ne 2 ]; then
  echo "usage: stage-books.sh <muro-http-dir> <work-dir>" >&2
  exit 2
fi

root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
muro_http=$1
work=$2
limits_h="$root/core/muro_limits.h"

read_limit() {
  python3 - "$limits_h" "$1" << 'PY'
import pathlib, re, sys
text = pathlib.Path(sys.argv[1]).read_text(encoding="utf-8")
m = re.search(rf"^#define\s+{re.escape(sys.argv[2])}\s+(\d+)\b", text, re.M)
if not m:
    sys.exit(f"stage-books.sh: {sys.argv[2]} not found in {sys.argv[1]}")
print(m.group(1))
PY
}

HEADER_LIMIT=${HEADER_LIMIT:-$(read_limit MURO_HEADER_LIMIT)}
BODY_LIMIT=${BODY_LIMIT:-$(read_limit MURO_BODY_LIMIT)}

for book in limits request step render; do
  cp "$muro_http/priv/muro/http/$book.muro" "$work/$book.muro"
done
for book in utf8 frame upgrade; do
  cp "$muro_http/priv/muro/ws/$book.muro" "$work/$book.muro"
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
evidence_head = re.compile(r"^def\s+\S+\s*:\s*evidence\b")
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


def strip_book(name):
    path = work / name
    kept = []
    for block in blocks(path.read_text(encoding="utf-8").split("\n")):
        flat = " ".join(code(ln).strip() for ln in block)
        if evidence_head.match(flat):
            continue
        kept.extend(block)
    text = "\n".join(kept)
    lines = text.split("\n")
    left = [i + 1 for i, ln in enumerate(lines) if word.search(code(ln))]
    if left:
        sys.exit(f"stage-books.sh: evidence survives in {name} at stripped lines {left[:5]}")
    path.write_text(text, encoding="utf-8")


for name in ("request.muro", "step.muro", "render.muro"):
    strip_book(name)
for name in ("utf8.muro", "frame.muro", "upgrade.muro"):
    strip_book(name)
PY
