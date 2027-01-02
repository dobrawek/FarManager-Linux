#!/usr/bin/env python3
"""Build the original Far entry point on macOS; all artifacts stay in mac-build."""
import concurrent.futures
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import shutil
import json
import fcntl

src = Path(__file__).resolve().parent
out = src.parent / 'mac-build'
obj = out / 'obj'
inc = out / 'include'
boot = inc / 'bootstrap'
for directory in (obj, boot):
    directory.mkdir(parents=True, exist_ok=True)
os.chdir(src)
if sys.platform != 'darwin':
    sys.exit('This build driver requires macOS and Apple clang.')
if not shutil.which('gawk'):
    sys.exit('The original help/version generators require an existing gawk in PATH.')
# Integration authors can invoke targeted checks concurrently; serialize driver runs.
build_lock = (out / 'build.lock').open('a')
fcntl.flock(build_lock, fcntl.LOCK_EX)
progress = out / 'progress.txt'

def run(args, log=None, quiet=False):
    with progress.open('a') as f:
        f.write(shlex.join(map(str, args)) + '\n')
    result = subprocess.run(list(map(str, args)), stdout=subprocess.PIPE, stderr=subprocess.PIPE, env={**os.environ, "TMPDIR": str(out)})
    if log:
        log.write_bytes(result.stdout + result.stderr)
    else:
        if result.stderr:
            print(result.stderr.decode(errors='replace'), end='', file=sys.stderr)
        if result.stdout and not quiet:
            print(result.stdout.decode(errors='replace'), end='')
    return result

for name in ('copyright.inc', 'farversion.inc', 'farlang.templ'):
    target = boot / name
    if not target.exists() or any(p.stat().st_mtime > target.stat().st_mtime for p in (src / (name + '.m4'), src / 'farversion.m4', src / 'vbuild.m4')):
        r = run(['/usr/bin/m4', '-P', '-DFARBIT=ARM64', '-DBUILD_TYPE=', '-DSCM_REVISION=', '-DHOSTTYPE=Unix', name + '.m4'], quiet=True)
        if r.returncode: sys.exit(r.returncode)
        target.write_bytes(r.stdout)
if not (boot / 'lang.inc').exists() or (boot / 'farlang.templ').stat().st_mtime > (boot / 'lang.inc').stat().st_mtime:
    r = run([sys.executable, '../misc/lng/lng.generator.py', '-nc', '-oh', boot, '-ol', out, boot / 'farlang.templ'])
    if r.returncode: sys.exit(r.returncode)

for template in src.glob('Far*.hlf.m4'):
    target = out / template.name.removesuffix('.m4')
    if not target.exists() or any(p.stat().st_mtime > target.stat().st_mtime for p in (template, src / 'farversion.m4', src / 'vbuild.m4', src / 'scripts/mkhlf.awk')):
        intermediate = out / (template.stem + '.preprocessed')
        r = run(['gawk', '-f', 'scripts/mkhlf.awk', template], quiet=True)
        if r.returncode: sys.exit(r.returncode)
        intermediate.write_bytes(r.stdout)
        r = run(['/usr/bin/m4', '-P', '-DFARBIT=ARM64', '-DBUILD_TYPE=', '-DSCM_REVISION=', '-DHOSTTYPE=Unix', intermediate], quiet=True)
        if r.returncode: sys.exit(r.returncode)
        target.write_bytes(r.stdout)

sources = re.search(r'^SRCS = (.*?)(?=\nifeq)', (src / 'makefile_gcc').read_text(), re.M | re.S).group(1).replace('\\', '').split()
# Same Windows-only units excluded by the existing POSIX executable target.
excluded = {'cddrv.cpp', 'eject.cpp', 'elevation.cpp', 'initguid.cpp', 'pipe.cpp', 'platform.com.cpp', 'platform.imports.cpp', 'platform.process.cpp', 'platform.reg.cpp', 'PluginA.cpp'}
sources = [s for s in sources if s not in excluded] + ['platform.terminal.cpp']
common = ['-arch', 'arm64', '-g', '-O0', '-funsigned-char', '-fvisibility=hidden', '-DUNICODE', '-D_UNICODE', '-DNOMINMAX', '-DFAR_USE_INTERNALS', '-DNDEBUG', '-I' + str(inc), '-I/opt/homebrew/opt/icu4c/include', '-MMD', '-MP']
flags = ['-std=c++23', '-stdlib=libc++', '-Wno-unknown-warning-option'] + common + ['-include', 'headers.hpp', '-include', 'memcheck.hpp', '-include', 'disabled_warnings.hpp']

def compile_one(source):
    target = obj / (Path(source).stem + '.o')
    dep = target.with_suffix('.d')
    args = ['/usr/bin/clang++'] + flags
    if source == 'sqlite.c':
        args = ['/usr/bin/clang', '-arch', 'arm64', '-O0', '-g', '-fvisibility=hidden', '-Wno-unknown-warning-option', '-MMD', '-MP']
    command_file = target.with_suffix('.command.json')
    command = args + ['-c', source, '-o', str(target)]
    if target.exists() and dep.exists() and command_file.exists() and json.loads(command_file.read_text()) == command:
        dependencies = shlex.split(dep.read_text().replace('\\\n', ' ').splitlines()[0].split(':', 1)[1])
        if all(Path(p).exists() and Path(p).stat().st_mtime <= target.stat().st_mtime for p in dependencies):
            return True
    r = run(args + ['-c', source, '-o', target], obj / (Path(source).stem + '.log'))
    if not r.returncode:
        command_file.write_text(json.dumps(command))
    print(('OK ' if not r.returncode else 'FAILED ') + source, flush=True)
    return r.returncode == 0

selected = sys.argv[1:] or sources + ['sqlite.c']
with concurrent.futures.ThreadPoolExecutor(max_workers=5) as pool:
    results = list(pool.map(compile_one, selected))
print(f'Compile result: {sum(results)}/{len(results)} selected translation units succeeded.', flush=True)
with progress.open('a') as f:
    f.write(f'Compile result: {sum(results)}/{len(results)} selected translation units succeeded.\n')
    for source, success in zip(selected, results):
        if not success:
            f.write(f'BLOCKER {source}:\n')
            for line in (obj / (Path(source).stem + '.log')).read_text().splitlines():
                if 'error:' in line: f.write(line + '\n')
if not all(results): sys.exit(1)
if sys.argv[1:]: sys.exit(0)
args = ['/usr/bin/clang++', '-arch', 'arm64', '-stdlib=libc++', '-o', out / 'Far'] + [obj / (Path(s).stem + '.o') for s in sources + ['sqlite.c']] + ['-L/opt/homebrew/opt/icu4c/lib', '-licui18n', '-licuuc', '-licudata', '-liconv', '-framework', 'AppKit', '-framework', 'IOKit', '-framework', 'ApplicationServices', '-framework', 'CoreServices']
r = run(args, out / 'link.log')
with progress.open('a') as f:
    f.write(f'Link result: {r.returncode}; diagnostics: {out / "link.log"}\n')
print(f'Ready: {out / "Far"}' if not r.returncode else f'Link failed: see {out / "link.log"}')
sys.exit(r.returncode)
