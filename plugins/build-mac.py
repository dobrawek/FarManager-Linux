#!/usr/bin/env python3
"""Build and verify the POSIX plugins with installed Apple clang++ (no installs).

Run from the repository root:
    export LUA_DIR="$(python3 plugins/prepare-lua.py)"
    python3 plugins/build-mac.py
LUA_DIR is the "src" directory of the original Lua 5.1.5, luamacro needs it. Nothing is downloaded here.
arclite needs archive.h and archive_entry.h from Homebrew libarchive or from a directory in CPATH.
Only the headers: the library is always the one from the system.
Outputs: mac-build/Plugins/NAME/NAME.so; intermediates: mac-build/plugin-obj/.
All builds are fresh, with at most two compiler processes running concurrently.
"""

import concurrent.futures
import os
from pathlib import Path
import platform
import re
import shlex
import shutil
import subprocess
import sys

PLUGINS = Path(__file__).resolve().parent
ROOT = PLUGINS.parent
BUILD = ROOT / "mac-build"
SYSTEM = ("/usr/lib/", "/System/Library/")
SYSTEM_LIBARCHIVE = "/usr/lib/libarchive.2.dylib"


def run(args, *, cwd=ROOT, input=None, log=None):
    # LIBRARY_PATH works as -L and could replace the system libraries
    result = subprocess.run([str(arg) for arg in args], cwd=cwd, input=input,
                            text=True, errors="backslashreplace", stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                            env={key: value for key, value in os.environ.items()
                                 if key not in {"MAKEFLAGS", "MFLAGS", "MAKEOVERRIDES", "MAKEFILES", "LIBRARY_PATH"}})
    if log is not None:
        log.write_text(result.stdout + result.stderr)
    if result.returncode:
        raise RuntimeError(f"Command failed: {args}\n{result.stdout}{result.stderr}")
    return result.stdout.strip()


def lua_variables():
    # The same names as in makefile_gcc_linux
    hint = 'Run: export LUA_DIR="$(python3 plugins/prepare-lua.py)"'
    value = os.environ.get("LUA_DIR", "")
    directory = Path(value).resolve()
    if not value or not all((directory / name).is_file() for name in ("lua.h", "lapi.c")):
        raise RuntimeError(f'LUA_DIR="{value}" is not the "src" directory of Lua 5.1.5, luamacro needs it. {hint}')
    if len(str(directory).split()) != 1:
        raise RuntimeError(f'LUA_DIR="{directory}": spaces are not supported')
    lua = next(filter(None, map(shutil.which, (str(directory / "lua"), "lua5.1", "luajit"))), None)
    if not lua:
        raise RuntimeError(f"The Lua 5.1 interpreter is not found. {hint}")
    return f"LUA_DIR = {directory}\nLUA = {lua}\n"


def libarchive_includes():
    # The SDK has libarchive.tbd, but not the headers
    candidates = [Path("/opt/homebrew/opt/libarchive/include")]
    candidates += [Path(entry).resolve() for entry in os.environ.get("CPATH", "").split(":") if entry]
    for directory in candidates:
        if all((directory / name).is_file() for name in ("archive.h", "archive_entry.h")):
            return ["-I", str(directory)]
    raise RuntimeError("arclite: archive.h and archive_entry.h are not found. "
                       "Install Homebrew libarchive or add their directory to CPATH")


def check_dependencies(name, library):
    # The first line is the file itself
    dependencies = [line.split(" (", 1)[0].strip() for line in run(["/usr/bin/otool", "-L", library]).splitlines()[1:]]
    external = [path for path in dependencies if path != f"@rpath/{name}.so" and not path.startswith(SYSTEM)]
    if external:
        raise RuntimeError(f"{name}: not system libraries: {external}")
    if name == "arclite" and SYSTEM_LIBARCHIVE not in dependencies:
        raise RuntimeError(f"{name}: {SYSTEM_LIBARCHIVE} is not linked: {dependencies}")


