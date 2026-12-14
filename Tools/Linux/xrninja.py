#!/usr/bin/env python3
"""Generate a ninja build for X-Ray.sln, to cross-compile it from Linux.

The Visual Studio projects stay the single source of truth: this script reads
X-Ray.sln and the .vcxproj files it lists, evaluates the MSBuild properties and
conditions the projects use for one configuration, and writes a build.ninja that
builds them for Windows (Win32) with clang targeting MinGW-w64 (no Microsoft SDK
needed): clang in MS-compatibility mode, which understands the MSVC inline
assembly, MinGW-w64's headers and import libraries, llvm-ar, windres and lld.

Windows does not care about the case of file names and the sources rely on that
in thousands of #include lines, so compilation goes through a clang VFS overlay
that makes the source tree case-insensitive. Tools/Linux/mingw/xr_mingw.h is
force-included to bridge the remaining MSVC-isms.

Usage: xrninja.py [--config Release] [--linker lld] [projects...]
"""

import argparse
import json
import os
import re
import shlex
import subprocess
import sys
import xml.etree.ElementTree as ET

NS = "{http://schemas.microsoft.com/developer/msbuild/2003}"
SRC_EXTS = (".c", ".cc", ".cpp", ".cxx")
# Libraries every Visual C++ project links by default ($(CoreLibraryDependencies)).
DEFAULT_LIBS = [
    "kernel32.lib", "user32.lib", "gdi32.lib", "winspool.lib", "comdlg32.lib",
    "advapi32.lib", "shell32.lib", "ole32.lib", "oleaut32.lib", "uuid.lib",
    "odbc32.lib", "odbccp32.lib",
]


def tag(e):
    return e.tag[len(NS):] if e.tag.startswith(NS) else e.tag


def winpath(p):
    """A path as written in a project file -> a normalised POSIX path."""
    p = p.strip().replace("\\", "/")
    if not p:
        return p
    keep_slash = p.endswith("/")
    p = os.path.normpath(p)
    return p + "/" if keep_slash else p


def split_list(v):
    return [x.strip() for x in re.split(r"[;\n]", v or "") if x.strip()]


# --------------------------------------------------------------------------- #
# Case-insensitive view of the tree
# --------------------------------------------------------------------------- #

class CaseIndex:
    """Resolves Windows-style (case-insensitive) paths to the real files."""

    def __init__(self, *roots):
        self.map = {}
        for root in roots:
            for d, dirs, files in os.walk(root):
                dirs[:] = [x for x in dirs if x != ".git"]
                for n in dirs + files:
                    p = os.path.join(d, n)
                    self.map.setdefault(p.lower(), p)
            self.map.setdefault(root.lower(), root)

    def resolve(self, path):
        path = os.path.normpath(path)
        if os.path.exists(path):
            return path
        return self.map.get(path.lower())


CODE_EXTS = (".h", ".hpp", ".hh", ".hxx", ".inl", ".c", ".cc", ".cpp", ".cxx", ".rc", ".rc2")


def cp1251_code_to_utf8(data):
    """Re-encode a Windows-1251 source file to UTF-8, except inside string and
    character literals, whose bytes the program sees and must stay as they are.
    (Visual C++ reads such files in the system code page; clang needs UTF-8 for
    the Cyrillic letters some identifiers contain.)"""
    out = bytearray()
    i, n = 0, len(data)
    state = None  # None, "//", "/*", '"', "'"
    while i < n:
        c = data[i]
        if state in ('"', "'"):
            out.append(c)
            if c == 0x5C and i + 1 < n:  # backslash escape
                out.append(data[i + 1])
                i += 2
                continue
            if c == ord(state) or c == 0x0A:
                state = None
            i += 1
            continue
        if state is None:
            if data.startswith(b"//", i):
                state = "//"
            elif data.startswith(b"/*", i):
                state = "/*"
                out += b"/*"
                i += 2
                continue
            elif c in (0x22, 0x27):
                state = chr(c)
                out.append(c)
                i += 1
                continue
        elif state == "//" and c == 0x0A:
            state = None
        elif state == "/*" and data.startswith(b"*/", i):
            state = None
            out += b"*/"
            i += 2
            continue
        out += bytes([c]).decode("cp1251", "replace").encode("utf-8") if c >= 0x80 else bytes([c])
        i += 1
    return bytes(out)


