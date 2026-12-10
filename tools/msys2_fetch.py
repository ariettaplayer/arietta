#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Arietta contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Fetches the Windows builds of Arietta's libraries for building on Linux.

    python3 -I tools/msys2_fetch.py ROOT PACKAGE...

MSYS2 builds the libraries for Windows (its UCRT64 environment: MinGW-w64, the UCRT, GCC and
libstdc++, the same kind of build as Arch's mingw-w64-gcc). This takes MSYS2's list of
packages, works out what the named ones need, downloads each package once into
ROOT/packages, checks it against the checksum the list gives, and unpacks its "ucrt64" folder
into ROOT (ROOT/unpacked.txt names them). Then cmake/windows-cross.cmake with
ARIETTA_WINDOWS_ROOT=ROOT builds against them.

The compiler's own parts (GCC's libraries, the C runtime, the system headers) are not taken:
the cross compiler has them. Nothing is run from the packages here; they are only unpacked.
"""
import hashlib
import io
import os
import subprocess
import sys
import tarfile
import urllib.request

REPO = "https://repo.msys2.org/mingw/ucrt64/"
PREFIX = "mingw-w64-ucrt-x86_64-"
AGENT = {"User-Agent": "arietta-windows-build/1"}
# The cross compiler brings these itself; their headers must not stand in front of its own.
SKIP = {"gcc", "gcc-libs", "cc-libs", "libgcc", "libstdc++", "crt", "headers", "winpthreads",
        "libwinpthread", "binutils", "windows-default-manifest", "libmangle", "tools",
        "gcc-libgfortran", "libgccjit", "python", "tcl", "tk", "perl", "bash", "pkgconf"}


def fetch(url):
    with urllib.request.urlopen(urllib.request.Request(url, headers=AGENT), timeout=300) as r:
        return r.read()


def read_list(data):
    """The package list (a tar of folders with a "desc" file each): name -> its fields."""
    zstd = subprocess.run(["zstd", "-dc"], input=data, capture_output=True, check=True).stdout
    packages, provides = {}, {}
    with tarfile.open(fileobj=io.BytesIO(zstd)) as tar:
        for member in tar:
            if not member.name.endswith("/desc"):
                continue
            fields, key = {}, None
            for line in tar.extractfile(member).read().decode("utf-8").splitlines():
                if line.startswith("%") and line.endswith("%"):
                    key = line.strip("%")
                    fields[key] = []
                elif line and key:
                    fields[key].append(line)
            name = fields["NAME"][0]
            packages[name] = fields
            for p in fields.get("PROVIDES", []):
                provides.setdefault(bare(p), name)
    return packages, provides


def bare(dependency):
    for sign in (">=", "<=", "=", ">", "<"):
        dependency = dependency.split(sign)[0]
    return dependency.strip()


def main():
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    root, wanted = os.path.abspath(sys.argv[1]), sys.argv[2:]
    cache = os.path.join(root, "packages")
    os.makedirs(cache, exist_ok=True)
    packages, provides = read_list(fetch(REPO + "ucrt64.db"))
    todo, chosen = [PREFIX + w for w in wanted], []
    while todo:
        name = bare(todo.pop())
        name = name if name in packages else provides.get(name, name)
        if name not in packages:
            sys.exit("not in MSYS2's list: " + name)
        short = name[len(PREFIX):] if name.startswith(PREFIX) else name
        if short in SKIP or name in chosen:
            continue
        chosen.append(name)
        todo.extend(packages[name].get("DEPENDS", []))
    total, unpacked = 0, []
    for name in sorted(chosen):
        file = packages[name]["FILENAME"][0]
        path = os.path.join(cache, file)
        if not os.path.exists(path):
            data = fetch(REPO + file)
            with open(path + ".part", "wb") as out:
                out.write(data)
            os.rename(path + ".part", path)
        with open(path, "rb") as f:
            if hashlib.sha256(f.read()).hexdigest() != packages[name]["SHA256SUM"][0]:
                os.remove(path)
                sys.exit("checksum does not match: " + file)
        total += os.path.getsize(path)
        listed = subprocess.run(["tar", "--zstd", "-t", "-f", path], capture_output=True, text=True, check=True).stdout
        if any(m.startswith("ucrt64/") for m in listed.splitlines()):
            subprocess.run(["tar", "--zstd", "-x", "-f", path, "-C", root, "--wildcards", "ucrt64/*"], check=True)
        unpacked.append(file)
    # What was unpacked into ROOT, of all that ROOT/packages holds (tools/windows_package.py
    # names the libraries it takes along by it): these and those of earlier runs.
    record = os.path.join(root, "unpacked.txt")
    before = open(record).read().split() if os.path.exists(record) else []
    with open(record, "w") as out:
        out.write("\n".join(sorted(set(before) | set(unpacked))) + "\n")
    print(f"{len(chosen)} packages, {total >> 20} MiB, in {root}")


main()