def make(directory, query, *targets):
    # See makefile_gcc_linux about FAR_POSIX and the rest of the contract.
    # BUILD: arclite includes the real rules only with it.
    # Disable dependency generation so make cannot compile Windows objects.
    return run(["/usr/bin/make", "-rR", "-s", "-f", "-", "DISABLEAUTODEPS=1",
                "CLANG=1", "ARM=1", "DIRBIT=64", "HOST_TYPE=Unix", "NO_LTO=1",
                "FAR_POSIX=1", "BUILD=1", *targets], cwd=directory,
               input=f"POSIX_LIBS =\nPOSIX_GENERATED =\n{lua_variables()}include makefile_gcc\n.DELETE_ON_ERROR:\n{query}")


def metadata(directory):
    # Evaluate the real makefiles, but invoke only this inert metadata target.
    keys = ("NAME", "SRCS", "DEF", "DOCS", "PRECOMPILED_HEADER", "USERC", "USERCPP", "POSIX_LIBS", "POSIX_GENERATED")
    query = "".join(f"$(info META_{key}=$({key}))\n" for key in keys)
    query += ".PHONY: mac_metadata\nmac_metadata: ; @:\n"
    output = make(directory, query, "mac_metadata")
    values = dict(line[5:].split("=", 1) for line in output.splitlines()
                  if line.startswith("META_"))
    if any(not values.get(key) for key in keys[:4]):
        raise RuntimeError(f"Incomplete metadata for {directory}: {output}")
    return values


def exports_from(path):
    exports = []
    active = False
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        line = line.split(";", 1)[0].strip()
        if line == "EXPORTS":
            active = True
        elif active and line:
            exports.append(line.split()[0].split("=", 1)[0])
    if not exports:
        raise RuntimeError(f"No exports in {path}")
    return exports


def build_plugin(folder, compiler, c_compiler, sdk):
    directory = PLUGINS / folder
    meta = metadata(directory)
    name = meta["NAME"]
    objdir = BUILD / "plugin-obj" / name
    dest = BUILD / "Plugins" / name
    objdir.mkdir(parents=True, exist_ok=True)
    dest.mkdir(parents=True, exist_ok=True)
    if meta["POSIX_GENERATED"]:
        make(directory, "", *meta["POSIX_GENERATED"].split())
    libs = shlex.split(meta["POSIX_LIBS"])
    includes = [PLUGINS / "common/posix", PLUGINS / "common/unicode",
                PLUGINS / "common", ROOT / "far/common", ROOT / "far/thirdparty/fmt", directory]
    c_flags = ["-isysroot", sdk, "-arch", "arm64", "-O2", "-fPIC",
               "-funsigned-char", "-DUNICODE", "-D_UNICODE", "-DNOMINMAX",
               "-DWIN32_LEAN_AND_MEAN"]
    # Before common/posix: luamacro has its own windows.h for C.
    # The paths can be relative to the directory of the plugin.
    c_flags += shlex.split(meta["USERC"])
    for path in includes:
        c_flags += ["-I", str(path)]
    if folder == "arclite":
        c_flags += libarchive_includes()
    flags = ["-std=c++23", "-stdlib=libc++", *c_flags, *shlex.split(meta["USERCPP"])]
    pch = ["-include", str(directory / (meta["PRECOMPILED_HEADER"] + ".hpp"))] if meta.get("PRECOMPILED_HEADER") else []
    objects = []
    for source in meta["SRCS"].split():
        obj = objdir / (source + ".o")
        obj.parent.mkdir(parents=True, exist_ok=True)
        command = [c_compiler, *c_flags] if source.endswith(".c") else [compiler, *flags, *pch]
        run([*command, "-c", directory / source, "-o", obj], cwd=directory)
        objects.append(obj)
    exports = exports_from(directory / meta["DEF"])
    export_file = objdir / "exports.txt"
    export_file.write_text("".join(f"_{symbol}\n" for symbol in exports))
    library = dest / f"{name}.so"
    run([compiler, "-isysroot", sdk, "-arch", "arm64", "-dynamiclib", *objects,
         "-Xlinker", "-exported_symbols_list", "-Xlinker", export_file,
         "-Wl,-undefined,error", f"-Wl,-install_name,@rpath/{name}.so", *libs, "-o", library],
        cwd=directory)
    docs = meta["DOCS"].split()
    for doc in docs:
        shutil.copy2(directory / doc, dest / Path(doc).name)
    description = run(["/usr/bin/file", library])
    if "Mach-O 64-bit dynamically linked shared library arm64" not in description:
        raise RuntimeError(description)
    check_dependencies(name, library)
    symbols = run(["/usr/bin/nm", "-gUj", library])
    (objdir / "verification.txt").write_text(description + "\n\nnm -gUj:\n" + symbols + "\n")
    actual = set(symbols.splitlines())
    expected = {"_" + symbol for symbol in exports}
    if actual != expected:
        raise RuntimeError(f"{name}: exports differ: missing {expected - actual}, extra {actual - expected}")
    test = objdir / "plugin_load_test"
    run([compiler, *flags, PLUGINS / "common/posix/plugin_load_test.cpp", "-o", test], cwd=directory)
    run([test, library, *exports], log=objdir / "load-test.log")
    functional = directory / "posix_test.cpp"
    if functional.exists():
        test = objdir / "posix_test"
        run([compiler, *flags, functional, *libs, "-o", test], cwd=directory)
        run([test, library, objdir], log=objdir / "functional-test.log")
    for doc in docs:
        if (directory / doc).read_bytes() != (dest / Path(doc).name).read_bytes():
            raise RuntimeError(f"{name}: resource copy differs: {doc}")
    print(f"{name}: Mach-O arm64; {len(exports)} exports; {len(docs)} resources; "
          f"load test passed" + ("; functional test passed" if functional.exists() else ""), flush=True)


