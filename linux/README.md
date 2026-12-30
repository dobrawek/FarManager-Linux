# Far Manager for Linux

An experimental native Linux port of [Far Manager](https://github.com/FarGroup/FarManager).
Everything specific to Linux lives in this directory. The master branch
tracks upstream. The linux branch builds directly from the same Far sources.

## Try it

Use GNU Make, GCC 14 or newer, ncursesw development files and the C.UTF-8
locale. The terminal test also needs Python 3.11+ and xterm-256color terminfo.
Tested with GCC 15 on x86-64.

```sh
git clone --branch linux https://github.com/dobrawek/FarManager-Linux.git
cd FarManager-Linux
make -C linux -j2
./linux/bin/far-preview ~ /etc
./linux/bin/far-mask '*.cpp' far
make -C linux check
```

Set `UPSTREAM=/absolute/path/to/FarManager` on either make command to
test a different checkout.

## Current scope

The read-only far-preview tool exercises the POSIX backend and ncursesw
terminal in two independent directory views. It is a diagnostic harness.
The original Far panel and console classes are not linked yet. Use arrows
to select a directory, Enter to open it, Backspace to go up, Tab to switch,
Home/End or PgUp/PgDn to jump, Ctrl+R or r to reload and F10 or q to exit.
Press F1 or ? for keyboard help in a terminal of at least 32 × 8 cells.
Paths resolve to their physical locations. Backspace selects the directory
you just left. Refresh keeps the selected name when possible. For files,
the footer shows logical size and allocated bytes on disk.
Control and zero-width characters appear as question marks.

Both tools use a Linux subset of os::fs::enum_files with Far's original
enumerator and CmpName. FileSize covers regular files.
AllocationSizeRaw reports allocated bytes, FileId is the inode number
and LastWriteTime uses nanoseconds since the Unix epoch, clamped to the
signed 64-bit range. Attributes currently
report directories and symbolic links. Unreadable metadata and invalid
UTF-8 names are counted and skipped. far-mask takes a basename mask
without slashes and prints matching names verbatim, including control
characters and embedded newlines.

The test build runs upstream Catch2 tests in eol.cpp and processname.cpp
and local tests for NamesList, matrix, geometry, masks and Linux paths.
The adapter uses native wchar_t and single-character uppercase mapping.
UTF-16-dependent modules and the Windows console remain outside this build.

## Platform boundary

Treat upstream as read-only. Keep platform implementations, compatibility
headers, tests and build rules here. Never patch or copy upstream sources.
Generated files belong under bin/. The build creates source symlinks in
bin/src so quoted includes can resolve Linux headers before Windows ones.
Shared headers still come directly from upstream. If an interface changes,
adapt the Linux layer and rerun the tests.


## Screen integration

Both views derive from the original ScreenObject in far/scrobj.cpp.
Far handles positioning, visibility and redraw. The preview supplies the
directory layout and calls ProcessKey with upstream Manager::Key objects.
Terminal commands map to a subset of Far key codes. Input records model
key presses only. They are internal C++ data, without Windows ABI compatibility.

The original SaveScreen and ScreenObjectWithShadow classes handle the
help overlay. The Linux backend stores text, attributes and cursor state
in memory and renders the visible cells through ncursesw. Restoring an
area after a resize clips it to the new viewport. The preview uses a
small internal color palette. Full window management and the original
FileList remain pending.