def write_vfs_overlay(path, roots, converted_dir, legacy_roots=()):
    """A clang VFS overlay mirroring `roots`, with case-insensitive lookups.

    clang reads UTF-8 only: UTF-16 files (Visual Studio saves some that way)
    and, under `legacy_roots`, Windows-1251 sources are served from a UTF-8
    copy kept in `converted_dir`.
    """

    def source(p):
        legacy = p.lower().endswith(CODE_EXTS) and p.startswith(tuple(legacy_roots))
        try:
            with open(p, "rb") as f:
                data = f.read() if legacy else f.read(2)
        except OSError:
            return p
        if data[:2] in (b"\xff\xfe", b"\xfe\xff"):
            with open(p, "rb") as f:
                data = f.read().decode("utf-16").encode("utf-8")
        elif legacy:
            try:
                data.decode("utf-8")
                return p
            except UnicodeDecodeError:
                data = cp1251_code_to_utf8(data)
        else:
            return p
        copy = os.path.join(converted_dir, p.lstrip("/"))
        os.makedirs(os.path.dirname(copy), exist_ok=True)
        if not os.path.exists(copy) or open(copy, "rb").read() != data:
            with open(copy, "wb") as f:
                f.write(data)
        return copy

    def walk(d):
        entries = []
        for n in sorted(os.listdir(d)):
            p = os.path.join(d, n)
            if os.path.isdir(p):
                if n == ".git":
                    continue
                entries.append({"type": "directory", "name": n, "contents": walk(p)})
            else:
                entries.append({"type": "file", "name": n, "external-contents": source(p)})
        return entries

    overlay = {
        "version": 0,
        "case-sensitive": "false",
        "use-external-names": True,
        "roots": [{"type": "directory", "name": r, "contents": walk(r)} for r in roots],
    }
    text = json.dumps(overlay, separators=(",", ":"))
    if not os.path.exists(path) or open(path).read() != text:
        with open(path, "w") as f:
            f.write(text)


# --------------------------------------------------------------------------- #
# MSBuild evaluation (the subset the X-Ray projects use)
# --------------------------------------------------------------------------- #

class Condition:
    """Evaluates MSBuild conditions once properties have been expanded."""

    TOKEN = re.compile(r"\s*(?:('[^']*')|(==|!=)|(\(|\))|(!)|(and|or)\b|(exists)\b)", re.I)

    def __init__(self, text, base):
        self.text, self.pos, self.base = text, 0, base

    def _next(self):
        m = self.TOKEN.match(self.text, self.pos)
        if not m:
            if self.text[self.pos:].strip():
                raise ValueError("cannot parse condition: %r" % self.text)
            return None
        self.pos = m.end()
        return m.group(0).strip()

    def _peek(self):
        save = self.pos
        t = self._next()
        self.pos = save
        return t

    def parse(self):
        v = self._or()
        if self._peek() is not None:
            raise ValueError("trailing text in condition: %r" % self.text)
        return v

    def _or(self):
        v = self._and()
        while (self._peek() or "").lower() == "or":
            self._next()
            r = self._and()
            v = v or r
        return v

    def _and(self):
        v = self._not()
        while (self._peek() or "").lower() == "and":
            self._next()
            r = self._not()
            v = v and r
        return v

    def _not(self):
        if self._peek() == "!":
            self._next()
            return not self._not()
        return self._cmp()

    def _cmp(self):
        t = self._next()
        if t == "(":
            v = self._or()
            if self._next() != ")":
                raise ValueError("missing ) in condition: %r" % self.text)
            return v
        if t and t.lower() == "exists":
            if self._next() != "(":
                raise ValueError("bad exists() in condition: %r" % self.text)
            arg = self._next()
            if self._next() != ")":
                raise ValueError("bad exists() in condition: %r" % self.text)
            p = winpath(arg.strip("'"))
            return bool(p) and os.path.exists(os.path.join(self.base, p))
        if t is None or not t.startswith("'"):
            raise ValueError("unexpected %r in condition: %r" % (t, self.text))
        left = t[1:-1]
        op = self._peek()
        if op in ("==", "!="):
            self._next()
            right = self._next()
            if right is None or not right.startswith("'"):
                raise ValueError("bad comparison in condition: %r" % self.text)
            eq = left.strip().lower() == right[1:-1].strip().lower()
            return eq if op == "==" else not eq
        return left.strip().lower() == "true"


