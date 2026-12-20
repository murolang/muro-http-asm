#!/bin/sh
# Emit the C reference images of the same muro-http books (using the limits
# in core/muro_limits.h via scripts/stage-books.sh) into build/c-ref/ for
# host-side differential testing and fuzzing against core/*.s.
#
# Uses the public `mix muro.emit --backend c --prefix ...` CLI so this script
# does not depend on Muro internals.
#
# MURO_SRC   Muro checkout (default: ../muro).
# MURO_HTTP  muro-http checkout (default: ../muro-http).
# OUT_DIR    Destination directory (default: build/c-ref).

set -eu
root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
MURO_SRC=${MURO_SRC:-"$root/../muro"}
MURO_HTTP=${MURO_HTTP:-"$root/../muro-http"}
OUT_DIR=${OUT_DIR:-"$root/build/c-ref"}
: "${TMPDIR:=/tmp}"
work=$(mktemp -d "$TMPDIR/muro-http-cref.XXXXXX")
trap 'rm -rf "$work"' EXIT

sh "$root/scripts/stage-books.sh" "$MURO_HTTP" "$work"

(
  cd "$MURO_SRC"
  mix muro.emit "$work/step.muro"    --backend c --prefix c_step_       --fuel 5000000
  mix muro.emit "$work/render.muro"  --backend c --prefix c_render_     --fuel 5000000
  mix muro.emit "$work/utf8.muro"    --backend c --prefix c_ws_utf8_    --fuel 5000000
  mix muro.emit "$work/frame.muro"   --backend c --prefix c_ws_frame_   --fuel 5000000
  mix muro.emit "$work/upgrade.muro" --backend c --prefix c_ws_upgrade_ --fuel 5000000
)

mkdir -p "$OUT_DIR"
python3 - "$work" "$OUT_DIR" << 'PY'
import pathlib, sys

work = pathlib.Path(sys.argv[1])
out = pathlib.Path(sys.argv[2])
pairs = (
    ("step", "step"),
    ("render", "render"),
    ("utf8", "ws_utf8"),
    ("frame", "ws_frame"),
    ("upgrade", "ws_upgrade"),
)
for src, dst in pairs:
    h_text = (work / f"{src}.h").read_text(encoding="utf-8")
    c_text = (work / f"{src}.c").read_text(encoding="utf-8")
    if src != dst:
        c_text = c_text.replace(f'#include "{src}.h"', f'#include "{dst}.h"', 1)
    (out / f"{dst}.h").write_text(h_text, encoding="utf-8")
    (out / f"{dst}.c").write_text(c_text, encoding="utf-8")
    print(f"{out}/{dst}.c")
    print(f"{out}/{dst}.h")
PY
