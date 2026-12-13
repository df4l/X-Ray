#!/usr/bin/env python3
"""Resource-script preprocessor for windres (--preprocessor=rcpp.py).

Runs clang's preprocessor with the arguments windres passes, then rewrites the
file names the script refers to (icons, bitmaps, cursors, manifests...) from
Windows form ("res\\Bug.ico", any case) to the real path on this system,
which windres needs to open them.
"""

import os
import re
import subprocess
import sys


def resolve(path, bases):
    path = path.replace("\\\\", "/").replace("\\", "/")
    for base in bases:
        cur = base
        ok = True
        for part in [p for p in path.split("/") if p not in ("", ".")]:
            if part == "..":
                cur = os.path.dirname(cur)
                continue
            try:
                names = os.listdir(cur)
            except OSError:
                ok = False
                break
            match = next((n for n in names if n == part), None) or \
                next((n for n in names if n.lower() == part.lower()), None)
            if match is None:
                ok = False
                break
            cur = os.path.join(cur, match)
        if ok and os.path.isfile(cur):
            return cur
    return None


def main():
    args = sys.argv[1:]
    src = args[-1]
    bases = [os.path.dirname(os.path.abspath(src))]
    for i, a in enumerate(args):
        if a.startswith("-I") and len(a) > 2:
            bases.append(a[2:])
        elif a in ("-I", "--include-dir") and i + 1 < len(args):
            bases.append(args[i + 1])
    out = subprocess.run(["clang"] + args, stdout=subprocess.PIPE, check=False)
    if out.returncode:
        sys.exit(out.returncode)
    text = out.stdout.decode("latin-1")

    def fix(m):
        real = resolve(m.group(1), bases)
        return '"%s"' % real if real else m.group(0)

    text = re.sub(r'"([^"\n]*\.(?:ico|cur|bmp|png|avi|manifest|rc2|dlg|tlb|txt|htm|html|xml))"',
                  fix, text, flags=re.I)
    sys.stdout.buffer.write(text.encode("latin-1"))


if __name__ == "__main__":
    main()
