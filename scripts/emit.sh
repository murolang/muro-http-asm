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
# The image links step.s, render.s, and the three WebSocket books.
# request.s is emitted and left unlinked: it is the request book on its
# own, and linking it next to step.s would define those symbols twice.
# conn.s is not emitted. It imports the same request book, and seven of
# its names mean something else in the step book.
# render.s is emitted with no prefix: its exported http* symbols do not
# collide with step.s, and its byte-literal pools merge via weak COMDAT.
# The WebSocket books are copied from priv/muro/ws/. Evidence is dropped.
# They are emitted with --asm-skip-unsupported: a run outside the asm
# fragment (the Nat wrappers for closed test equations, frame: headKindAt,
# headLen, headSize, codeOk; upgrade: upgradeOf) is left out with a comment
# in the .s, and Muro refuses the book if an emitted run calls one. Each
# WebSocket book takes its own --asm-prefix (ws_frame_, ws_upgrade_,
# ws_utf8_), so has, hasToken, and lower do not collide with step.s.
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

for book in limits request step render; do
  cp "$MURO_HTTP/priv/muro/http/$book.muro" "$work/$book.muro"
done
for book in utf8 frame upgrade; do
  cp "$MURO_HTTP/priv/muro/ws/$book.muro" "$work/$book.muro"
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
        sys.exit(f"emit.sh: evidence survives in {name} at stripped lines {left[:5]}")
    path.write_text(text, encoding="utf-8")


for name in ("request.muro", "step.muro", "render.muro"):
    strip_book(name)
for name in ("utf8.muro", "frame.muro", "upgrade.muro"):
    strip_book(name)
PY

(
  cd "$MURO_SRC"
  for book in request step render; do
    mix muro.emit "$work/$book.muro" --backend asm --fuel 5000000
  done
  for book in utf8 frame upgrade; do
    mix muro.emit "$work/$book.muro" --backend asm --fuel 5000000 \
      --asm-skip-unsupported --asm-prefix "ws_${book}_"
  done
)

cat > "$root/core/muro_limits.h" << EOF
/* Written by scripts/emit.sh. The books this script emits use the same pair.
   MURO_WS_MAX_MESSAGE is the glue cap for one frame and one reassembled
   message. The books take it as parseHead's maxLen. It is not a book
   constant. 2048 leaves the 8 KiB stack reservation clear of .bss. */
#define MURO_HEADER_LIMIT ${HEADER_LIMIT}
#define MURO_BODY_LIMIT ${BODY_LIMIT}
#define BUF_N ((MURO_HEADER_LIMIT) + (MURO_BODY_LIMIT))
#define MURO_WS_MAX_MESSAGE 2048
EOF
echo "core/muro_limits.h"

python3 - "$work" "$root/core" << 'PY'
import pathlib
import sys

work = pathlib.Path(sys.argv[1])
core = pathlib.Path(sys.argv[2])
needle = str(work)
# The temp directory must not survive in a committed file. HTTP books
# are rewritten to http/, the WebSocket books to ws/.
pairs = (
    ("request.s", "request.s", "http"),
    ("step.s", "step.s", "http"),
    ("render.s", "render.s", "http"),
    ("utf8.s", "ws_utf8.s", "ws"),
    ("frame.s", "ws_frame.s", "ws"),
    ("upgrade.s", "ws_upgrade.s", "ws"),
)
for src, dst, prefix in pairs:
    text = (work / src).read_text(encoding="utf-8")
    text = text.replace(needle + "/", prefix + "/")
    text = text.replace(needle, prefix)
    (core / dst).write_text(text, encoding="utf-8")
    print("core/" + dst)
PY
