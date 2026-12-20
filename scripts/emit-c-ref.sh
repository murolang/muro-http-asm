#!/bin/sh
# Emit the C reference images of the same muro-http books (with the same
# 4096/4096 limits.muro) into build/c-ref/ for host-side differential
# testing and fuzzing against the committed Cortex-M assembly in core/.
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

# Strip evidence declarations identically to scripts/emit.sh.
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
        sys.exit(f"emit-c-ref.sh: evidence survives in {name} at stripped lines {left[:5]}")
    path.write_text(text, encoding="utf-8")


for name in ("request.muro", "step.muro", "render.muro", "utf8.muro", "frame.muro", "upgrade.muro"):
    strip_book(name)
PY

# Emit standalone C (.c/.h) directly from the checked books with share: false
# (skipping the expensive C inlining/CSE pass while keeping the exact semantics
# of the elaborated IR, and skipping NIF builds).
(
  cd "$MURO_SRC"
  MURO_CREF_WORK="$work" mix run --no-compile -e '
    work = System.fetch_env!("MURO_CREF_WORK")
    specs = [
      {"step.muro", "c_step_"},
      {"render.muro", "c_render_"},
      {"utf8.muro", "c_ws_utf8_"},
      {"frame.muro", "c_ws_frame_"},
      {"upgrade.muro", "c_ws_upgrade_"}
    ]
    Enum.each(specs, fn {file, prefix} ->
      path = Path.join(work, file)
      stem = Path.basename(path, ".muro")
      with {:ok, raw} <- Muro.Load.file(path, fuel: 5_000_000),
           book = raw |> Muro.Prelude.for_emit() |> Muro.Grade.erase_book(),
           {:ok, header, source, _sigs} <-
             Muro.Emit.C.prepare(book, stem, path: path, c_prefix: prefix, share: false) do
        File.write!(Path.join(work, stem <> ".h"), header)
        File.write!(Path.join(work, stem <> ".c"), source)
      else
        {:error, msg} ->
          IO.puts(:stderr, "emit-c-ref: #{file}: #{msg}")
          System.halt(1)
      end
    end)
  '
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
