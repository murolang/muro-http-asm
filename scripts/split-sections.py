#!/usr/bin/env python3
"""Give each emitted function its own section so the link can drop the rest.

A following block whose first label is local (a helper body such as the
shared divider), or the remainder entry that shares that body, stays in
the previous section, so its short branches remain in range.
"""

import sys


def label_of(lines, start):
    local = False
    name = None
    end = min(len(lines), start + 10)
    for i in range(start, end):
        text = lines[i].strip()
        if text.endswith(":") and text.startswith(".L"):
            local = True
            break
        if text.endswith(":") and not text.startswith("."):
            name = text[:-1]
            break
    return name, local


def main():
    src, dst = sys.argv[1], sys.argv[2]
    lines = open(src, encoding="utf-8").read().splitlines(keepends=True)
    out = []
    i = 0
    while i < len(lines):
        if lines[i].strip() == ".text":
            name, local = label_of(lines, i + 1)
            if local or name is None or name.endswith("muro_urem64"):
                i += 1
                continue
            out.append('.section .text.%s, "ax", %%progbits\n' % name)
            i += 1
            continue
        out.append(lines[i])
        i += 1
    # The committed emit does not include a GNU-stack note. Add one to
    # the split object so the link does not treat it as requesting an
    # executable stack. Do not edit core/*.s.
    out.append('.section .note.GNU-stack, "", %progbits\n')
    with open(dst, "w", encoding="utf-8") as fh:
        fh.writelines(out)


if __name__ == "__main__":
    main()
