#!/usr/bin/env python3
"""Build and verify the POSIX plugins with installed Apple clang++ (no installs).

Run from the repository root: python3 plugins/build-mac.py
Outputs: mac-build/Plugins/NAME/NAME.so; intermediates: mac-build/plugin-obj/.
All builds are fresh, with at most two compiler processes running concurrently.
"""

import concurrent.futures
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys

PLUGINS = Path(__file__).resolve().parent
ROOT = PLUGINS.parent
BUILD = ROOT / "mac-build"


def run(args, *, cwd=ROOT, input=None, log=None):
    result = subprocess.run([str(arg) for arg in args], cwd=cwd, input=input,
                            text=True, errors="backslashreplace", stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                            env={key: value for key, value in os.environ.items()
                                 if key not in {"MAKEFLAGS", "MFLAGS", "MAKEOVERRIDES", "MAKEFILES"}})
    if log is not None:
        log.write_text(result.stdout + result.stderr)
    if result.returncode:
        raise RuntimeError(f"Command failed: {args}\n{result.stdout}{result.stderr}")
    return result.stdout.strip()


def metadata(directory):
    # Evaluate the real makefiles, but invoke only this inert metadata target.
    # Disable dependency generation so make cannot compile Windows objects.
    keys = ("NAME", "SRCS", "DEF", "DOCS", "PRECOMPILED_HEADER")
    query = "include makefile_gcc\n" + "".join(
        f"$(info META_{key}=$({key}))\n" for key in keys)
    query += ".PHONY: mac_metadata\nmac_metadata: ; @:\n"
    output = run(["/usr/bin/make", "-rR", "-s", "-f", "-", "DISABLEAUTODEPS=1",
                  "CLANG=1", "ARM=1", "DIRBIT=64", "HOST_TYPE=Unix", "NO_LTO=1",
                  "mac_metadata"], cwd=directory, input=query)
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


def build_plugin(folder, compiler, sdk):
    directory = PLUGINS / folder
    meta = metadata(directory)
    name = meta["NAME"]
    objdir = BUILD / "plugin-obj" / name
    dest = BUILD / "Plugins" / name
    objdir.mkdir(parents=True, exist_ok=True)
    dest.mkdir(parents=True, exist_ok=True)
    includes = [PLUGINS / "common/posix", PLUGINS / "common/unicode",
                PLUGINS / "common", ROOT / "far/common", ROOT / "far/thirdparty/fmt", directory]
    flags = ["-isysroot", sdk, "-std=c++23", "-arch", "arm64", "-stdlib=libc++", "-O2", "-fPIC",
             "-funsigned-char", "-DUNICODE", "-D_UNICODE", "-DNOMINMAX",
             "-DWIN32_LEAN_AND_MEAN"]
    for path in includes:
        flags += ["-I", str(path)]
    pch = ["-include", str(directory / (meta["PRECOMPILED_HEADER"] + ".hpp"))] if meta.get("PRECOMPILED_HEADER") else []
    objects = []
    for source in meta["SRCS"].split():
        obj = objdir / (source + ".o")
        obj.parent.mkdir(parents=True, exist_ok=True)
        run([compiler, *flags, *pch, "-c", directory / source, "-o", obj])
        objects.append(obj)
    exports = exports_from(directory / meta["DEF"])
    export_file = objdir / "exports.txt"
    export_file.write_text("".join(f"_{symbol}\n" for symbol in exports))
    library = dest / f"{name}.so"
    run([compiler, "-isysroot", sdk, "-arch", "arm64", "-dynamiclib", *objects,
         "-Xlinker", "-exported_symbols_list", "-Xlinker", export_file,
         "-Wl,-undefined,error", f"-Wl,-install_name,@rpath/{name}.so", "-o", library])
    docs = meta["DOCS"].split()
    for doc in docs:
        shutil.copy2(directory / doc, dest / Path(doc).name)
    description = run(["/usr/bin/file", library])
    if "Mach-O 64-bit dynamically linked shared library arm64" not in description:
        raise RuntimeError(description)
    symbols = run(["/usr/bin/nm", "-gUj", library])
    (objdir / "verification.txt").write_text(description + "\n\nnm -gUj:\n" + symbols + "\n")
    actual = set(symbols.splitlines())
    expected = {"_" + symbol for symbol in exports}
    if actual != expected:
        raise RuntimeError(f"{name}: exports differ: missing {expected - actual}, extra {actual - expected}")
    test = objdir / "plugin_load_test"
    run([compiler, *flags, PLUGINS / "common/posix/plugin_load_test.cpp", "-o", test])
    run([test, library, *exports], log=objdir / "load-test.log")
    functional = directory / "posix_test.cpp"
    if functional.exists():
        test = objdir / "posix_test"
        run([compiler, *flags, functional, "-o", test])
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
    if "farcmds" not in folders:
        folders.append("farcmds")
    for folder in ("compare", "filecase", "hlfviewer", "tmppanel", "farcmds"):
        if folder not in folders or not (PLUGINS / folder / "posix_test.cpp").is_file():
            raise RuntimeError(f"{folder}: functional tests are required")
    with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
        futures = [pool.submit(build_plugin, folder, compiler, sdk) for folder in folders]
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