class Project:
    def __init__(self, path, config, platform, solution_dir):
        self.path = path
        self.dir = os.path.dirname(path)
        stem = os.path.splitext(os.path.basename(path))[0]
        sd = solution_dir.rstrip("/") + "/"
        self.props = {
            "Configuration": config,
            "Platform": platform,
            "SolutionDir": sd,
            "SolutionName": "X-Ray",
            "ProjectDir": self.dir + "/",
            "ProjectPath": path,
            "ProjectFileName": os.path.basename(path),
            "MSBuildProjectName": stem,
            "MSBuildProjectDirectory": self.dir,
            "MSBuildThisFileDirectory": self.dir + "/",
            "ProjectName": stem,
            "ConfigurationType": "Application",
            "CharacterSet": "",
            "PlatformName": platform,
            "VCTargetsPath": "",
            "UserRootDir": "",
        }
        self.defs = {"ClCompile": {}, "Link": {}, "Lib": {}, "ResourceCompile": {}}
        self.items = []  # (kind, path, metadata)
        self.refs = []   # ProjectReference paths
        self.imported = {}  # (base dir, Import/@Project) -> (root element, its dir)
        root = ET.parse(path).getroot()

        # MSBuild evaluates all properties first, then item definitions, then items.
        deferred = []
        for el in root:
            self._props(el, deferred, self.dir)
        for el in root:
            self._itemdefs(el, self.dir)
        for el in root:
            self._items(el)

    # -- helpers ------------------------------------------------------------ #

    def expand(self, s, meta=None):
        if s is None:
            return ""
        s = re.sub(r"\$\(([A-Za-z_][\w.]*)\)", lambda m: self.props.get(m.group(1), ""), s)
        if meta is not None:
            s = re.sub(r"%\(([A-Za-z_]\w*)\)", lambda m: meta.get(m.group(1), ""), s)
        return s

    def cond(self, el, meta=None, base=None):
        c = el.get("Condition")
        if c is None:
            return True
        return Condition(self.expand(c, meta), base or self.dir).parse()

    def _import(self, el, deferred, base):
        raw = el.get("Project", "")
        if "VCTargetsPath" in raw or "UserRootDir" in raw:
            if "Microsoft.Cpp.props" in raw:
                # Stands for the toolset defaults: run property sheets that were
                # waiting for ConfigurationType & co. to be set.
                for d_el, d_base in deferred:
                    for c in d_el:
                        self._props(c, None, d_base)
                deferred.clear()
            return
        p = os.path.normpath(os.path.join(base, winpath(self.expand(raw))))
        if not os.path.exists(p):
            return
        sub = ET.parse(p).getroot()
        sub_base = os.path.dirname(p)
        self.imported[(base, raw)] = (sub, sub_base)
        if deferred is not None:
            # A property sheet imported before the "Configuration" group (as
            # X-Ray.props is) reads $(ConfigurationType) before the project sets
            # it; evaluate it where Microsoft.Cpp.props would be instead.
            deferred.append((sub, sub_base))
        else:
            for c in sub:
                self._props(c, None, sub_base)

    def _props(self, el, deferred, base):
        t = tag(el)
        if t == "Import":
            if self.cond(el, base=base):
                self._import(el, deferred, base)
        elif t == "ImportGroup":
            if self.cond(el, base=base):
                for c in el:
                    self._props(c, deferred, base)
        elif t == "PropertyGroup":
            if self.cond(el, base=base):
                for p in el:
                    if self.cond(p, base=base):
                        self.props[tag(p)] = self.expand(p.text or "").strip()

    def _itemdefs(self, el, base):
        t = tag(el)
        if t == "Import":
            sub = self.imported.get((base, el.get("Project", "")))
            if sub and self.cond(el, base=base):
                for c in sub[0]:
                    self._itemdefs(c, sub[1])
        elif t == "ImportGroup" and self.cond(el, base=base):
            for c in el:
                self._itemdefs(c, base)
        elif t == "ItemDefinitionGroup" and self.cond(el, base=base):
            for tool in el:
                kind = tag(tool)
                if kind not in self.defs or not self.cond(tool, base=base):
                    continue
                meta = self.defs[kind]
                for m in tool:
                    if self.cond(m, meta, base):
                        meta[tag(m)] = self.expand(m.text or "", meta).strip()

    def _items(self, el):
        if tag(el) != "ItemGroup" or not self.cond(el):
            return
        for it in el:
            kind = tag(it)
            if not self.cond(it):
                continue
            if kind == "ProjectReference":
                self.refs.append(os.path.normpath(os.path.join(self.dir, winpath(it.get("Include")))))
                continue
            if kind not in ("ClCompile", "ResourceCompile"):
                continue
            for inc in split_list(self.expand(it.get("Include"))):
                meta = dict(self.defs[kind])
                for m in it:
                    if self.cond(m, meta):
                        meta[tag(m)] = self.expand(m.text or "", meta).strip()
                self.items.append((kind, os.path.normpath(os.path.join(self.dir, winpath(inc))), meta))

    # -- convenience -------------------------------------------------------- #

    def path_prop(self, name, default=""):
        v = self.props.get(name) or default
        return winpath(v) if v else ""

    @property
    def name(self):
        return self.props["ProjectName"]

    @property
    def kind(self):
        return self.props.get("ConfigurationType", "Application")


