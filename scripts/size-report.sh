#!/bin/sh
# Flash, RAM, and per-component sizes from the map. Stack high-water is the
# largest "stack N" line in the serial log, when that log is present.
# Hard limits: flash 128 KiB, static RAM 64 KiB, stack 8 KiB, no heap symbols.

set -eu
root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
elf=${1:-"$root/build/http.elf"}
map=${2:-"$root/build/http.map"}
log=${3:-"$root/build/uart.log"}
python3 - "$elf" "$map" "$log" << 'PY'
import re
import subprocess
import sys

elf, map_path, log_path = sys.argv[1:]
FLASH_HARD = 128 * 1024
RAM_HARD = 64 * 1024
STACK_HARD = 8 * 1024
FORBIDDEN = ("malloc", "free", "calloc", "realloc", "sbrk")

def run(cmd):
    return subprocess.check_output(cmd, text=True, errors="replace")

sections = run(["arm-none-eabi-size", "-A", elf])
flash = 0
ram = 0
# .comment and .ARM.attributes are not loaded. Everything else except .bss
# occupies flash (including the small unwind index and the .data image).
skip_flash = {".bss", ".comment", ".ARM.attributes"}
for line in sections.splitlines():
    parts = line.split()
    if len(parts) < 2 or not parts[1].isdigit():
        continue
    name, size = parts[0], int(parts[1])
    if not name.startswith("."):
        continue
    if name not in skip_flash:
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
    r"^ (\.(?:text|rodata|data|bss|isr_vector)\S*)\s+"
    r"0x[0-9a-fA-F]+\s+0x([0-9a-fA-F]+)\s+(\S+\.o)\s*$"
)
name_only = re.compile(r"^ (\.(?:text|rodata|data|bss|isr_vector)\S*)\s*$")
cont = re.compile(r"^\s+0x[0-9a-fA-F]+\s+0x([0-9a-fA-F]+)\s+(\S+\.o)\s*$")
pending = None

def bucket_of(path):
    if "core." in path or "/core" in path:
        return "core"
    if "glue." in path or "/glue" in path:
        return "glue"
    if "lwip" in path:
        return "lwip"
    if "board." in path or "/board" in path:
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
    print("stack %s" % kib(stack))

fail = False
if flash > FLASH_HARD:
    print("FAIL flash over %d" % FLASH_HARD)
    fail = True
if ram > RAM_HARD:
    print("FAIL ram over %d" % RAM_HARD)
    fail = True
if stack is not None and stack > STACK_HARD:
    print("FAIL stack over %d" % STACK_HARD)
    fail = True
if bad:
    print("FAIL heap symbols")
    for line in bad:
        print(line)
    fail = True
if fail:
    sys.exit(1)
print("size ok")
PY
