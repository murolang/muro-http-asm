#!/bin/sh
# Flash, RAM, and per-component sizes from the map. Stack high-water is the
# largest "stack N" line in the serial log, when that log is present.
#
# Hard limits, checked on every run: flash 128 KiB, static RAM 64 KiB,
# painted stack high-water at or below the 8 KiB reservation, no heap
# symbols (malloc, free, calloc, realloc, sbrk). The unused reserved
# stack (reservation minus high-water) is the stated margin. The 4 KiB
# stack target is not a fail.
#
#   scripts/size-report.sh [elf [map [log]]]
#   scripts/size-report.sh --markdown [elf [map [log]]]
#   scripts/size-report.sh --check-readme README.md [elf [map [log]]]
#   scripts/size-report.sh --strict --check-readme README.md [elf [map [log]]]
#
# --markdown prints the README tables from the current image.
# --check-readme reports drift as a warning and does not fail. The stack
# row may differ from the image by up to 64 bytes, in the bytes column and
# in the KiB column (see check_readme). It also checks the sentence
# "The linked core is N bytes" in the README it was given and in
# core/README.md beside that file. N is the linked core bucket.
# It also checks that the Muro and muro-http commits named in README.md
# and core/README.md equal the refs in .github/workflows/ci.yml.
# --strict fails on its own when the stack log is missing or has no sample.
# --strict with --check-readme also fails on drift, on a missing README, on a
# missing core/README.md, and on a missing or empty stack log.
# A missing elf or map fails on every run. make test never passes --strict.
# make size does not pass --check-readme, so a missing log does not fail it.

set -eu
root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
markdown=0
strict=0
readme=""
elf=""
map=""
log=""
while [ $# -gt 0 ]; do
  case "$1" in
    --markdown)
      markdown=1
      shift
      ;;
    --strict)
      strict=1
      shift
      ;;
    --check-readme)
      if [ $# -lt 2 ]; then
        echo "size-report: --check-readme needs a path" >&2
        exit 2
      fi
      readme=$2
      shift 2
      ;;
    --)
      shift
      break
      ;;
    -*)
      echo "size-report: unknown option $1" >&2
      exit 2
      ;;
    *)
      if [ -z "$elf" ]; then
        elf=$1
      elif [ -z "$map" ]; then
        map=$1
      elif [ -z "$log" ]; then
        log=$1
      else
        echo "size-report: extra argument $1" >&2
        exit 2
      fi
      shift
      ;;
  esac
done
elf=${elf:-"$root/build/http.elf"}
map=${map:-"$root/build/http.map"}
log=${log:-"$root/build/uart.log"}
python3 - "$elf" "$map" "$log" "$markdown" "$readme" "$strict" "$root" << 'PY'
import os
import re
import subprocess
import sys

elf, map_path, log_path, markdown, readme, strict, root = sys.argv[1:]
markdown = markdown == "1"
strict = strict == "1"
if not os.path.isfile(elf):
    print("FAIL missing elf")
    sys.exit(1)
if not os.path.isfile(map_path):
    print("FAIL missing map")
    sys.exit(1)
FLASH_HARD = 128 * 1024
RAM_HARD = 64 * 1024
STACK_RESERVE = 8 * 1024
STACK_JITTER = 64
# KiB cells have one decimal, so a correctly rounded cell is within 0.05 KiB
# of the exact value. Allow that rounding on top of the byte tolerance.
KIB_ROUNDING = 0.05
FORBIDDEN = ("malloc", "free", "calloc", "realloc", "sbrk")

def run(cmd):
    return subprocess.check_output(cmd, text=True, errors="replace")

sections = run(["arm-none-eabi-size", "-A", elf])
flash = 0
ram = 0
# .comment, .ARM.attributes, and .note* (including GNU-stack) are not
# loaded. Everything else except .bss occupies flash (including the
# small unwind index and the .data image).
skip_flash = {".bss", ".comment", ".ARM.attributes"}
for line in sections.splitlines():
    parts = line.split()
    if len(parts) < 2 or not parts[1].isdigit():
        continue
    name, size = parts[0], int(parts[1])
    if not name.startswith("."):
        continue
    if name in skip_flash or name.startswith(".note"):
        pass
    else:
        flash += size
    if name in (".data", ".bss"):
        ram += size

