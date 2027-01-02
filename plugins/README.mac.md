# Native macOS ARM64 plugins

Run the following commands from the repository root.

```sh
brew install libarchive
LUA_DIR=$(python3 plugins/prepare-lua.py)
export LUA_DIR
python3 plugins/build-mac.py
```

Requires an ARM64 Mac, Python 3, and installed Apple clang++ with C++23 support
and the macOS SDK selected by `xcrun`. The build driver downloads and installs
nothing. At most two clang processes run concurrently. Every invocation rebuilds
all the plugins. Only native ARM64 macOS is supported. Intel Macs are unsupported
and there are no Intel plans.

`prepare-lua.py` downloads the original Lua 5.1.5 with `curl`, verifies its
SHA-256 and builds an interpreter with `cc`. It keeps the result in
`~/.cache/farmanager` or under `XDG_CACHE_HOME`. LuaMacro needs `LUA_DIR` to point
to the printed `src` directory. The path cannot contain spaces.

ArcLite needs `archive.h` and `archive_entry.h`, which the macOS SDK does not
provide. The driver looks for them in `/opt/homebrew/opt/libarchive/include` and
then in the directories from `CPATH`. Only these headers come from Homebrew. The
plugin must link to the system `/usr/lib/libarchive.2.dylib`, and the driver
rejects any plugin that depends on a library outside the system.

The build reads `READY` from `makefile_all_gcc_linux` and evaluates each original `makefile_gcc` for its name, sources, export definition, precompiled-header
include, languages, help and other resources. It uses the original shared
sources and POSIX plugin API headers. Windows resources are not compiled.
The original Windows versions of the plugins remain in the tree. macOS-specific
source branches are guarded by `__APPLE__`.

Libraries are Mach-O ARM64 dylibs named `mac-build/Plugins/NAME/NAME.so` (the
`.so` suffix is required by Far's POSIX plugin loader), alongside the original
resource files. Objects and test executables stay in `mac-build/plugin-obj/NAME`.
This command does not build the Far host.

Every build verifies each actual library using `file` and `nm -gUj`, requires
exactly the exports listed in its original `.def`, loads it with `RTLD_NOW`,
resolves every exported function, and checks its reported GUID, name, author
and version. Resource copies are compared byte for byte. It also runs the
functional suites and requires one for ArcLite, Compare, EMenu, FARCmds,
FileCase, HlfViewer, LuaMacro, Network, ProcList and TmpPanel. The suites for
Compare, FARCmds, FileCase, HlfViewer, LuaMacro and TmpPanel have passed on Mac
with filesystem-dependent skips where applicable. A Lua macro has also been run
with F9 in Far. ArcLite has been used in Far to open a ZIP, extract from it with
F5, create a ZIP and add a file to it. The CRC and contents of the files in the
new ZIP were checked independently. No functional suite result is recorded here
yet for ArcLite, EMenu, Network and ProcList.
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

The build covers Align, ArcLite, AutoWrap, Brackets, Compare, DrawLine, EditCase,
EMenu, FARCmds, FileCase, HlfViewer, LuaMacro, Network, ProcList, SameFolder and
TmpPanel. The native versions of the plugins described below do not offer
everything the Windows versions do.

### ArcLite and LuaMacro

- ArcLite uses the libarchive supplied with macOS instead of `7z.dll`. The formats and options depend on that library and differ from Windows. Windows 7-Zip libraries cannot be loaded, self-extracting Windows archives cannot be created and file names inside archives cannot be encrypted.
- An ArcLite update writes a new archive. If something cannot be copied without loss, such as encrypted items or ZIP comments, the update is refused and the old archive stays intact.
- To try ArcLite, type the commands below in Far's command line. They create a ZIP, add a second file and open the archive in the panel, where F5 extracts the selected files.

  ```text
  arc:c -t:zip out.zip first.txt
  arc:u out.zip second.txt
  arc:out.zip
  ```

- LuaMacro is the original plugin adapted to POSIX. It includes its LuaFar and the original Lua 5.1.5 in one library. For a quick check, type `lua:far.Message("OK")` in Far's command line and press Enter. A message box with `OK` should appear.
- LuaJIT and its `ffi` library are unavailable. So are `win.ShellExecute`, `win.GetRegKey`, `win.SetRegKey` and `win.GetConsoleScreenBufferInfo`.
- Macros that rely on Windows paths, programs or DLLs need changes. Binary Lua modules are not supported, even as native `.so` files, because the plugin does not export the Lua C API.

### EMenu support and limitations

The command names are in [EMenuEng.hlf](emenu/EMenuEng.hlf), under POSIX support.

- The plugin shows a text menu of its own commands. It can open files, show them in Finder or Quick Look, copy files or their paths, move them to Trash, start a rename in Far, show information and properties, and eject volumes mounted in `/Volumes`.
- External tools receive file names as separate arguments and never through a shell. A command is disabled if its tool is not found in `PATH`.
- Cut is unavailable because Finder moves files on paste. The GUI menu, pasting files, "Open with", "Send to" and commands added by other applications are also unavailable.
- Files inside plugin panels such as archives are not supported.

### Network support and limitations

The accepted names are in [NetEng.hlf](network/NetEng.hlf), under POSIX support.

- The plugin lists network file systems that macOS has already mounted, grouped by server. It builds the list from the local mount table.
- Enter opens the mount point, F4 adds the selected items to Favorites and F8 unmounts shares. macOS decides whether the current user may unmount. If a share is busy, the plugin asks before forcing it.
- It does not scan the network, connect to servers, mount shares, or ask for and store passwords. User names from mount sources are not shown.
- Mapping to drive letters, printers and the list of computers in the local network are unavailable.

### ProcList support and limitations

The supported counters are in [ProcEng.hlf](proclist/ProcEng.hlf), under Linux and macOS.

- Only local processes are available. Counters that the system does not disclose, for example for processes of other users, are left empty.
- F8 sends `SIGKILL` after checking that the PID still belongs to the same process. Shift+F1 and Shift+F2 change the nice value. Both are subject to the permissions of the current user.
- Process details can include open file descriptors, executable mappings and the names of environment variables. The values of environment variables are never shown.
- Common forms of passwords and tokens in command lines are masked. This cannot recognize all of them, so check the output before sharing it.
- Remote computers, window titles, switching to a window, GDI and USER objects, and file versions are unavailable. Some performance counters are not supported on macOS.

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