def main():
    if platform.system() != "Darwin" or platform.machine() != "arm64":
        raise RuntimeError("Run this native build on an ARM64 Mac")
    compiler = run(["/usr/bin/xcrun", "--find", "clang++"])
    c_compiler = run(["/usr/bin/xcrun", "--find", "clang"])
    sdk = run(["/usr/bin/xcrun", "--sdk", "macosx", "--show-sdk-path"])
    version = run([compiler, "--version"])
    if "Apple clang" not in version:
        raise RuntimeError(f"Expected installed Apple clang++: {version}")
    print(version.splitlines()[0], flush=True)
    # READY is deliberately read from the Linux regression list, not duplicated.
    makefile = (PLUGINS / "makefile_all_gcc_linux").read_text().replace("\\\n", " ")
    match = re.search(r"^override READY\s*:=\s*([^\n]+)", makefile, re.MULTILINE)
    if not match:
        raise RuntimeError("Cannot find READY in makefile_all_gcc_linux")
    folders = match.group(1).split()
    for folder in ("arclite", "compare", "emenu", "farcmds", "filecase", "hlfviewer",
                   "luamacro", "network", "proclist", "tmppanel"):
        if folder not in folders or not (PLUGINS / folder / "posix_test.cpp").is_file():
            raise RuntimeError(f"{folder}: functional tests are required")
    lua_variables()  # Report a wrong LUA_DIR once
    # macos/package.py needs it: Lua becomes a part of luamacro
    lua_license = BUILD / "licenses/Lua.txt"
    lua_license.parent.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(Path(os.environ["LUA_DIR"]).resolve().parent / "COPYRIGHT", lua_license)
    with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
        futures = [pool.submit(build_plugin, folder, compiler, c_compiler, sdk) for folder in folders]
        errors = []
        for future in futures:
            try:
                future.result()
            except (RuntimeError, OSError) as error:
                errors.append(str(error))
        if errors:
            raise RuntimeError("\n".join(errors))
    print(f"Verified {len(folders)} plugins in {BUILD / 'Plugins'}")


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, OSError) as error:
        print(error, file=sys.stderr)
        sys.exit(1)