nm = run(["arm-none-eabi-nm", "-a", elf])
bad = []
for line in nm.splitlines():
    parts = line.split()
    if not parts:
        continue
    name = parts[-1]
    if name in FORBIDDEN:
        bad.append(line)

comp = {"core": 0, "glue": 0, "lwip": 0, "board": 0, "other": 0}
comp_ram = {"core": 0, "glue": 0, "lwip": 0, "board": 0, "other": 0}
# The map lists discarded input sections first (address 0). Only the linked
# image, after "Linker script and memory map", is the real size. Long section
# names wrap, so the size sits on the following line.
map_lines = open(map_path, encoding="utf-8", errors="replace").read().splitlines()
start = 0
for i, line in enumerate(map_lines):
    if line.startswith("Linker script and memory map"):
        start = i + 1
        break
one = re.compile(
    r"^ (\.(?:text|rodata|data|bss|isr_vector|boot2)\S*)\s+"
    r"0x[0-9a-fA-F]+\s+0x([0-9a-fA-F]+)\s+(\S+\.o)\s*$"
)
name_only = re.compile(r"^ (\.(?:text|rodata|data|bss|isr_vector|boot2)\S*)\s*$")
cont = re.compile(r"^\s+0x[0-9a-fA-F]+\s+0x([0-9a-fA-F]+)\s+(\S+\.o)\s*$")
pending = None

def bucket_of(path):
    base = os.path.basename(path)
    if base.startswith("core.") or "/core/" in path:
        return "core"
    if base.startswith("glue.") or "/glue/" in path:
        return "glue"
    if "lwip" in base or "/lwip" in path:
        return "lwip"
    if base.startswith("board.") or "/board/" in path:
        return "board"
    return "other"

def add(sec, size, path):
    bucket = bucket_of(path)
    if sec.startswith(".data") or sec.startswith(".bss"):
        comp_ram[bucket] += size
    else:
        comp[bucket] += size

for line in map_lines[start:]:
    m = one.match(line)
    if m:
        pending = None
        add(m.group(1), int(m.group(2), 16), m.group(3))
        continue
    m = name_only.match(line)
    if m:
        pending = m.group(1)
        continue
    if pending is not None:
        m = cont.match(line)
        if m:
            add(pending, int(m.group(1), 16), m.group(2))
        pending = None

stack = None
try:
    text = open(log_path, encoding="utf-8", errors="replace").read()
except FileNotFoundError:
    text = ""
for line in text.splitlines():
    if line.startswith("stack "):
        try:
            stack = int(line.split()[1])
        except (IndexError, ValueError):
            pass

def kib(n):
    return "%d (%0.1f KiB)" % (n, n / 1024.0)

def kib_cell(n):
    return "%0.1f" % (n / 1024.0)

def emit_text():
    print("flash %s" % kib(flash))
    print("  core  %s" % kib(comp["core"]))
    print("  glue  %s" % kib(comp["glue"]))
    print("  lwip  %s" % kib(comp["lwip"]))
    print("  board %s" % kib(comp["board"]))
    if comp["other"]:
        print("  other %s" % kib(comp["other"]))
    print("ram   %s" % kib(ram))
    print("  core  %s" % kib(comp_ram["core"]))
    print("  glue  %s" % kib(comp_ram["glue"]))
    print("  lwip  %s" % kib(comp_ram["lwip"]))
    print("  board %s" % kib(comp_ram["board"]))
    if comp_ram["other"]:
        print("  other %s" % kib(comp_ram["other"]))
    if stack is None:
        print("stack not measured")
    else:
        margin = STACK_RESERVE - stack
        print("stack %s, %d bytes below the 8 KiB reservation" % (kib(stack), margin))

