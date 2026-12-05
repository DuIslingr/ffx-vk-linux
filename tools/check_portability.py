#!/usr/bin/env python3
"""check_portability.py <ELF>... [--glibc 2.31]: fail when a binary needs more than the portable build allows.

Allowed: the needed libraries every glibc system has (libc, libm, libdl, libpthread, libgcc_s, the
dynamic linker, plus libvulkan and this library for the tools), glibc symbol versions up to --glibc,
libgcc_s's GCC_ versions up to 4.2, and no GLIBCXX, CXXABI or OPENSSL versions (libstdc++ is linked in,
libcrypto is loaded at run time), no RPATH or RUNPATH in the library.
"""
import re
import subprocess
import sys

BASE = {"libc.so.6", "libm.so.6", "libdl.so.2", "libpthread.so.0", "libgcc_s.so.1", "ld-linux-x86-64.so.2"}
TOOLS = {"libvulkan.so.1", "libffx_vk_linux.so"}


def version(text):
    return tuple(int(x) for x in text.split("."))


def check(path, glibc):
    problems = []
    dynamic = subprocess.run(["readelf", "-d", "-W", path], capture_output=True, text=True, check=True).stdout
    library = path.endswith(".so")
    for name in re.findall(r"\(NEEDED\)\s+Shared library: \[([^\]]+)\]", dynamic):
        if name not in BASE and (library or name not in TOOLS):
            problems.append(f"needs {name}")
    if library and re.search(r"\((RPATH|RUNPATH)\)", dynamic):
        problems.append("has an RPATH/RUNPATH")
    symbols = subprocess.run(["objdump", "-T", path], capture_output=True, text=True, check=True).stdout
    for line in symbols.splitlines():
        m = re.search(r"\*UND\*\s+\S+\s+\(?(GLIBC|GLIBCXX|CXXABI|GCC|OPENSSL)_([0-9.]+)\)?\s+(\S+)", line)
        if not m:
            continue
        kind, number, name = m.groups()
        if kind == "GLIBC" and version(number) <= glibc:
            continue
        if kind == "GCC" and version(number) <= (4, 2, 0):
            continue
        problems.append(f"{name} needs {kind}_{number}")
    return problems


def main():
    args = sys.argv[1:]
    glibc = (2, 31)
    if "--glibc" in args:
        i = args.index("--glibc")
        glibc = version(args[i + 1])
        del args[i:i + 2]
    if not args:
        print(__doc__.strip())
        return 2
    failed = False
    for path in args:
        problems = check(path, glibc)
        for p in problems:
            print(f"{path}: {p}")
        failed |= bool(problems)
        if not problems:
            print(f"{path}: glibc {'.'.join(map(str, glibc))} or later, nothing else beyond the base libraries")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
