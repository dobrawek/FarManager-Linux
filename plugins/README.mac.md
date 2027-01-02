# Native macOS ARM64 plugins

Run the following command from the repository root.

```sh
python3 plugins/build-mac.py
```

Requires an ARM64 Mac, Python 3, and installed Apple clang++ with C++23 support
and the macOS SDK selected by `xcrun`. No packages are installed. At most two
clang processes run concurrently. Every invocation rebuilds all ten plugins.

The build reads `READY` from `makefile_all_gcc_linux` and evaluates each original
`makefile_gcc` for its name, sources, export definition, precompiled-header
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
existing functional suites for Compare, FileCase, HlfViewer and TmpPanel.
The per-plugin `verification.txt`, `load-test.log` and `functional-test.log`
retain results, including filesystem-dependent test skips.

On case-insensitive volumes FileCase verifies a case-only alias rename instead
of conflicts between distinct case-only names. TmpPanel tests both panel
spellings without attempting to create two aliased files. Invalid UTF-8 filename
tests are skipped when the filesystem rejects them. Conversion tests and the
other functional checks still run. macOS uses native `fstatat` timestamps,
`renameatx_np(..., RENAME_EXCL)` for non-overwriting renames, and `/usr/bin/open`
for opening files. These are native implementations, not Windows API stubs.