def emit_markdown():
    print("| | bytes | KiB | budget |")
    print("| --- | ---: | ---: | --- |")
    print("| flash | %d | %s | target 96 KiB, hard 128 KiB |" % (flash, kib_cell(flash)))
    print("| RAM | %d | %s | target 48 KiB, hard 64 KiB |" % (ram, kib_cell(ram)))
    if stack is None:
        print("| stack high-water | | | target 4 KiB, hard 8 KiB |")
    else:
        print("| stack high-water | %d | %s | target 4 KiB, hard 8 KiB |" % (stack, kib_cell(stack)))
    print("| heap | 0 | 0 | hard 0 |")
    print()
    print("| component | flash bytes | RAM bytes |")
    print("| --- | ---: | ---: |")
    print("| core (`step.s`, `render.s`, WebSocket books) | %d | %d |" % (comp["core"], comp_ram["core"]))
    print("| glue | %d | %d |" % (comp["glue"], comp_ram["glue"]))
    print("| lwIP | %d | %d |" % (comp["lwip"], comp_ram["lwip"]))
    print("| board | %d | %d |" % (comp["board"], comp_ram["board"]))
    if comp["other"] or comp_ram["other"]:
        print("| other | %d | %d |" % (comp["other"], comp_ram["other"]))

def row_key(label):
    key = label.replace("`", "").strip().lower()
    if key.startswith("core"):
        return "core"
    if key.startswith("lwip"):
        return "lwip"
    if key.startswith("stack"):
        return "stack"
    if key in ("flash", "ram", "heap", "glue", "board"):
        return key
    return ""

def check_readme(path):
    if not os.path.isfile(path):
        print("FAIL missing readme")
        return False
    core_doc = os.path.join(os.path.dirname(os.path.abspath(path)), "core", "README.md")
    same_doc = os.path.abspath(core_doc) == os.path.abspath(path)
    if not same_doc and not os.path.isfile(core_doc):
        if strict:
            print("FAIL missing core readme")
            return False
    if strict and not os.path.isfile(log_path):
        print("FAIL missing stack log")
        return False
    body = open(path, encoding="utf-8", errors="replace").read().splitlines()
    found = {}
    for line in body:
        if not line.startswith("|"):
            continue
        parts = [p.strip() for p in line.strip().strip("|").split("|")]
        if len(parts) < 3 or not parts[1].isdigit():
            continue
        key = row_key(parts[0])
        if not key or key in found:
            continue
        found[key] = parts
    problems = []
    if comp["other"] or comp_ram["other"]:
        problems.append("unbucketed bytes core/glue/lwip/board do not cover")
    summary = {
        "flash": (str(flash), kib_cell(flash)),
        "ram": (str(ram), kib_cell(ram)),
        "heap": ("0", "0"),
    }
    if stack is not None:
        summary["stack"] = (str(stack), kib_cell(stack))
    for key, (nbytes, nkib) in summary.items():
        parts = found.get(key)
        if parts is None:
            problems.append("README has no %s row" % key)
            continue
        if key == "stack":
            # The painted mark includes a SysTick exception frame that lands
            # at whatever depth the main loop has when the tick fires, so it
            # moves by a few words between runs of the same image.
            try:
                kib_delta = abs(float(parts[2]) - int(nbytes) / 1024.0)
            except ValueError:
                kib_delta = None
            same = abs(int(parts[1]) - int(nbytes)) <= STACK_JITTER and (
                kib_delta is not None
                and kib_delta <= STACK_JITTER / 1024.0 + KIB_ROUNDING
            )
        else:
            same = parts[1] == nbytes and parts[2] == nkib
        if not same:
            problems.append(
                "README %s is %s / %s, image is %s / %s"
                % (key, parts[1], parts[2], nbytes, nkib)
            )
    if stack is None:
        print("stack not measured, readme stack not checked")
        if strict:
            problems.append("stack log has no stack sample")
    comps = {
        "core": (str(comp["core"]), str(comp_ram["core"])),
        "glue": (str(comp["glue"]), str(comp_ram["glue"])),
        "lwip": (str(comp["lwip"]), str(comp_ram["lwip"])),
        "board": (str(comp["board"]), str(comp_ram["board"])),
    }
    for key, (nflash, nram) in comps.items():
        parts = found.get(key)
        if parts is None:
            problems.append("README has no %s component row" % key)
            continue
        same = parts[1] == nflash and parts[2] == nram
        if not same:
            problems.append(
                "README %s component is %s / %s, image is %s / %s"
                % (key, parts[1], parts[2], nflash, nram)
            )
    check_core_bytes(path, problems)
    check_ci_pins(path, problems)
    if problems:
        tag = "FAIL readme " if strict else "WARN readme "
        for item in problems:
            print(tag + item)
        if strict:
            return False
        print("readme differ (warning)")
        return True
    print("readme ok")
    return True

