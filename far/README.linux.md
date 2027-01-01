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
- Paths use `/`. `path::separator` and the rest of `pathmix` are still Windows-only.
- A trailing slash is passed to the system: `name/` is a directory or the target of a link to it, never a file or the link itself. Neither `delete_file` nor `remove_directory` removes `link/`. `move_file` to `name/` moves into that directory.
- Invalid UTF-8 bytes in names are mapped to U+DC80 - U+DCFF and back.
- `FILE_ATTRIBUTE_READONLY` means no write permissions, `FILE_ATTRIBUTE_HIDDEN` - a leading dot, `FILE_ATTRIBUTE_REPARSE_POINT` - a symlink.
- Creation time can be read, but not set.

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
- It compiles, but cannot be linked or run yet: most of what it calls is in the units that are not ported, e.g. `console`, `configdb`, `plugins`, `pathmix`, `exception_handler`.
- The arguments are read from `/proc/self/cmdline`: they can be needed before `main()`.
- Only `-` starts a switch: `/` starts a path. Use `./-name` for names that start with `-`.
- A relative path with `:`, e.g. `dir/a:b`, is still taken for a plugin prefix (`GetPluginPrefixPath` in `pathmix`). Absolute paths are not affected.
- Default profile: `$XDG_CONFIG_HOME/Far Manager/Profile` (`~/.config`), local profile: `$XDG_STATE_HOME/Far Manager/Profile` (`~/.local/state`). They will be usable only after `path::separator` is ported.
- `%NAME%` is expanded in the same way as in Windows, but the names are case-sensitive.
- Not applicable, Windows only: SEH and vectored handlers, CRT reports and the invalid parameter handler, `SetErrorMode`, the low-fragmentation heap, `RegisterApplicationRestart`, `SetConsoleKeyShortcuts`.
- Not ported yet: crash handling, i.e. fatal signals (`unhandled_exception_filter`), `abort()` (`signal_handler`), `new_handler`, `restore_system_exception_handler`. `main.cpp` still uses all of them, so they will be linker errors until they are implemented.