# --------------------------------------------------------------------------- #
# Solution
# --------------------------------------------------------------------------- #

def read_solution(sln):
    """{guid: (name, path)} and {guid: [dependency guids]} for the .vcxproj projects."""
    projects, deps, cur = {}, {}, None
    text = open(sln, encoding="utf-8-sig").read()
    for line in text.splitlines():
        m = re.match(r'Project\("\{[^}]+\}"\)\s*=\s*"([^"]+)",\s*"([^"]+)",\s*"\{([^}]+)\}"', line)
        if m:
            cur = None
            if m.group(2).lower().endswith(".vcxproj"):
                cur = m.group(3).upper()
                projects[cur] = (m.group(1), winpath(m.group(2)))
                deps[cur] = []
            continue
        m = re.match(r"\s*\{([0-9A-Fa-f-]+)\}\s*=\s*\{", line)
        if m and cur:
            deps[cur].append(m.group(1).upper())
        if line.startswith("EndProject"):
            cur = None
    return projects, deps


def hidden_gnu_macros(triple, lang, gcc_ver):
    """-D flags for what clang's MSVC-compatibility mode stops predefining.

    The MinGW-w64 headers and libstdc++ need to see GCC (__GNUC__,
    __GCC_ATOMIC_*, __STDC__...). Calling-convention keywords stay MSVC's.
    """
    def macros(extra):
        r = subprocess.run(["clang", "--target=" + triple, "-x", lang, "-dM", "-E", "-"] + extra,
                           input="", capture_output=True, text=True, check=True).stdout
        return dict(re.findall(r"^#define (\S+) ?(.*)$", r, re.M))
    gnu = macros([])
    ms = macros(["-fms-extensions", "-fms-compatibility", "-fms-compatibility-version=19.40"])
    gnu.update({"__GNUC__": gcc_ver[0], "__GNUC_MINOR__": gcc_ver[1], "__GNUC_PATCHLEVEL__": gcc_ver[2]})
    flags = []
    for name, value in sorted(gnu.items()):
        if name in ms or "(" in name or "__attribute__" in value or name in ("__GXX_RTTI", "__VERSION__"):
            continue
        flags.append("-D%s=%s" % (name, value))
    return flags


# --------------------------------------------------------------------------- #
# Flags (MSVC project settings -> clang/MinGW-w64 equivalents)
# --------------------------------------------------------------------------- #

def cc_flags(meta, config, charset, is_c):
    f = []
    opt = meta.get("Optimization") or ("Disabled" if config.startswith("Debug") else "MaxSpeed")
    f.append({"Disabled": "-O0", "MinSpace": "-Os", "MaxSpeed": "-O2", "Full": "-O2"}.get(opt, "-O2"))
    if meta.get("OmitFramePointers") == "true":
        f.append("-fomit-frame-pointer")
    elif meta.get("OmitFramePointers") == "false" or opt == "Disabled":
        f.append("-fno-omit-frame-pointer")
    if not is_c:
        f.append("-fno-rtti" if meta.get("RuntimeTypeInfo", "true") == "false" else "-D__GXX_RTTI=1")
        # C++ exceptions stay enabled (the code has try blocks either way);
        # _CPPUNWIND tells it what Visual C++ would have been told (/EH).
        if meta.get("ExceptionHandling", "Sync") != "false":
            f.append("-D_CPPUNWIND=1")
    if meta.get("BufferSecurityCheck") == "false":
        f.append("-fno-stack-protector")
    if meta.get("FunctionLevelLinking") == "true":
        f += ["-ffunction-sections", "-fdata-sections"]
    cc = meta.get("CallingConvention")
    if cc == "StdCall":
        f.append("-mrtd")
    arch = meta.get("EnableEnhancedInstructionSet")
    f.append({"StreamingSIMDExtensions": "-msse", "StreamingSIMDExtensions2": "-msse2",
              "NoExtensions": "-mno-sse", "AdvancedVectorExtensions": "-mavx",
              "AdvancedVectorExtensions2": "-mavx2"}.get(arch, "-msse2"))
    if meta.get("StructMemberAlignment", "Default") not in ("Default", ""):
        f.append("-fpack-struct=" + re.sub(r"\D", "", meta["StructMemberAlignment"]))
    if meta.get("DebugInformationFormat") not in (None, "", "None") and not config.startswith("Release"):
        f.append("-g")

    if charset == "Unicode":
        f += ["-DUNICODE", "-D_UNICODE"]
    elif charset == "MultiByte":
        f.append("-D_MBCS")
    for d in split_list(meta.get("PreprocessorDefinitions")):
        if not d.startswith("%("):
            f.append("-D" + d)
    for d in split_list(meta.get("UndefinePreprocessorDefinitions")):
        if not d.startswith("%("):
            f.append("-U" + d)
    for i in split_list(meta.get("ForcedIncludeFiles")):
        if not i.startswith("%("):
            f += ["-include", winpath(i)]
    return [x for x in f if x]


