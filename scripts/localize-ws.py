#!/usr/bin/env python3
"""Hide text symbols the glue does not call.

The WebSocket books and step.s both define has, hasToken, and lower.
The types differ, so the copies are not interchangeable. This localizes
every other text symbol in one WebSocket object. The glue's entry
points stay global.

Literal pools are weak COMDAT groups named muro_b_*. Localizing a group
signature makes the linker discard the pool while the code still
references it, so those symbols are left weak and merge with the same
literal in another book.
"""

import subprocess
import sys


def main():
    src, dst, keep_path = sys.argv[1:]
    keep = set()
    for line in open(keep_path, encoding="utf-8"):
        name = line.strip()
        if name and not name.startswith("#"):
            keep.add(name)
    listed = subprocess.check_output(["arm-none-eabi-nm", "-g", src], text=True)
    hide = []
    defined = set()
    for line in listed.splitlines():
        parts = line.split()
        if len(parts) < 3:
            continue
        kind, name = parts[-2], parts[-1]
        if kind == "T":
            defined.add(name)
            if name not in keep:
                hide.append(name)
    missing = sorted(keep - defined)
    if missing:
        sys.exit("localize-ws: %s does not define %s" % (src, ", ".join(missing)))
    cmd = ["arm-none-eabi-objcopy"]
    for name in hide:
        cmd.extend(["-L", name])
    cmd.extend([src, dst])
    subprocess.check_call(cmd)


if __name__ == "__main__":
    main()
