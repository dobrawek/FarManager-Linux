# Native macOS ARM64 plugins

Run the following command from the repository root.

```sh
python3 plugins/build-mac.py
```

Requires an ARM64 Mac, Python 3, and installed Apple clang++ with C++23 support
and the macOS SDK selected by `xcrun`. No packages are installed. At most two
clang processes run concurrently. Every invocation rebuilds all eleven plugins.
Only native ARM64 macOS is supported. Intel Macs are unsupported and there are
no Intel plans.

The build reads `READY` from `makefile_all_gcc_linux`, adds FARCmds for macOS,
and evaluates each original `makefile_gcc` for its name, sources, export definition, precompiled-header
include, languages, help and other resources. It uses the original shared
sources and POSIX plugin API headers. Windows resources are not compiled.
Windows and Linux makefiles are unchanged. macOS-specific source branches are
guarded by `__APPLE__`.

Libraries are Mach-O ARM64 dylibs named `mac-build/Plugins/NAME/NAME.so` (the
`.so` suffix is required by Far's POSIX plugin loader), alongside the original
resource files. Objects and test executables stay in `mac-build/plugin-obj/NAME`.
This command does not build the Far host.

Every build verifies each actual library using `file` and `nm -gUj`, requires
exactly the exports listed in its original `.def`, loads it with `RTLD_NOW`,
resolves every exported function, and checks its reported GUID, name, author
and version. Resource copies are compared byte for byte. It also runs the
five functional suites for Compare, FileCase, HlfViewer, TmpPanel and FARCmds.
All 11 plugins passed build and load checks on Mac, and all five functional
suites passed with filesystem-dependent skips where applicable.
The per-plugin `verification.txt`, `load-test.log` and `functional-test.log`
retain results, including filesystem-dependent test skips.

On case-insensitive volumes FileCase verifies a case-only alias rename instead
of conflicts between distinct case-only names. TmpPanel tests both panel
spellings without attempting to create two aliased files. Invalid UTF-8 filename
tests are skipped when the filesystem rejects them. Conversion tests and the
other functional checks still run. macOS uses native `fstatat` timestamps,
`renameatx_np(..., RENAME_EXCL)` for non-overwriting renames, and `/usr/bin/open`
for opening files. These are native implementations, not Windows API stubs.

### Available plugins

Align, AutoWrap, Brackets, Compare, DrawLine, EditCase, FARCmds, FileCase,
HlfViewer, SameFolder and TmpPanel are available. The remaining five plugins
`arclite`, `luamacro`, `network`, `proclist` and `emenu` are unavailable.

### FARCmds support and limitations

FARCmds uses the original plugin with a native POSIX backend. The authoritative
command details are in [FARCmdsEng.hlf](farcmds/FARCmdsEng.hlf), under POSIX support.

- Literal file paths do not invoke a shell. Paths support `%VARIABLE%` expansion and quoting. Relative paths use Far's current directory and matching is case sensitive.
- `clip` reads regular files as UTF-8 or BOM-marked UTF-16 in either byte order, up to `MaxDataSize`, through Far's clipboard API. Missing files leave the clipboard unchanged and empty files clear it. OEM codepage detection is unavailable.
- `goto` positions the panel cursor and a trailing `/` enters a directory. Input from a file uses its first line or follows a POSIX symlink. `whereis` searches the current directory, FARHOME and PATH without appending PATHEXT. Windows COM `.lnk` shortcuts and registry App Paths are unavailable.
- Links use Far's link API. Files default to hard links, while directories and `/s` use symlinks. Windows junctions, volume mounts and Windows device paths are unavailable.
- `load` and `unload` use Far's plugin API and require compatible native plugins. Their `<file` input reads a path from the first line and does not execute a command.
- Only command capture for `view`, `edit`, `clip` and `run` invokes `/bin/sh -c`. Execution is synchronous with stdin disconnected. Interactive commands and background capture are unsupported. Windows console aliases are unavailable.
- Capture supports stdout, stderr, merged streams and separate streams. Separate streams open two viewer or editor windows but are merged for clipboard and file output. Unselected streams are discarded. Failed commands report errors while retaining captured output.
- `run` writes only to the explicit destination, rejects symlinks and special files, and overwrites existing regular output files.
- Capture uses private temporary files and modal viewer or editor windows for cleanup. Use Save As to retain edits to captured output.
- Console replay and live echo modes `<<` and `<+` are rejected with a message. Select Hide output or explicit `<>` on POSIX.

These functional suites do not establish full interactive coverage of every plugin.