def ld_flags(meta, kind):
    # MinGW runtime (libstdc++, libgcc, winpthread) linked in statically: the
    # binaries only need the DLLs a Visual Studio build needs.
    f = ["-static", "-Wl,--enable-stdcall-fixup"]
    if kind == "DynamicLibrary":
        f.append("-shared")
    sub = (meta.get("SubSystem") or "").lower()
    if kind == "Application":
        f.append("-mconsole" if sub == "console" else "-mwindows")
    if meta.get("LargeAddressAware", "").lower() == "true":
        f.append("-Wl,--large-address-aware")
    if meta.get("RandomizedBaseAddress") == "false":
        f.append("-Wl,--disable-dynamicbase")
    if meta.get("BaseAddress"):
        f.append("-Wl,--image-base," + meta["BaseAddress"])
    if meta.get("EntryPointSymbol"):
        f.append("-Wl,--entry," + meta["EntryPointSymbol"])
    if meta.get("OptimizeReferences") == "true":
        f.append("-Wl,--gc-sections")
    if meta.get("EnableCOMDATFolding") == "true":
        f.append("-Wl,--icf=safe")
    if meta.get("GenerateDebugInformation", "").lower() not in ("", "false"):
        f.append("-g")
    return f


# --------------------------------------------------------------------------- #
# Ninja output
# --------------------------------------------------------------------------- #

def nq(p):
    """Escape a path for a ninja build line."""
    return p.replace("$", "$$").replace(" ", "$ ").replace(":", "$:")


