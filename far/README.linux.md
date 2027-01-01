# Native Linux build (work in progress)

[Polski](README.linux-PL.md)

**There is no runnable Far Manager for Linux yet.** This build compiles the original sources
from `SRCS` in `makefile_gcc` with the native GCC, file by file, to drive the port.
It does not link anything. The Windows build is not affected.

Requirements: x86_64 Linux, GCC 14+, GNU make 4+, m4, gawk, python3, binutils.

Run in the `far` directory:

| Command | Action |
| --- | --- |
| `make -f makefile_gcc_linux -j8 check` | Compile the units that are already ported and verify that they are non-empty ELF objects. Must succeed. |
| `make -f makefile_gcc_linux -j8 status` | Try all the units, print a summary and the first error of each failed one. |
| `make -f makefile_gcc_linux main` | Compile the original `main.cpp` and show all its errors. |
| `make -f makefile_gcc_linux -j8 -k` | Compile everything. |
| `make -f makefile_gcc_linux clean` | Clean. |

Everything except `check` and `clean` currently **fails, and that is expected**: the exit code is non-zero
until every unit compiles. The output goes to `Release.64.linux.gcc`.

Rules:
- Do not add stubs to make a file compile. A missing implementation must remain an error.
- `platform.sdk/sdk_posix.h` is only for data types and constants that Far itself stores or exposes to plugins, not for API functions.
- `wchar_t` is 32-bit. `-fshort-wchar` is not an option: it is not compatible with libstdc++ and glibc.
- When a unit starts to compile, add it to `READY_SRCS` in `makefile_gcc_linux`.
