#!/usr/bin/env python3
"""Prepare the pinned Lua sources for luamacro in Linux and macOS.

Usage: export LUA_DIR="$(python3 plugins/prepare-lua.py)"

Download the original archive, verify its hash, extract it and build the interpreter that generates
some sources of luamacro. The only output to stdout is the value for LUA_DIR, the "src" directory:
    DIRECTORY/lua-5.1.5/src         the original sources and the interpreter, "lua"
    DIRECTORY/lua-5.1.5/COPYRIGHT   for the packages

Nothing is downloaded if it is already there. The builds never run this script themselves.
Requires curl (unless --archive is used) and a C compiler, "cc".
"""

import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile

NAME = "lua-5.1.5"
URL = f"https://www.lua.org/ftp/{NAME}.tar.gz"
SHA256 = "2640fc56a795f29d28ef15e13c34a47e223960b0240e8cb0a82d9b0738695333"


def run(*args):
    # stdout is only for the result
    subprocess.run([str(arg) for arg in args], check=True, stdout=sys.stderr)


def prepare(directory, archive):
    directory.mkdir(parents=True, exist_ok=True)
    # In the same directory, so that the result appears there at once and complete
    with tempfile.TemporaryDirectory(dir=directory, prefix=".prepare-lua-") as temp:
        temp = Path(temp)
        if archive is None:
            archive = temp / "lua.tar.gz"
            run("curl", "-fsSL", "--retry", "3", "-o", archive, URL)
        data = archive.read_bytes()
        actual = hashlib.sha256(data).hexdigest()
        if actual != SHA256:
            raise RuntimeError(f"{archive}: wrong SHA256 {actual}, expected {SHA256}")
        tree = temp / "tree"
        tree.mkdir()
        with tarfile.open(archive, "r:gz") as tar:
            # Old versions of Python do not have filters
            tar.extractall(tree, **({"filter": "data"} if hasattr(tarfile, "data_filter") else {}))
        root = tree / NAME
        # The whole interpreter as a single translation unit, no other files are made.
        # stdio.h goes first: ldebug.h defines a macro with the name of the POSIX function getline.
        run("cc", "-std=gnu99", "-O2", "-w", "-DLUA_USE_POSIX", "-include", "stdio.h", "-I", root / "src",
            root / "etc/all.c", "-o", root / "src/lua", "-lm")
        os.rename(root, directory / NAME)


def verify(root):
    for name in ("COPYRIGHT", "src/lua.h", "src/lapi.c", "src/lua"):
        if not (root / name).is_file():
            raise RuntimeError(f"{root / name} is not found. Remove {root} and try again")
    version = subprocess.run([str(root / "src/lua"), "-e", "io.write(_VERSION)"], check=True,
                             stdout=subprocess.PIPE, text=True).stdout
    if version != "Lua 5.1":
        raise RuntimeError(f"{root / 'src/lua'}: unexpected version {version}")


def main():
    cache = Path(os.environ.get("XDG_CACHE_HOME") or Path.home() / ".cache") / "farmanager"
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("directory", nargs="?", type=Path, default=cache, metavar="DIRECTORY",
                        help=f"where to put {NAME}, default: {cache}")
    parser.add_argument("--archive", type=Path, help=f"already downloaded {NAME}.tar.gz, its hash is verified too")
    args = parser.parse_args()
    directory = args.directory.resolve()
    if len(str(directory).split()) != 1:
        raise RuntimeError(f"{directory}: make does not support spaces in LUA_DIR, choose another DIRECTORY")
    root = directory / NAME
    if not root.exists():
        if args.archive is None and not shutil.which("curl"):
            raise RuntimeError(f"curl is not found. Install it or download {URL} and use --archive")
        prepare(directory, args.archive and args.archive.resolve())
    verify(root)
    print(root / "src")


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, OSError, subprocess.CalledProcessError, tarfile.TarError) as error:
        print(error, file=sys.stderr)
        sys.exit(1)