def sq(a):
    """Quote an argument for the shell, inside a ninja variable."""
    return shlex.quote(a).replace("$", "$$")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--config", default="Release")
    ap.add_argument("--platform", default="Win32")
    ap.add_argument("--triple", default="i686-w64-mingw32")
    ap.add_argument("--linker", default="lld", help="value for clang's -fuse-ld")
    ap.add_argument("--solution", default=None)
    ap.add_argument("--out", default=None, help="build directory (default Output/Linux/<config>)")
    ap.add_argument("--warnings", action="store_true", help="keep compiler warnings (very noisy)")
    ap.add_argument("--extra-cflags", default="", help="more compiler flags, for every file")
    ap.add_argument("projects", nargs="*", help="only these projects (and what they depend on)")
    a = ap.parse_args()

    here = os.path.dirname(os.path.abspath(__file__))
    root = os.path.normpath(os.path.join(here, "..", ".."))
    sln = os.path.abspath(a.solution or os.path.join(root, "X-Ray.sln"))
    sol_dir = os.path.dirname(sln)
    out = os.path.abspath(a.out or os.path.join(sol_dir, "Output", "Linux", a.config))
    os.makedirs(out, exist_ok=True)
    compat = os.path.join(here, "mingw")

    # The import/static libraries MinGW-w64 ships: "ws2_32.lib" -> -lws2_32.
    sysroot_libs = set()
    for d in ("/usr/%s/lib" % a.triple, "/usr/%s/sys-root/mingw/lib" % a.triple):
        if os.path.isdir(d):
            for n in os.listdir(d):
                m = re.match(r"lib(.+)\.a$", n)
                if m:
                    sysroot_libs.add(m.group(1).lower())
    # DirectX SDK libraries named differently in MinGW-w64.
    lib_alias = {"dxerr": "dxerr9", "d3dx9": "d3dx9_43", "d3dx9d": "d3dx9_43",
                 "d3dx10": "d3dx10_43", "d3dx11": "d3dx11_43"}

    # The same names for #pragma comment(lib, "dxerr.lib") & co, which lld
    # resolves through -L: libdxerr.a -> MinGW-w64's libdxerr9.a.
    alias_dir = os.path.join(out, "lib")
    os.makedirs(alias_dir, exist_ok=True)
    for name, target in lib_alias.items():
        for d in ("/usr/%s/lib" % a.triple, "/usr/%s/sys-root/mingw/lib" % a.triple):
            real = os.path.join(d, "lib%s.a" % target)
            link = os.path.join(alias_dir, "lib%s.a" % name)
            if os.path.exists(real) and not os.path.lexists(link):
                os.symlink(real, link)

    sources_root = os.path.join(sol_dir, "Sources")
    index = CaseIndex(sources_root)
    vfs = os.path.join(out, "case-insensitive.vfs.json")
    mingw_inc = "/usr/%s/include" % a.triple
    write_vfs_overlay(vfs, [compat, sources_root] + ([mingw_inc] if os.path.isdir(mingw_inc) else []),
                      os.path.join(out, "utf8"), legacy_roots=[sources_root + "/"])
    # clang's MSVC-compatibility mode is what lets this code base compile (MSVC
    # lookup rules, include search through the including files, jumps past
    # initialisations...), but it hides __GNUC__ from the MinGW-w64 headers
    # and _MSC_VER from the sources: give both back (_MSC_VER in xr_mingw.h,
    # once the MinGW-w64 headers have configured themselves).
    try:
        gcc_ver = subprocess.run([a.triple + "-gcc", "-dumpfullversion"], capture_output=True,
                                 text=True, check=True).stdout.strip().split(".")
    except (OSError, subprocess.CalledProcessError):
        gcc_ver = ["13", "0", "0"]
    gcc_ver = (gcc_ver + ["0", "0"])[:3]

    sln_projects, sln_deps = read_solution(sln)
    projects = {}
    for guid, (name, rel) in sln_projects.items():
        path = index.resolve(os.path.join(sol_dir, rel))
        if not path:
            print("warning: %s not found, skipped" % rel, file=sys.stderr)
            continue
        p = Project(path, a.config, a.platform, sol_dir)
        p.guid = guid
        projects[guid] = p
    by_path = {os.path.normpath(p.path): g for g, p in projects.items()}
    by_name = {p.name.lower(): g for g, p in projects.items()}
    for g, p in projects.items():
        p.deps = [d for d in sln_deps.get(g, []) if d in projects]
        p.deps += [by_path[r] for r in p.refs if r in by_path and by_path[r] not in p.deps]

    wanted, todo = set(), []
    for n in a.projects or [p.name for p in projects.values()]:
        g = by_name.get(n.lower())
        if not g:
            sys.exit("unknown project %r (known: %s)" % (n, ", ".join(sorted(p.name for p in projects.values()))))
        todo.append(g)
    while todo:
        g = todo.pop()
        if g not in wanted:
            wanted.add(g)
            todo += projects[g].deps

    # Where every project puts its output, before any build line is written.
    lib_dir = os.path.join(sol_dir, "Output", "Libraries")
    bin_dir = os.path.join(sol_dir, "Output", "Binaries")
    outputs = {}  # guid -> (target, import library or None)
    for g, p in projects.items():
        kind = p.kind
        ext = {"Application": ".exe", "DynamicLibrary": ".dll", "StaticLibrary": ".lib"}.get(kind)
        if not ext:
            continue
        outdir = p.path_prop("OutDir") or (lib_dir if kind == "StaticLibrary" else bin_dir)
        outdir = os.path.normpath(os.path.join(p.dir, outdir))
        tool = p.defs["Lib"] if kind == "StaticLibrary" else p.defs["Link"]
        target = tool.get("OutputFile")
        target = os.path.normpath(os.path.join(p.dir, winpath(target))) if target else \
            os.path.join(outdir, (p.props.get("TargetName") or p.name) + ext)
        implib = None
        if kind != "StaticLibrary":
            il = p.defs["Link"].get("ImportLibrary")
            implib = os.path.normpath(os.path.join(p.dir, winpath(il))) if il else \
                os.path.join(lib_dir, os.path.splitext(os.path.basename(target))[0] + ".lib")
        outputs[g] = (target, implib)
    produced = {}  # lower-case library file name -> path, for "xrCore.lib"-style references
    for t, il in outputs.values():
        lib = il or t
        if lib.lower().endswith(".lib"):
            produced[os.path.basename(lib).lower()] = lib

    L = []
    w = L.append
    w("# Generated by Tools/Linux/xrninja.py for %s|%s, do not edit." % (a.config, a.platform))
    w("ninja_required_version = 1.10")
    w("builddir = %s" % nq(out))
    common = ["--target=" + a.triple, "-ivfsoverlay", vfs, "-I" + compat, "-include", "xr_mingw.h",
              "-fms-extensions", "-fms-compatibility", "-fms-compatibility-version=19.40",
              "-D_MT",
              "-fno-strict-aliasing", "-fwrapv", "-mstackrealign",
              # The engine tests "0 == this" (ShaderElement::equal...): Visual C++ keeps
              # such tests, clang drops them unless null pointers are defined behaviour.
              "-fno-delete-null-pointer-checks",
              # Visual C++ accepts these; clang makes them errors by default.
              "-Wno-microsoft-include", "-Wno-error=register", "-Wno-c++11-narrowing",
              "-Wno-address-of-temporary"]
    if not a.warnings:
        common.append("-w")
    common += shlex.split(a.extra_cflags)
    w("common = " + " ".join(sq(x) for x in common))
    w("cflags_c = -x c -std=gnu99 " + " ".join(sq(x) for x in hidden_gnu_macros(a.triple, "c", gcc_ver)))
    # Visual C++ accepts "and"/"or"/"not" as identifiers (_flags<T>::or).
    w("cflags_cxx = -x c++ -std=gnu++14 -fdelayed-template-parsing -fno-operator-names "
      + " ".join(sq(x) for x in hidden_gnu_macros(a.triple, "c++", gcc_ver)))
    w("")
    w("rule cc")
    w("  command = clang $common $lang $flags -c $in -o $out -MD -MF $out.d")
    w("  depfile = $out.d")
    w("  deps = gcc")
    w("  description = CC $name $src")
    w("rule rc")
    w("  command = %s-windres --preprocessor=%s --preprocessor-arg=-E --preprocessor-arg=-xc "
      "--preprocessor-arg=--target=%s --preprocessor-arg=-DRC_INVOKED "
      "--preprocessor-arg=-ivfsoverlay --preprocessor-arg=%s $flags -O coff -i $in -o $out"
      % (a.triple, sq(os.path.join(here, "rcpp.py")), a.triple, sq(vfs)))
    w("  description = RC $name $src")
    w("rule lib")
    w("  command = rm -f $out && llvm-ar rcs $out @$out.rsp")
    w("  rspfile = $out.rsp")
    w("  rspfile_content = $in_newline")
    w("  description = LIB $out")
    w("rule def")
    w("  command = python3 -I %s $in $out @$out.rsp" % sq(os.path.join(here, "fixdef.py")))
    w("  rspfile = $out.rsp")
    w("  rspfile_content = $objs")
    w("  description = DEF $out")
    w("rule link")
    w("  command = clang++ --target=%s -fuse-ld=%s $flags -o $out @$out.rsp" % (a.triple, sq(a.linker)))
    w("  rspfile = $out.rsp")
    w("  rspfile_content = $in_newline $libs")
    w("  description = LINK $out")
    w("")

    phony_all = []
    for g in sorted(wanted, key=lambda g: projects[g].name.lower()):
        p = projects[g]
        name, kind = p.name, p.kind
        if g not in outputs:
            print("warning: %s: unsupported ConfigurationType %s" % (name, kind), file=sys.stderr)
            continue
        target, implib = outputs[g]
        objdir = os.path.join(out, "obj", name)

        items = []
        for kind_i, src, meta in p.items:
            if meta.get("ExcludedFromBuild", "").lower() == "true":
                continue
            real = index.resolve(src)
            if not real:
                print("warning: %s: missing source %s" % (name, os.path.relpath(src, sol_dir)), file=sys.stderr)
                continue
            items.append((kind_i, real, meta))

        # Precompiled headers: Visual C++ replaces everything up to the
        # #include of the PCH header with the PCH built from the project's /Yc
        # file, whichever "stdafx.h" the #include would find from the source's
        # own directory. Force-including that header reproduces it (the
        # source's own #include then finds it already included).
        pch_headers = {}
        for kind_i, src, meta in items:
            if kind_i == "ClCompile" and meta.get("PrecompiledHeader") == "Create":
                hdr = winpath(meta.get("PrecompiledHeaderFile") or "stdafx.h")
                path = index.resolve(os.path.join(os.path.dirname(src), hdr)) or \
                    index.resolve(os.path.join(p.dir, hdr))
                if path:
                    pch_headers[hdr.lower()] = path

        objs, seen_obj = [], set()
        for kind_i, src, meta in items:
            rel = os.path.relpath(src, sol_dir)
            is_rc = kind_i == "ResourceCompile"
            if not is_rc and not src.lower().endswith(SRC_EXTS):
                continue
            stem = os.path.splitext(os.path.basename(src))[0] + ("_rc" if is_rc else "")
            o = os.path.join(objdir, stem + ".o")
            n = 1
            while o.lower() in seen_obj:
                n += 1
                o = os.path.join(objdir, "%s_%d.o" % (stem, n))
            seen_obj.add(o.lower())
            incs = ["-I" + os.path.dirname(src)]
            for i in split_list(meta.get("AdditionalIncludeDirectories")):
                if not i.startswith("%("):
                    d = os.path.normpath(os.path.join(p.dir, winpath(i)))
                    # The DirectX SDK copies in Externals only fill what
                    # MinGW-w64 lacks: its own DirectX headers come first.
                    incs.append(("-idirafter" if "/Externals/DXSDK_" in d + "/" else "-I") + d)
            # cl.exe runs in the project directory, which quoted includes can
            # be relative to.
            incs.append("-I" + p.dir)
            if is_rc:
                fl = ["--include-dir=" + x[2:] for x in incs if x.startswith("-I")]
                fl += ["--define=" + d for d in split_list(meta.get("PreprocessorDefinitions"))
                       if not d.startswith("%(")]
                w("build %s: rc %s" % (nq(o), nq(src)))
            else:
                ca = meta.get("CompileAs")
                is_c = ca == "CompileAsC" or (ca != "CompileAsCpp" and src.lower().endswith(".c"))
                fl = cc_flags(meta, a.config, p.props.get("CharacterSet"), is_c) + incs
                if meta.get("PrecompiledHeader") == "Use":
                    hdr = winpath(meta.get("PrecompiledHeaderFile") or "stdafx.h").lower()
                    if hdr in pch_headers:
                        fl += ["-include", pch_headers[hdr]]
                w("build %s: cc %s" % (nq(o), nq(src)))
                w("  lang = $cflags_%s" % ("c" if is_c else "cxx"))
            w("  name = %s" % name)
            w("  src = %s" % rel)
            w("  flags = " + " ".join(sq(x) for x in fl))
            objs.append(o)

        if kind == "StaticLibrary":
            w("build %s: lib %s" % (nq(target), " ".join(nq(x) for x in objs)))
        else:
            lm = p.defs["Link"]
            fl = ld_flags(lm, kind)
            libdirs = [os.path.normpath(os.path.join(p.dir, winpath(d)))
                       for d in split_list(lm.get("AdditionalLibraryDirectories")) if not d.startswith("%(")]
            libdirs += [p.dir]
            inputs = list(objs)
            if lm.get("ModuleDefinitionFile"):
                dfile = index.resolve(os.path.join(p.dir, winpath(lm["ModuleDefinitionFile"])))
                if dfile:
                    fixed = os.path.join(objdir, os.path.basename(dfile))
                    w("build %s: def %s | %s" % (nq(fixed), nq(dfile), " ".join(nq(x) for x in objs)))
                    w("  objs = " + " ".join(sq(x) for x in objs))
                    inputs.append(fixed)
            if implib:
                fl.append("-Wl,--out-implib," + implib)
            fl.append("-L" + alias_dir)
            # Library directories, for #pragma comment(lib): not the DirectX
            # SDK's, MinGW-w64 has its own versions of those libraries.
            fl += ["-L" + d for d in libdirs[:-1] if "/Externals/DXSDK_" not in d + "/" and os.path.isdir(d)]
            # Libraries: those the project names, then what its solution
            # dependencies produce (MSVC finds those through #pragma comment(lib)).
            libs, implicit = [], []
            names = [x for x in split_list(lm.get("AdditionalDependencies")) if not x.startswith("%(")]
            for d in p.deps:
                t, il = outputs.get(d, (None, None))
                if (il or t or "").lower().endswith(".lib"):
                    names.append(os.path.basename(il or t))
            for n in names:
                if n.lower().endswith(".obj"):
                    continue  # MSVC-only helper objects (e.g. nothrownew.obj)
                stem = os.path.splitext(n)[0].lower()
                path = produced.get(n.lower())
                if path:
                    libs.append(path)
                    implicit.append(path)
                elif lib_alias.get(stem, stem) in sysroot_libs:
                    libs.append("-l" + lib_alias.get(stem, stem))
                else:
                    found = next((index.resolve(os.path.join(d, n)) for d in libdirs
                                  if index.resolve(os.path.join(d, n))), None)
                    if found:
                        libs.append(found)
                    else:
                        print("warning: %s: library %s not found" % (name, n), file=sys.stderr)
            for l in DEFAULT_LIBS + ["pthread.lib"]:
                l = os.path.splitext(l)[0]
                if l in sysroot_libs and "-l" + l not in libs:
                    libs.append("-l" + l)
            libs = list(dict.fromkeys(libs))
            outs = nq(target) + (" | " + nq(implib) if implib else "")
            imp = " ".join(nq(x) for x in dict.fromkeys(implicit))
            w("build %s: link %s%s" % (outs, " ".join(nq(x) for x in inputs), " | " + imp if imp else ""))
            w("  flags = " + " ".join(sq(x) for x in fl))
            w("  libs = " + " ".join(sq(x) for x in libs))
        w("build %s: phony %s" % (nq(name), nq(target)))
        w("")
        phony_all.append(name)

    w("build all: phony %s" % " ".join(nq(n) for n in phony_all))
    w("default all")
    with open(os.path.join(out, "build.ninja"), "w") as f:
        f.write("\n".join(L) + "\n")
    print("wrote %s (%d projects)" % (os.path.join(out, "build.ninja"), len(phony_all)))


if __name__ == "__main__":
    main()
