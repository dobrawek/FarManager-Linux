# Native Linux build (work in progress)

[Polski](README.linux-PL.md)

**There is no runnable Far Manager for Linux yet.** This build compiles the original sources
from `SRCS` in `makefile_gcc` with the native GCC, file by file, to drive the port.
It does not link Far. The Windows build is not affected.

Requirements: x86_64 Linux, glibc with `statx`, `renameat2` and `fchmodat` without following links, mounted `/proc`, GCC 14+, GNU make 4+, m4, gawk, python3, binutils.

Tested only with glibc 2.43 and GCC 15.2.0: compilation of the ported units and their unit tests, not Far itself. The minimum glibc version is not known, other C libraries have not been tested.

Run in the `far` directory:

| Command | Action |
| --- | --- |
| `make -f makefile_gcc_linux -j8 check` | Compile the units that are already ported and verify that they are non-empty ELF objects, then run `test`. Must succeed. |
| `make -f makefile_gcc_linux -j8 test` | Link the original units from `TEST_SRCS` with a Catch2 runner (`testing_native.cpp`) and run their unit tests. Must succeed. |
| `make -f makefile_gcc_linux -j8 status` | Try all the units, print a summary and the first error of each failed one. |
| `make -f makefile_gcc_linux main` | Compile the original `main.cpp`. Must succeed. |
| `make -f makefile_gcc_linux -j8 -k` | Compile everything. |
| `make -f makefile_gcc_linux clean` | Clean. |

Everything except `check`, `test`, `main` and `clean` currently **fails, and that is expected**: the exit code is non-zero
until every unit compiles. The output goes to `Release.64.linux.gcc`.

Rules:
- Do not add stubs to make a file compile. A missing implementation must remain an error.
- `platform.sdk/sdk_posix.h` is only for data types and constants that Far itself stores or exposes to plugins, not for API functions.
- `wchar_t` is 32-bit. `-fshort-wchar` is not an option: it is not compatible with libstdc++ and glibc.
- When a unit starts to compile, add it to `READY_SRCS` in `makefile_gcc_linux`. When its tests can be linked, add it to `TEST_SRCS`.

`os::fs` (`platform.fs.hpp`) on Linux:
- Whatever is declared is implemented. What is not ported is under `_WIN32`, so its usage is a compilation error.
- The error code is in `errno`. Unsupported parameters fail with `ENOTSUP`. Only the share mode (there are no mandatory locks) and pure hints have no effect.
- `CREATE_ALWAYS` and `TRUNCATE_EXISTING` require write access (append is not enough). After a failed `SetPointer` all reads, writes and `SetEnd` fail until the next successful absolute one.
- A trailing slash is passed to the system: `name/` is a directory or the target of a link to it, never a file or the link itself. Neither `delete_file` nor `remove_directory` removes `link/`. `move_file` to `name/` moves into that directory.
- Invalid UTF-8 bytes in names are mapped to U+DC80 - U+DCFF and back.
- `FILE_ATTRIBUTE_READONLY` means no write permissions, `FILE_ATTRIBUTE_HIDDEN` - a leading dot, `FILE_ATTRIBUTE_REPARSE_POINT` - a symlink.
- Creation time can be read, but not set.
- `copy_file` copies the contents, permissions (subject to `umask`, new files only) and the access and modification times of regular files. Holes are written as zeros. Flags are not supported.
  - An existing file is replaced with a complete copy, never rewritten: after an error, cancellation or exception it is intact. Links to it stay links. Its other hard links keep the old contents. Only `PROGRESS_STOP` replaces it with an incomplete copy.
  - The replacement keeps the owner, permissions, ACL and `user.*` attributes of the existing file. If that is not possible, or if files cannot be created in its directory, it is an error.
  - If the destination is moved or replaced during the copying, it is `EBUSY` and nothing is overwritten. A killed process can leave `.far-*.tmp` next to an existing file, or an incomplete new one.

