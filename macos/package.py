#!/usr/bin/env python3
"""Make a self-contained zip from mac-build/Far.app (run macos/build.sh first).

Usage: python3 macos/package.py OUTPUT.zip

mac-build/Far.app is not modified. ICU and the licenses are added to a copy of it,
then the zip is extracted into a temporary directory and verified there.
"""

import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "mac-build"
PLUGINS = ("align", "arclite", "autowrap", "brackets", "compare", "drawline", "editcase", "emenu",
           "farcmds", "filecase", "hlfviewer", "luamacro", "network", "proclist", "samefolder", "tmppanel")
RESOURCES = ("*.lng", "*.hlf", "*.lua", "*.farconfig", "changelog")
LICENSES = ("FarManager.txt", "ICU.txt", "Lua.txt", "SwiftTerm.txt")
# Anything else would also need its license here, so it is an error
BUNDLED = re.compile(r"libicu(data|i18n|uc)\.\d+\.dylib")
SYSTEM = ("/usr/lib/", "/System/Library/")
DEPENDENCIES = {"LC_LOAD_DYLIB", "LC_LOAD_WEAK_DYLIB", "LC_REEXPORT_DYLIB",
                "LC_LAZY_LOAD_DYLIB", "LC_LOAD_UPWARD_DYLIB"}


def run(*args, **kwargs):
    result = subprocess.run([str(arg) for arg in args], text=True, errors="replace",
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, **kwargs)
    if result.returncode:
        raise RuntimeError(f"Command failed ({result.returncode}): {args}\n{result.stdout}")
    return result.stdout


def check(condition, message):
    if not condition:
        raise RuntimeError(message)


def machos(app):
    for path in sorted(app.rglob("*")):
        if path.is_file() and not path.is_symlink():
            with path.open("rb") as file:
                if file.read(4) in (b"\xcf\xfa\xed\xfe", b"\xca\xfe\xba\xbe"):
                    yield path


class MachO:
    def __init__(self, path):
        self.path = Path(os.path.realpath(path))
        self.dependencies, self.rpaths, self.minos = [], [], (0,)
        command = None
        for line in run("/usr/bin/otool", "-l", self.path).splitlines():
            key, _, value = line.strip().partition(" ")
            value = re.sub(r" \(offset \d+\)$", "", value.strip())
            if key == "cmd":
                command = value
            elif key == "name" and command in DEPENDENCIES:
                self.dependencies.append(value)
            elif key == "path" and command == "LC_RPATH":
                self.rpaths.append(value)
            elif key == "minos" and command == "LC_BUILD_VERSION":
                self.minos = tuple(map(int, value.split(".")))

    def resolve(self, name):
        """The file the dependency refers to or None"""
        candidates = [name]
        if name.startswith("@rpath/"):
            candidates = [rpath.rstrip("/") + name[len("@rpath"):] for rpath in self.rpaths]
        for candidate in candidates:
            if candidate.startswith("@loader_path/"):
                candidate = str(self.path.parent / candidate[len("@loader_path/"):])
            if candidate.startswith("/") and os.path.exists(candidate):
                return Path(os.path.realpath(candidate))
        return None


def inside(path, directory):
    return Path(os.path.realpath(directory)) in path.parents


def bundle_libraries(app):
    """Copy the external libraries into the app. Returns their original paths."""
    frameworks = app / "Contents/Frameworks"
    frameworks.mkdir(exist_ok=True)
    sources = {}
    # What to patch and where its dependencies are to be looked for
    queue = [(path, path) for path in machos(app)]
    while queue:
        target, origin = queue.pop()
        macho = MachO(origin)
        for name in macho.dependencies:
            if name.startswith(SYSTEM):
                continue
            source = macho.resolve(name)
            check(source, f"{target}: cannot find {name}")
            if inside(source, app):
                continue
            base = Path(name).name
            check(BUNDLED.fullmatch(base), f"{target}: unexpected dependency {name}")
            library = frameworks / base
            if base not in sources:
                sources[base] = source
                shutil.copyfile(source, library)
                library.chmod(0o755)
                run("/usr/bin/install_name_tool", "-id", f"@loader_path/{base}", library)
                queue.append((library, source))
            check(sources[base] == source, f"Different copies of {base}: {sources[base]}, {source}")
            run("/usr/bin/install_name_tool", "-change", name,
                "@loader_path/" + os.path.relpath(library, target.parent), target)
        # E. g. the Xcode toolchain
        for rpath in macho.rpaths:
            if rpath.startswith("/") and not (rpath + "/").startswith(SYSTEM):
                run("/usr/bin/install_name_tool", "-delete_rpath", rpath, target)
    return sources


def dependency_licenses():
    """License and notice files of whatever SwiftPM has checked out: {name in the package: source}"""
    result = {}
    for checkout in sorted((BUILD / "app-build/checkouts").glob("*")):
        if not checkout.is_dir():
            continue
        files = [path for path in sorted(checkout.iterdir())
                 if path.is_file() and re.match(r"licen[cs]e|copying|notice", path.name, re.IGNORECASE)]
        check(any(not path.name.lower().startswith("notice") for path in files), f"No license in {checkout}")
        for path in files:
            result[f"{checkout.name}-{path.name}"] = path
    return result


