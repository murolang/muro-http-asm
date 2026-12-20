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

# Limits default to core/muro_limits.h (4096/4096), shared with emit-c-ref.sh
# via scripts/stage-books.sh so the glue and both emitters stay in lockstep.
sh "$root/scripts/stage-books.sh" "$MURO_HTTP" "$work"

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

if [ -n "${HEADER_LIMIT:-}" ] || [ -n "${BODY_LIMIT:-}" ]; then
  hlim=${HEADER_LIMIT:-$(sed -n 's/^#define MURO_HEADER_LIMIT //p' "$root/core/muro_limits.h")}
  blim=${BODY_LIMIT:-$(sed -n 's/^#define MURO_BODY_LIMIT //p' "$root/core/muro_limits.h")}
  cat > "$root/core/muro_limits.h" << EOF
/* Source of truth for the HTTP limits read by scripts/stage-books.sh (used
   by both scripts/emit.sh and scripts/emit-c-ref.sh). scripts/emit.sh only
   rewrites this header when HEADER_LIMIT or BODY_LIMIT overrides are set.
   MURO_WS_MAX_MESSAGE is the glue cap for one frame and one reassembled
   message (passed as parseHead's maxLen; not a book constant). 2048 leaves
   the 8 KiB stack reservation clear of .bss. */
#define MURO_HEADER_LIMIT ${hlim}
#define MURO_BODY_LIMIT ${blim}
#define BUF_N ((MURO_HEADER_LIMIT) + (MURO_BODY_LIMIT))
#define MURO_WS_MAX_MESSAGE 2048
EOF
fi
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