# The sentence "The linked core is N bytes" in README.md and core/README.md.
CORE_BYTES = re.compile(r"The linked core is (\d+) bytes")

def check_core_bytes(path, problems):
    docs = [path]
    core_doc = os.path.join(os.path.dirname(os.path.abspath(path)), "core", "README.md")
    if os.path.isfile(core_doc) and os.path.abspath(core_doc) != os.path.abspath(path):
        docs.append(core_doc)
    elif not os.path.isfile(core_doc):
        problems.append("core README is missing")
    for doc in docs:
        text = open(doc, encoding="utf-8", errors="replace").read()
        label = os.path.relpath(doc, root)
        found = CORE_BYTES.findall(text)
        if not found:
            problems.append("%s has no linked core figure" % label)
            continue
        for stated in found:
            if int(stated) != comp["core"]:
                problems.append(
                    "%s linked core is %s, image is %d" % (label, stated, comp["core"])
                )

# The Muro and muro-http commits that the emit reproducibility job checks
# out, and the commits the docs name in README.md and core/README.md.
# Every doc mention must equal the CI pin.
SHA40 = r"([0-9a-f]{40})"

def ci_repo_pins(repo):
    ci = os.path.join(root, ".github", "workflows", "ci.yml")
    if not os.path.isfile(ci):
        return []
    pins = []
    lines = open(ci, encoding="utf-8", errors="replace").read().splitlines()
    for i, line in enumerate(lines):
        if line.strip() == "repository: " + repo:
            for nxt in lines[i + 1 : i + 5]:
                m = re.match(r"^\s*ref:\s*" + SHA40 + r"\s*$", nxt)
                if m:
                    pins.append(m.group(1))
                    break
                if nxt.strip().startswith("- "):
                    break
    return pins

def check_repo_pin(path, problems, repo, label_name, readme_pat, core_pat):
    pins = ci_repo_pins(repo)
    if not pins:
        problems.append("no %s ref in .github/workflows/ci.yml" % repo)
        return
    if len(set(pins)) != 1:
        problems.append("inconsistent %s refs in .github/workflows/ci.yml: %s" % (repo, ", ".join(sorted(set(pins)))))
    pin = pins[0]
    docs = [(path, re.compile(readme_pat))]
    core_doc = os.path.join(os.path.dirname(os.path.abspath(path)), "core", "README.md")
    if os.path.isfile(core_doc) and os.path.abspath(core_doc) != os.path.abspath(path):
        docs.append((core_doc, re.compile(core_pat, re.M)))
    for doc, pattern in docs:
        label = os.path.relpath(doc, root)
        found = pattern.findall(open(doc, encoding="utf-8", errors="replace").read())
        if not found:
            problems.append("%s names no %s commit" % (label, label_name))
        for stated in found:
            if stated != pin:
                problems.append(
                    "%s %s commit is %s, ci.yml pins %s" % (label, label_name, stated, pin)
                )

def check_ci_pins(path, problems):
    check_repo_pin(
        path,
        problems,
        "murolang/muro",
        "Muro",
        r"Muro `" + SHA40 + r"`",
        r"^Muro:.*\bcommit `" + SHA40 + r"`",
    )
    check_repo_pin(
        path,
        problems,
        "murolang/muro-http",
        "muro-http",
        r"muro-http `" + SHA40 + r"`",
        r"^muro-http:.*\bcommit `" + SHA40 + r"`",
    )

if markdown and not readme:
    emit_markdown()
else:
    emit_text()
    if markdown:
        print()
        emit_markdown()

fail = False
if flash > FLASH_HARD:
    print("FAIL flash over %d" % FLASH_HARD)
    fail = True
if ram > RAM_HARD:
    print("FAIL ram over %d" % RAM_HARD)
    fail = True
if stack is not None and stack > STACK_RESERVE:
    print("FAIL stack over %d" % STACK_RESERVE)
    fail = True
if bad:
    print("FAIL heap symbols")
    for line in bad:
        print(line)
    fail = True
# --strict fails closed on its own when the stack high-water was not
# measured: the log is missing, or it has no "stack N" line.
if strict and stack is None:
    print("FAIL stack not measured")
    fail = True
if fail:
    sys.exit(1)
if readme:
    if not check_readme(readme):
        sys.exit(1)
print("size ok")
PY