def add_licenses(app, libraries):
    directory = app / "Contents/Resources/Licenses"
    directory.mkdir()
    check(libraries, "ICU is not linked dynamically")
    keg = next(iter(libraries.values())).parent.parent
    icu = [path for path in [keg / "LICENSE", *sorted(keg.glob("share/icu/*/LICENSE"))] if path.is_file()]
    check(icu, f"Cannot find the ICU license in {keg}")
    lua = BUILD / "licenses/Lua.txt"
    check(lua.is_file(), "No Lua license, run plugins/build-mac.py first")
    sources = dict(zip(LICENSES, (ROOT / "LICENSE", icu[0], lua, BUILD / "vendor/SwiftTerm/LICENSE")))
    sources.update(dependency_licenses())
    for name, source in sources.items():
        shutil.copyfile(source, directory / name)
        (directory / name).chmod(0o644)


def set_minimum_system(app):
    """The libraries and Far itself can require a newer system than Info.plist says"""
    path = app / "Contents/Info.plist"
    info = plistlib.loads(path.read_bytes())
    current = tuple(map(int, info["LSMinimumSystemVersion"].split(".")))
    minimum = max([current] + [MachO(i).minos for i in machos(app)])
    info["LSMinimumSystemVersion"] = ".".join(map(str, minimum))
    path.write_bytes(plistlib.dumps(info, sort_keys=False))


def sign(app):
    main = app / "Contents/MacOS/FarApp"
    # Nested code first. Signing the bundle signs its main executable.
    for path in machos(app):
        if path != main:
            run("/usr/bin/codesign", "--force", "--sign", "-", path)
    run("/usr/bin/codesign", "--force", "--sign", "-", app)


def verify(app):
    run("/usr/bin/codesign", "--verify", "--deep", "--strict", app)

    far = app / "Contents/Resources/Far"
    for path in (app / "Contents/MacOS/FarApp", far / "Far"):
        check(os.access(path, os.X_OK), f"{path} is missing or not executable")
    for name in (*LICENSES, *dependency_licenses()):
        path = app / "Contents/Resources/Licenses" / name
        check(path.is_file() and path.stat().st_size, f"{name} is missing")

    resources = [BUILD / path.name for path in BUILD.glob("*.lng")]
    resources += [BUILD / path.name[:-len(".m4")] for path in (ROOT / "far").glob("Far*.hlf.m4")]
    check(any(path.suffix == ".lng" for path in resources), "No language files")
    expected = {path: far / path.name for path in resources}

    libraries = set()
    for folder in PLUGINS:
        source = ROOT / "plugins" / folder
        name = re.search(r"^NAME *= *(\S+)", (source / "makefile_gcc").read_text(), re.MULTILINE).group(1)
        libraries.add(far / "Plugins" / name / f"{name}.so")
        for pattern in RESOURCES:
            for path in source.glob(pattern):
                expected[path] = far / "Plugins" / name / path.name
        # Whatever else build-mac.py has put there. The libraries are patched and signed, so they differ.
        for path in (BUILD / "Plugins" / name).iterdir():
            if path.suffix != ".so":
                expected[path] = far / "Plugins" / name / path.name
    for source, path in expected.items():
        check(path.is_file() and path.read_bytes() == source.read_bytes(), f"{path} is missing or differs")
    actual = set((far / "Plugins").rglob("*.so"))
    check(actual == libraries, f"Wrong set of plugins: {sorted(map(str, actual ^ libraries))}")

    binaries = list(machos(app))
    check(libraries <= set(binaries), "Some plugins are not Mach-O files")
    for path in binaries:
        check(run("/usr/bin/lipo", "-archs", path).split() == ["arm64"], f"{path} is not arm64")
        run("/usr/bin/codesign", "--verify", "--strict", path)
        macho = MachO(path)
        for name in macho.dependencies:
            if not name.startswith(SYSTEM):
                source = macho.resolve(name)
                check(name.startswith("@") and source and inside(source, app),
                      f"{path}: external dependency {name}")
        # The headers come from Homebrew, the library must not
        if path.name == "arclite.so":
            check("/usr/lib/libarchive.2.dylib" in macho.dependencies, f"{path}: the system libarchive is not linked")
        for rpath in macho.rpaths:
            check(rpath.startswith("@") or (rpath + "/").startswith(SYSTEM), f"{path}: external rpath {rpath}")
        print("OK", path.relative_to(app), flush=True)


def smoke_test(app, home):
    home.mkdir()
    output = run(app / "Contents/Resources/Far/Far", "-h", stdin=subprocess.DEVNULL, timeout=60, cwd=home,
                 env={"HOME": str(home), "PATH": "/usr/bin:/bin", "TERM": "xterm-256color", "LANG": "en_US.UTF-8"})
    print(output)
    check("Usage: far [switches]" in output, "Unexpected output of Far -h")


def main():
    if len(sys.argv) != 2:
        raise RuntimeError(__doc__.strip())
    output = Path(sys.argv[1]).resolve()
    check((BUILD / "Far.app").is_dir(), "Run macos/build.sh first")
    with tempfile.TemporaryDirectory() as temp:
        temp = Path(os.path.realpath(temp))
        app = temp / "stage/Far.app"
        run("/usr/bin/ditto", BUILD / "Far.app", app)
        add_licenses(app, bundle_libraries(app))
        set_minimum_system(app)
        sign(app)

        archive = temp / "Far.zip"
        run("/usr/bin/ditto", "-c", "-k", "--sequesterRsrc", "--keepParent", app, archive)
        # So that nothing can be found there by accident
        shutil.rmtree(temp / "stage")

        extracted = temp / "extracted"
        run("/usr/bin/ditto", "-x", "-k", archive, extracted)
        verify(extracted / "Far.app")
        smoke_test(extracted / "Far.app", temp / "home")
        output.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(archive, output)
    print(f"Ready: {output}")


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, OSError, subprocess.TimeoutExpired) as error:
        print(error, file=sys.stderr)
        sys.exit(1)