Paths (`pathmix`, `cvtname`) on Linux:
- The only separator is `/`. `\` and `:` are ordinary characters, there are no drives, UNC paths or `\\?\` prefixes. An absolute path is `root_type::posix`.
- `/` is never cut to an empty string and is preserved by `path::join`.
- A plugin prefix is everything before the first `:`, unless there is a `/` in it: `far:config` is a prefix, `/tmp/a:b`, `dir/a:b` and `./a:b` are paths. `a:b` is a prefix, use `./a:b` for a file.
- `ConvertNameToFull` removes `dir/..` only if `dir` is a real directory and the system can look up `dir/..` at that moment. `link/..`, `missing/..` and `..` after a directory without the search permission are left as is, so a path that cannot be looked up does not become valid. The same applies to `.` at the end. The trailing slash is preserved. Concurrent or later changes in the file system can make the result differ from the source.
- `equal_paths` compares the actual case, `/tmp/A` and `/tmp/a` are different directories. So far only the panel and command line directories and the profile paths use it.
- `ConvertNameToReal` resolves links. The part that does not exist is appended as is.
- There are no short names: `ConvertNameToShort` and `ConvertNameToLong` return the source name.
- Not ported: `ConvertNameToUNC` (a linker error), `kernel_path` and `get_volume_drive` (compilation errors). `unique_name` is ported, but needs `datetime`, which is not, so it cannot be linked or tested yet.

Directories (`dirmix`) on Linux:
- `FarChDir` requires the permissions to both list and search the directory. The path through a link is preserved, but `..` after a link is the parent of its target. After a failure the current directory stays the same and the reason is in `errno`. Same as in Windows, this is the directory of Far itself, not of the process.
- There are no per-drive current directories and no connection to network resources: the system mounts them.
- `TestFolder`: a missing object or a broken link is `TSTFLD_NOTFOUND`, a file is `TSTFLD_ERROR`, insufficient permissions are `TSTFLD_NOTACCESS`, even if that is a parent directory.
- The current directory is validated every time, even if the path is the same: it can be deleted or replaced by something else.
- `CutToExistingParent` returns only directories or links to them, never files.
- `/` in the panel settings is the root directory, not the directory of Far. If the folder is not a directory, the panel starts in the closest existing parent.
- `CreatePath` follows links to directories, but never replaces anything: a file or a broken link in the way is an error.
- The tests cover `TestFolder`, `CutToExistingParent` and the code that `FarChDir` and `CreatePath` call (`change_directory`, `create_path`). The console notification and `TreeList::AddTreeName` are compiled, but cannot be linked or tested until `interf`, `console` and `treelist` are ported.
- Not ported: `drivemix`. `drives_set` can contain only the letters A - Z, and an empty set would silently disable the drive menu and the search on all drives. Linux mount points need a different type there and in the code that uses it.

User interface and settings on Linux:
- Dialogs, menus, edit controls, filters, highlighting, history, macros, the plugin manager and the databases compile, but there is no terminal backend (`console`, `interf`, `keyboard`) yet, so none of them can be run.
- The tests cover the edit controls, `use_forward_slashes`, `open_stream`, `copy_file` and the hotkey reservation in menus. `configdb`, `fnparse`, `hilight`, `map_file`, `plugins` and `sqlitedb` are only compiled: their tests cannot be linked until `console`, `log` and others are ported.
- The double click time is 500 ms, the default one in Windows: terminals do not expose it.
- Key codes have only 16 bits for a character, so characters above U+FFFF cannot be keys yet. In the highlighting settings they are stored in `Mark`, and the legacy `MarkChar` is 0.
- The `S` modifier of list files (`!@S!`) does not change `\`: it is a part of the name.
- Plugin adapters are `Adapters/*.so`.

Plugins on Linux. Run in the `plugins` directory:

| Command | Action |
| --- | --- |
| `make -f makefile_all_gcc_linux -j8 check` | Build the plugins that are already ported and verify that each `.so` exports the same functions as the DLL, loads with all the symbols resolved and returns the right metadata from `GetGlobalInfoW`. Must succeed. |
| `make -f makefile_all_gcc_linux status` | Rebuild all the plugins from `makefile_all_gcc`, print the first error of each failed one. Fails until all of them are ported. |
| `make -f makefile_all_gcc_linux clean` | Remove the files made by this build. Anything else in the output directories is kept. |

- The names, sources, `.def` files and docs come from the original `makefile_gcc` of each plugin. One plugin: `make -C align -f ../makefile_gcc_linux`. The output goes to `<plugin>/Release.64.linux.gcc`.
- Built, 6 of 16: `align`, `autowrap`, `brackets`, `drawline`, `editcase`, `samefolder`. There is no Linux Far to run them in yet, so nothing beyond loading and the metadata has been tested.
- The output directory is fixed. Accepted command line variables: `CC`, `CXX`, `GCC_PREFIX`, `DEBUG`, `USERC`, `USERCPP`. All others are errors, as well as `-e`, `-i` and `-t`.
- Not ported, 10 of 16: `arclite`, `compare`, `emenu`, `farcmds`, `filecase`, `hlfviewer`, `luamacro`, `network`, `proclist`, `tmppanel`.
- `plugins/common/posix/windows.h` has only the types and string functions used by the ported plugins. The no stubs rule applies there too. Comparison is ordinal, not linguistic.
- Link with `-z defs`: an API that is not ported is a build error.

Startup (`main.cpp`) on Linux:
- It compiles, but cannot be linked or run yet: much of what it calls is in the units that are not ported, e.g. `console`, `interf`, `treelist`, `exception_handler`.
- The arguments are read from `/proc/self/cmdline`: they can be needed before `main()`.
- Only `-` starts a switch: `/` starts a path. Use `./-name` for names that start with `-`.
- Default profile: `$XDG_CONFIG_HOME/Far Manager/Profile` (`~/.config`), local profile: `$XDG_STATE_HOME/Far Manager/Profile` (`~/.local/state`). Missing directories are created with the default permissions (`umask`), not with 0700 recommended by the XDG specification. The tests create them in the same way as `InitProfile`, but `InitProfile` itself cannot be run yet.
- `%NAME%` is expanded in the same way as in Windows, but the names are case-sensitive.
- Not applicable, Windows only: SEH and vectored handlers, CRT reports and the invalid parameter handler, `SetErrorMode`, the low-fragmentation heap, `RegisterApplicationRestart`, `SetConsoleKeyShortcuts`.
- Not ported yet: crash handling, i.e. fatal signals (`unhandled_exception_filter`), `abort()` (`signal_handler`), `new_handler`, `restore_system_exception_handler`. `main.cpp` still uses all of them, so they will be linker errors until they are implemented.
