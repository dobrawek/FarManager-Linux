# Native Linux build (work in progress)

[Polski](README.linux-PL.md)

**There is no runnable Far Manager for Linux yet.** This build compiles the original sources
from `SRCS` in `makefile_gcc` with the native GCC, file by file, to drive the port.
It does not link Far. The Windows build is not affected.

Requirements: x86_64 Linux, GCC 14+, GNU make 4+, m4, gawk, python3, binutils.

Run in the `far` directory:

| Command | Action |
| --- | --- |
| `make -f makefile_gcc_linux -j8 check` | Compile the units that are already ported and verify that they are non-empty ELF objects, then run `test`. Must succeed. |
| `make -f makefile_gcc_linux -j8 test` | Link the original units from `TEST_SRCS` with a Catch2 runner (`testing_native.cpp`) and run their unit tests. Must succeed. |
| `make -f makefile_gcc_linux -j8 status` | Try all the units, print a summary and the first error of each failed one. |
| `make -f makefile_gcc_linux main` | Compile the original `main.cpp` and show all its errors. |
| `make -f makefile_gcc_linux -j8 -k` | Compile everything. |
| `make -f makefile_gcc_linux clean` | Clean. |

Everything except `check`, `test` and `clean` currently **fails, and that is expected**: the exit code is non-zero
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
- Invalid UTF-8 bytes in names are mapped to U+DC80 - U+DCFF and back.
- `FILE_ATTRIBUTE_READONLY` means no write permissions, `FILE_ATTRIBUTE_HIDDEN` - a leading dot, `FILE_ATTRIBUTE_REPARSE_POINT` - a symlink.
- Creation time can be read, but not set.
