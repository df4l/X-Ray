#!/usr/bin/env python3
"""Adapt a Visual C++ module-definition (.def) file for lld/MinGW.

Visual C++'s linker matches an undecorated name in EXPORTS to a C++ function
of that name ("dBoxBox" -> ?dBoxBox@@YAH...); lld does not. For every export
that the object files do not define as a C symbol, this writes the C++
(Itanium-mangled) name(s) of the function(s) with that name instead.

Usage: fixdef.py IN.def OUT.def @objects.rsp
"""

import re
import subprocess
import sys


def main():
    src, dst, rsp = sys.argv[1], sys.argv[2], sys.argv[3]
    objs = open(rsp.lstrip("@")).read().split()
    nm = subprocess.run(["llvm-nm", "--defined-only", "--extern-only", "--format=just-symbols"] + objs,
                        capture_output=True, text=True, check=True).stdout
    syms = set(nm.split())
    c_names = set()
    cxx = {}
    for s in syms:
        if not s.startswith("_"):
            continue
        s = s[1:]  # i386: C symbols carry a leading underscore
        m = re.match(r"_Z(\d+)", s)
        if m:
            n = int(m.group(1))
            name = s[2 + len(m.group(1)):2 + len(m.group(1)) + n]
            cxx.setdefault(name, []).append(s)
        else:
            c_names.add(s.split("@")[0])

    out = []
    in_exports = False
    for line in open(src, encoding="latin-1").read().splitlines():
        stripped = line.split(";")[0].strip()
        if re.match(r"^(EXPORTS)\b", stripped, re.I):
            in_exports = True
            out.append(line)
            continue
        if re.match(r"^(LIBRARY|NAME|SECTIONS|STACKSIZE|HEAPSIZE|VERSION|DESCRIPTION)\b", stripped, re.I):
            in_exports = False
        m = re.match(r"^(\s*)([A-Za-z_?@$][\w@$?]*)(\s*=\s*\S+)?(.*)$", line) if in_exports and stripped else None
        if not m or m.group(3):
            out.append(line)
            continue
        name = m.group(2)
        if name in c_names or name not in cxx:
            out.append(line)
            continue
        rest = re.sub(r"@\d+", "", m.group(4))  # explicit ordinals can't be shared by overloads
        for mangled in sorted(cxx[name]):
            out.append("%s%s%s" % (m.group(1), mangled, rest if len(cxx[name]) > 1 else m.group(4)))
    with open(dst, "w", encoding="latin-1") as f:
        f.write("\n".join(out) + "\n")


if __name__ == "__main__":
    main()
