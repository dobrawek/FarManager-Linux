# Native Linux build (experimental)

[Polski](README.linux-PL.md)

**Experimental.** This build compiles the original sources from `SRCS` in `makefile_gcc` with the native GCC
and links them into the original Far. It runs, but not everything from Windows is available. The Windows build is not affected.

Build and run, from the root of the repository:

```sh
LUA_DIR=$(python3 plugins/prepare-lua.py)
export LUA_DIR
make -C far -f makefile_gcc_linux ENABLE_TESTS=0 -j8 far
far/Release.64.linux.notests.gcc/Far
```

- `prepare-lua.py` downloads the original Lua 5.1.5 with `curl`, verifies its SHA-256 and builds an interpreter with `cc`. The result is kept in `~/.cache/farmanager` or under `XDG_CACHE_HOME`, so later runs do not download it again. With `--archive` it uses a file you have already downloaded.
- `LUA_DIR` must be set for every target that builds the plugins. Its path cannot contain spaces. The makefiles never download anything.
- The output directory also gets the language files, the help and the ported plugins (`Plugins/<name>`). Far looks for them next to itself, so move the directory as a whole.
- SQLite is the bundled original, linked into `Far`. The other libraries are taken from the system.
- 10 Windows-only units are not linked, see `WINDOWS_ONLY_SRCS`. Any other missing function is a linker error.
- `DEBUG=1` makes a debug build in `Debug.64.linux.notests.gcc`.
- On ARM64 the directories have `ARM64` instead of `64` in their names, e.g. `Release.ARM64.linux.notests.gcc`.

The GitHub Actions workflow [`port-artifacts.yml`](../.github/workflows/port-artifacts.yml) builds four packages:
- `FarManager-linux-x64` and `FarManager-linux-arm64` (`.tar.gz`): built on Ubuntu 26.04, with the ported plugins and the Lua license. Uploaded only if `Far -h` and `check` succeed. They use the system libraries, so they can fail to start on other distributions.
- `FarManager-windows-x64` and `FarManager-windows-arm64` (`.zip`): built with LLVM-MinGW, with all 16 plugins. Only the contents and the architecture are checked, Far is not run.

Requirements: x86_64 or ARM64 (AArch64) Linux, glibc with `statx`, `renameat2` and `fchmodat` without following links, mounted `/proc`, GCC 14+, GNU make 4+, m4, gawk, python3, curl, binutils, pkg-config, libsystemd, libelf (elfutils), libarchive, ICU (icu-i18n), GTK 3 with X11 support and libX11 1.7+ with their development files (e.g. `libsystemd-dev`, `libelf-dev`, `libarchive-dev`, `libicu-dev`, `libgtk-3-dev`, `libx11-dev`). The tests also need `xvfb-run` (e.g. `xvfb`, `xauth`), but not a graphical session.

Tested locally only on x86_64 with glibc 2.43 and GCC 15.2.0. ARM64 support is experimental and has not been tested interactively. The minimum glibc version is not known, other C libraries have not been tested.

Tested in the running Far, in an isolated VTE terminal:
- the panels, Tab and the window title;
- on temporary files: copying with F5, including the contents, moving between the panels with F6, creating a directory with F7;
- viewing a UTF-8 file containing `Łódź` with F3, editing it with F4 and saving with F2, including the saved bytes;
- the arrows and the mouse wheel after running `ls -l` three times;
- switching the panels with a mouse click;
- Alt+F1 and Alt+F2 on the correct sides, Alt+L search in the panel;
- opening the Advanced compare dialog from the F11 menu, but not the comparison itself;
- a clean exit with F10.

The key bar follows Ctrl, Alt and Shift only in terminals that report their press and release through the kitty keyboard protocol. Not every VTE-based terminal does, and the Linux virtual console does not. This was tested with injected key sequences.

Many terminals send the same `+` and `-` characters for the numeric keypad and the main keys. So, when the file panel is visible and the command line is empty, both the keypad and the main keys open the Select (`+`) or Deselect (`-`) dialog. To start a command with a literal `+` or `-`, type a space first: Far removes it on execution. Macros and terminals with the kitty keyboard protocol, which distinguishes the keys, are not affected.

Main limitations:
- The native `arclite`, `luamacro`, `network`, `proclist`, `farcmds` and `emenu` do not offer everything the Windows versions do. See the plugin notes below.
- Far itself does not mount, unmount or eject anything. The `network` and `emenu` plugins can ask the system to unmount.
- Printing through `lp` has not been tested.
- There are no Windows access control lists (DACL), NTFS compression, encryption or streams, no elevation and no registry.
- Anything not listed as tested here or below can have bugs.

Run in the `far` directory:

| Command | Action |
| --- | --- |
| `make -f makefile_gcc_linux ENABLE_TESTS=0 -j8 far` | Build Far with the language files, help and plugins. Without `ENABLE_TESTS=0` the unit tests are compiled in and the output goes to `Release.64.linux.gcc`. |
| `make -f makefile_gcc_linux ENABLE_TESTS=0 -j8 plugins` | Only build the ported plugins and copy them to `Plugins`. |
| `make -f makefile_gcc_linux -j8 check` | Compile the units that are already ported and verify that they are non-empty ELF objects, then run `test`. Must succeed. |
| `make -f makefile_gcc_linux -j8 test` | Link the original units from `TEST_SRCS` with the original `testing.cpp` (Catch2) and run their unit tests. `testing_native.cpp` has only `main()`, so these tests do not need the whole Far. `-service:test` of Far is not run. Also builds the ported plugins, because the tests load them. Must succeed. |
| `make -f makefile_gcc_linux test_clipboard` | Only the tests of the system clipboard, in a temporary Xvfb. Also a part of `test`. Must succeed. |
| `make -f makefile_gcc_linux -j8 status` | Try all the units, print a summary and the first error of each failed one. |
| `make -f makefile_gcc_linux main` | Compile the original `main.cpp`. Must succeed. |
| `make -f makefile_gcc_linux -j8 -k` | Compile everything. |
| `make -f makefile_gcc_linux clean` | Clean. `Plugins` is kept, because it can contain your own plugins. Use the same `ENABLE_TESTS` and `DEBUG` as for the build. |

`status` and the build without a target **fail, and that is expected**: they also try the Windows-only units.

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
- `fileattr` changes write permissions, ownership and access and modification times. The owner can be an account name or a numeric UID. Ownership and timestamp changes apply to the link itself and preserve its group. NTFS compression, encryption and sparse flags are Windows-only.
- Printing requires the CUPS commands `lpstat` and `lp` in `PATH`. Far reads the printer list and sends each regular file to `lp` through standard input without invoking a shell. Only the parsing of the printer list is tested, not printing.
- The hotplug list shows active mounts of removable media and optical drives. Ctrl+R refreshes it. Delete reports `ENOTSUP` without unmounting or ejecting the device.
- The attributes dialog changes write permissions, ownership and access and modification times. It applies only edited fields. The symlink target is read-only and recursive changes do not follow links.
- Creation time can be read, but not set.
- `copy_file` copies the contents, permissions (subject to `umask`, new files only) and the access and modification times of regular files. Holes are written as zeros. Flags are not supported.
  - An existing file is replaced with a complete copy, never rewritten: after an error, cancellation or exception it is intact. Links to it stay links. Its other hard links keep the old contents. Only `PROGRESS_STOP` replaces it with an incomplete copy.
  - The replacement keeps the owner, permissions, ACL and `user.*` attributes of the existing file. If that is not possible, or if files cannot be created in its directory, it is an error.
  - If the destination is moved or replaced during the copying, it is `EBUSY` and nothing is overwritten. A killed process can leave `.far-*.tmp` next to an existing file, or an incomplete new one.
- The panel copy and move dialogs (F5 and F6) support progress, cancellation and appending. Appending needs read and write access and room for a complete combined file. Both stop and cancel discard the incomplete panel copy. The panel refuses to replace a symbolic link or a read-only file. NTFS security, encryption and junction options are unavailable.
- Moves use rename where possible. After copying between filesystems, Far checks the source identity before deletion. A directory move is a sequence of operations and cancellation can leave completed files at the destination.

Paths (`pathmix`, `cvtname`) on Linux:
- The only separator is `/`. `\` and `:` are ordinary characters, there are no drives, UNC paths or `\\?\` prefixes. An absolute path is `root_type::posix`.
- `/` is never cut to an empty string and is preserved by `path::join`.
- A plugin prefix is everything before the first `:`, unless there is a `/` in it: `far:config` is a prefix, `/tmp/a:b`, `dir/a:b` and `./a:b` are paths. `a:b` is a prefix, use `./a:b` for a file.
- `ConvertNameToFull` removes `dir/..` only if `dir` is a real directory and the system can look up `dir/..` at that moment. `link/..`, `missing/..` and `..` after a directory without the search permission are left as is, so a path that cannot be looked up does not become valid. The same applies to `.` at the end. The trailing slash is preserved. Concurrent or later changes in the file system can make the result differ from the source.
- `equal_paths` compares the actual case, `/tmp/A` and `/tmp/a` are different directories. So far only the panels, including the tree, the drive menu, the command line directory, the profile paths, the editor, file search, the directory size calculation and the search for a loaded plugin by its path use it.
- `ConvertNameToReal` resolves links. The part that does not exist is appended as is.
- There are no short names: `ConvertNameToShort` and `ConvertNameToLong` return the source name.
- Not ported: `ConvertNameToUNC` (a linker error), `kernel_path` and `get_volume_drive` (compilation errors). `unique_name` is ported, but not tested.

Directories (`dirmix`) on Linux:
- Far uses the permissions of the current process. If access is denied, it does not retry with elevated privileges. Explicitly requesting elevation when opening a file fails with `ENOTSUP`.
- `FarChDir` requires the permissions to both list and search the directory. The path through a link is preserved, but `..` after a link is the parent of its target. After a failure the current directory stays the same and the reason is in `errno`. Same as in Windows, this is the directory of Far itself, not of the process.
- There are no per-drive current directories and no connection to network resources: the system mounts them.
- `TestFolder`: a missing object or a broken link is `TSTFLD_NOTFOUND`, a file is `TSTFLD_ERROR`, insufficient permissions are `TSTFLD_NOTACCESS`, even if that is a parent directory.
- The current directory is validated every time, even if the path is the same: it can be deleted or replaced by something else.
- `CutToExistingParent` returns only directories or links to them, never files.
- `/` in the panel settings is the root directory, not the directory of Far. If the folder is not a directory, the panel starts in the closest existing parent.
- `CreatePath` follows links to directories, but never replaces anything: a file or a broken link in the way is an error.
- The tests cover `TestFolder`, `CutToExistingParent` and the code that `FarChDir` and `CreatePath` call (`change_directory`, `create_path`). Console notification and the call to `TreeList::AddTreeName` still need integration tests.

Drive menu (`diskmenu`, `drivemix`) and file panel (`filelist`) on Linux:
- These are the original Alt+F1 / Alt+F2 menu and file panel. The unit tests cover the list of locations, the initial position, the text and hotkeys of the items and the key codes. The menu, switching the panels and Alt+letter search were tested in the running Far.
- There are no drive letters. The menu shows `/`, the home directory, `/media`, `/mnt`, `/run/media` (if they exist), and then the mounted file systems by path. The hotkeys are `/` for the root and `1` - `9`, `0` for the next ten.
- Ctrl+H also shows the mounts in `/boot`, `/dev`, `/etc`, `/proc`, `/run`, `/snap`, `/sys`, `/usr` and `/var`. Kernel interfaces (`proc`, `sysfs`, `cgroup2` etc.), mounted files and mounts hidden by others are never shown.
- The initial position is the longest location that contains the current directory: `/mnt/a` is not a parent of `/mnt/ab`. The path is compared as is, links are not resolved.
- The mounts are read from `/proc/self/mountinfo` when the menu opens and after Ctrl+R. There are no notifications, so an open menu does not change by itself.
- Network file systems are recognized by type and not accessed to build the list, so a dead server cannot block it. Their label and size are queried only if it is enabled in the menu settings (F9), selecting one can still block. Other FUSE file systems are considered local.
- The label is from `/dev/disk/by-label`. All optical discs are "CD-ROM", `tmpfs` is a RAM disk.
- Windows only, not in the menu: disconnecting and ejecting (Del, Shift+Del), closing the tray (Ins), renaming the volume (Shift+F6), names from the shell, virtual disks. Far does not mount or unmount anything.
- In the panel: hard links are considered supported everywhere except FAT and exFAT, there are no streams. If reading a directory fails, the message shows the system error.
- After a deletion or renaming the cursor and the selection are restored by the exact name: if `readme` is gone, `README` is not touched. The same applies to all other searches by full name, including macros and plugin panels, and on case-insensitive file systems too. Alt+letter search still ignores the case. The rule (`find_file_name`) is tested, restoring the cursor and the selection in the panel is not.
- `GetPathRoot` resolves links and returns the mount point with a slash at the end: `/`, `/home/`, `/mnt/server/` (a mounted file is returned without it). It is what the drive is in Windows, so plugins and `!:` get it too. Without `/proc` it is always `/`.
- `ExtractComputerName` is always empty: there are no network paths, and the source of a mount (`server:/export`) is not used instead.
- `flink` creates hard links and symbolic links. Copying a symlink preserves its target, including relative or dangling targets. `HoldTarget` preserves the supplied target text. Junctions and volume mounts fail with `ENOTSUP`. Linux has no NTFS streams. The panel reports one stream with the file size.
- For NFS and SMB mounts, Far displays recognised sources in the form `server:/export` or `//server/share`. It skips unknown formats and sources containing credentials. Ctrl+Alt+F uses the resolved local path. The viewer refreshes files on removable media once a second.
- `GroupDigits` groups digits in file sizes according to the user’s locale.
- Drive searches use the mount list in `/proc/self/mountinfo`. The current-drive and all-drive modes skip nested mounts during descent. Far searches fixed disks, RAM disks and optionally network mounts. Network detection depends on the file system type.
- Searches in `PATH` use `:` as the separator. An empty entry denotes the current directory. Searches skip `/proc`, `/sys` and `/dev`. Content search reads only regular files via `/proc/self/fd`. There are no NTFS alternate streams and a colon is part of the name.
- UTF-16LE and UTF-16BE searches handle both byte alignments and surrogate pairs across block boundaries. The search worker passes C++ exceptions to the UI thread on completion.

Editor, viewer, quick view, tree and deletion on Linux:
- `editor`, `fileedit`, `viewer`, `qview`, `treelist`, `dirinfo`, `delete`, `file_io`, `editcontrol`, `stddlg`, `mix`, `copy_progress` and `codepage_selection` are the original units. In the running Far only basic viewing, editing and saving of a UTF-8 file has been tested, see the list at the beginning. Quick view, the tree, deletion, other code pages and backups have not. The functions of `os::fs`, `codepage`, `encoding`, `filestr` and `flink` they use are tested.
- Code pages are converted by `iconv`. Only those known to both Windows and `iconv` are available. ANSI and OEM are chosen by the language of the user, e.g. 1250 and 852 for Polish, 1252 and 850 if it is unknown.
- Characters above U+FFFF are one `wchar_t`. UTF-16 files are read and written losslessly, including unpaired surrogates, and the positions in them are still counted in UTF-16 units.
- Automatic detection: the BOM, UTF-8, UTF-16 by the content (own heuristics, the results can differ from `IsTextUnicode`), `uchardet`. There is no second opinion from MLang.
- Saving an existing file (`save_file_with_replace`, also used for descriptions and user menus) works in one of two ways:
  - **Replacement**: the text is written to `FAR*.tmp` in the same directory, gets the permissions, owner, ACL and `user.*` attributes of the file, is flushed (`fsync`) and takes its name with one `rename`. Anyone who opens the file sees either all of the old text or all of the new one. Other attributes, e.g. security labels, file capabilities and the creation time, are not preserved, and set-user-ID and set-group-ID are removed.
  - **Direct truncation**, if safe saving is off, or the file belongs to another user or group, is a symlink, a mount point or has other hard links, or its directory is not writable. **This is not atomic**: the file is truncated first, so after an error (e.g. a full disk), a crash or a power failure it can be empty or incomplete, and the old text is gone. There is **no `.bak`** in this case, even if backups are on, same as in Windows. The text is still in the editor after an error.
  - There is no automatic switch from the first way to the second: if the replacement fails, it is an error and the file stays as it was.
- Backups (`<name>.bak`), only with the replacement:
  - The old and new files are exchanged atomically (`RENAME_EXCHANGE`), then the old one becomes `.bak`. Where it is not supported, e.g. NFS, a temporary hard link is used. If there are no hard links either, the file is missing for a moment between two renames with `RENAME_NOREPLACE`. If that is not supported too, it is `ENOTSUP` and nothing is changed: such files can be saved only without backups or without safe saving.
  - The previous `.bak` is replaced last, when the new file is already in place. If that fails, everything is returned. If even that fails, or the process is killed in between, the old text stays in `FAR*.tmp` or `.far-*-backup-*.tmp`, which is not deleted automatically.
  - `.bak` cannot be the file itself or the new one under any name, including links to them: it is `EINVAL` before anything is changed. Any other symlink with this name is replaced, its target is not touched. Directories, pipes and devices are errors.
- External modifications: if another file takes the name before the replacement, it is `EBUSY` and nothing is overwritten. Without a backup there is a tiny window between the check and `rename`, and so there is with a temporary hard link. With `RENAME_EXCHANGE` the check is after the exchange, and `RENAME_NOREPLACE` never replaces anything. Changes made to the same file by another program during saving are not detected: they are in `.bak` or lost. There are no locks. Programs that keep the file open continue to use the old one.
- The editor and viewer refuse pipes and character devices with `ENOTSUP`: opening can block, and the data cannot be read twice. `far -v -` reads the standard input.
- The recycle bin is the freedesktop.org one: `~/.local/share/Trash`, on other file systems `.Trash/<uid>` or `.Trash-<uid>` in the mount point. Nothing is copied between file systems: whatever cannot be moved to the bin is an error with a choice for each object: delete permanently, skip, skip all or cancel. It is asked even if the deletion confirmations are off. Unlike in Windows, the first object does not decide for the others. Restoring is up to the desktop.
- Wiping does not touch the data behind links, devices, pipes and sockets, only the name is deleted. As in Windows, it cannot guarantee anything on SSD, copy-on-write and journaled data.
- The tree belongs to a mounted file system, not to the whole `/`: whatever is mounted inside is shown, but not entered, so `/proc` or a network server are not scanned. The cache is identified by the mount point and the file system id. If the id is not unique, e.g. another FAT stick in the same place, the tree can be outdated until Ctrl+R.
- During long operations `wakeful` asks logind through the system bus not to sleep or consider the session idle (`os::inhibit_sleep`). If sleep is not allowed by the policy, only idle is requested, without any questions. If there is no bus or logind, or no answer in 1 second, the operation continues without it. The lock is released when the object is destroyed or the process ends. The test uses a fake logind, the real one has not been tested.
- Not available: the list of processes that lock a file (there are no mandatory locks), names of unsupported characters, the file type description in quick view, reloading the environment (a linker error).

Terminal (`console`, `platform.terminal`) on Linux:
- The input, screen output, cursor, colours, modes, size, title and shell integration of the original `console` class work. What does not is listed below.
- The terminal RGB picker keeps the colour cube, zoom, channel controls and 16 custom colours. The button for the system colour dialog is available only on Windows.
- The terminal is standard input and output. Nothing changes until the mode is set, in the same way as in Windows:

  ```cpp
  const auto Input = console.GetInputHandle();
  DWORD Mode;
  console.GetMode(Input, Mode); // Remember the initial mode
  console.SetMode(Input, ENABLE_WINDOW_INPUT | ENABLE_MOUSE_INPUT | ENABLE_EXTENDED_FLAGS); // Enter: no ENABLE_LINE_INPUT
  INPUT_RECORD Record;
  console.ReadOneInput(Record); // PeekOneInput, WriteInput, FlushInputBuffer, GetNumberOfInputEvents
  console.SetMode(Input, Mode); // Leave
  ```

- To test it, add a `TEST_CASE` to your own file and run `make -f makefile_gcc_linux test EXTRA_TEST_SRCS=my_test.cpp`. Call `forkpty` and use the global `console` in the child. In a Catch2 process reset the signal handlers to `SIG_DFL` first: only the default ones are replaced. The terminal is ready after `ESC [ ? 1006 h` in the output.
- `SetMode` with the initial mode, a normal exit, `SIGHUP`, `SIGINT`, `SIGQUIT`, `SIGTERM` and crashes restore the `termios` settings and turn off everything that was turned on. So does `SIGTSTP`, and `SIGCONT` enters again. `SIGKILL` and `_exit` restore nothing. Unread input is discarded on leave, the records that have already been received are not.
- `PeekOneInput` and `GetNumberOfInputEvents` never block, `ReadOneInput` does. Errors are in `errno`, a closed terminal is `EIO`. Unsupported modes are `ENOTSUP`.
- Esc is reported after 100 ms without any other bytes: until then it can be Alt+key or the beginning of a sequence. Incomplete sequences are dropped after 1 second.
- Enabled on enter: focus reports, SGR mouse, xterm `modifyOtherKeys` and the kitty keyboard protocol. Ctrl+Enter requires one of the last two. Separate press and release events, including Ctrl, Alt and Shift themselves, require the kitty one. Without it a release follows each press immediately.
- Enter also switches to the alternate screen and clears it, leave returns to the main one with the default colours and a visible cursor. So shell commands run on the main screen, and their output cannot be seen behind the panels.
- `WriteOutput` uses the original `make_vt_sequence`. The region is clipped to the screen and the buffer, `EINVAL` if nothing is left. Line wrapping is off while drawing, so nothing can scroll, even if the window has just become smaller. Without our mode it is `ENXIO`.
- Control characters in cells are replaced with the same symbols as in Windows. Whatever `wcwidth` considers zero-width or unprintable (combining, bidi, invalid bytes of file names) is shown as U+FFFD, and so are wide characters if `char_width` is off. The widths are from glibc, the terminal can disagree.
- Terminals do not tell what is on the screen, so `ReadOutput` returns what `WriteOutput` has put there. After a resize, a suspend or `console.Write` it is unknown: `ENODATA` until it is drawn again.
- After `console.Write` the cursor position is requested from the terminal. If there is no answer in 1 second, it is `ETIMEDOUT`, and it is not requested again until the next enter. Keys pressed in the meantime are kept.
- The cursor size is a shape: 25 is the default one of the terminal, up to 50 - underline, above - block.
- After `SIGCONT` there is a `WINDOW_BUFFER_SIZE_EVENT` even if the size is the same (0x0 in this case): everything must be redrawn.
- `TERM=dumb`: no sequences, only the keys, drawing is `ENOTSUP`. `TERM=linux`: no keyboard protocols or cursor shapes.
- Terminals do not expose the keyboard layout: virtual key codes are from the US one, and characters that are not there, e.g. Alt+ą, have the code 0 and the right `UnicodeChar`. Combinations with Win are ignored.
- Control characters in titles are replaced, directories (`OSC 7`) are percent-encoded, so neither can inject a sequence.
- The unit tests use real pseudoterminals, but not real terminal emulators: the output is checked by a minimal one in `platform.terminal.cpp`. The original `console.vt_*` tests run too. `ScreenBuf` is tested without `Flush`, which needs the macros and the window manager.
- `SetPalette` changes the colours only if the terminal tells the current ones first (`OSC 4`), because they are restored on leave, suspend and fatal signals. Otherwise it fails and changes nothing. `TERM=linux` and `TERM=dumb` are `ENOTSUP`.
- The palette and grapheme cluster (mode 2027) queries wait for 1 second. After one timeout there are no more of them until the next enter. An unknown state of grapheme clusters is considered off.
- `SetSize` and `SetScreenBufferSize` are the same: they ask the terminal to change its window, at least 20x10. Many terminals ignore that, and it is `ENOTSUP` if the size is not the requested one in 500 ms. Maximizing is only a request too, its result is unknown.
- Code pages: only UTF-8, others are `ENOTSUP`. There is one screen buffer, `SetActiveScreenBuffer` accepts only the current output. `GetWindow` is always null: the window and its icon belong to the terminal.
- `OpenInput` and `OpenOutput` replace redirected standard input and output with `/dev/tty`, the original ones remain available. Redirected stderr is left as is.
- Not ported, linker errors: scrolling, `unstash_output`, keyboard layouts, `SetControlHandler`, `SetWindowRect`. `wAttributes` in `get_console_screen_buffer_info` is always 0, because it needs a query to the terminal: use `GetTextAttributes`.

Clipboard (`clipboard`, `platform.clipboard`) on Linux:
- The system clipboard is the `CLIPBOARD` selection of the X server, accessed through GTK 3 in a separate thread. The thread starts with the first use of the clipboard. The middle button selection (`PRIMARY`) is not used.
- In Wayland it works through Xwayland: the native protocol gives the clipboard only to a focused window, and that is the window of the terminal. The exchange with Wayland applications depends on the compositor: some allow it only while an X11 window is focused. Only Xvfb has been tested.
- Without `DISPLAY` nothing is started, and all the operations fail. The internal clipboard is never used instead. `GDK_BACKEND`, if set, must allow `x11`.
- Text is UTF-8, NULs inside it are preserved. What UTF-8 cannot represent, e.g. invalid bytes in file names, is exact only between Linux Fars, others get U+FFFD. One NUL at the end of somebody else's text is considered a terminator.
- Vertical blocks have the same format names as in Windows: `FAR_VerticalBlock_Unicode`, `MSDEVColumnSelect`, `Borland IDE Block Type`. The OEM format of old versions is not supported.
- Files are `text/uri-list`, `x-special/gnome-copied-files` and `application/x-kde-cutselection` (copy or cut). They are pasted as text, one path per line. Far itself does not paste files, same as in Windows.
- `eol::system` is LF, so copied lists of names and screen fragments have Linux line endings.
- The data belongs to the process: when Far exits, it is gone, unless there is a clipboard manager to take it. Other applications cannot paste while Far is suspended.
- The limit is 5 seconds per operation, e.g. if the owner of the data hangs, then it is `ETIMEDOUT`. Whatever has timed out does not change the clipboard later. The only exception is a server that stops responding when the change is already being made: Far waits for 5 more seconds, and after that the result is not known.
- If the connection to the X server is lost during GTK initialisation, before Far takes over error handling, the process may terminate. GTK may also write warnings to stderr.
- If the X server is closed, Far continues to work, but without the system clipboard (`ENOTCONN`) until it is restarted. Connections of plugins to X servers are not affected. An exit takes up to 4 seconds if the server does not respond.
- `ClipboardUnicodeWorkaround` has no effect: there are no implicit ANSI conversions.
- The tests never use the clipboard of the user: they are skipped unless `FAR_TEST_CLIPBOARD_DISPLAY` is the same as `DISPLAY`, and `test_clipboard` sets it only for its own Xvfb.

Keyboard (`keyboard`) on Linux:
- Key calculations and conversions are the original ones: `InputRecordToKey`, `KeyToInputRecord`, `TranslateKeyToVK`, `FarKeyToInputRecord`, `KeyNameToKey`, `KeyToText`, `KeyToKeyLayout`.
- `Xlat` converts characters in both directions using `XLat.Table1` and `XLat.Table2` and applies `XLat.Rules1`–`XLat.Rules3`. The terminal cannot report or switch the current keyboard layout, so Far ignores `XLat.Layouts` and layout-specific rules.
- `GetInputRecord` waits for the console and the event of `main_loop_process_messages` at the same time, without polling. The event can be set from any thread, before or during the wait, including in the middle of a sequence. Several signals before the wait are one. If there is also input, it is first, and the event remains. Only one thread should read the input.
- `GetInputRecord`, `PeekInputRecord` and `WaitKey` have no unit tests: they need the macros, plugins and window manager. The unit tests cover what they use: the wait and the calculations.
- If the terminal is gone and `SIGHUP` is ignored (otherwise it ends the process), Far is told to exit as if its window was closed in Windows. Whatever is still waiting for a key gets Esc, at most 5 times per second. This part is not tested.
- A character above U+FFFF, e.g. an emoji, has no key code: the key is `KEY_NONE`, and the character is only in the `INPUT_RECORD`. So it cannot be typed yet.
- The layout is always US: no national layouts, dead keys or AltGr detection. Alt+ą is `KEY_ALT` + U+0105, not Alt+A. `KeyToKeyLayout` finds the US equivalent only if it is in the XLat tables.
- Terminals do not expose system settings, so these are the defaults: the wheel scrolls 3 lines or characters, the repeat is 500 ms and about 16 per second.
- The startup and exit of Far use `InitConsole` and `CloseConsole` of `interf`. `SetVideoMode` has not been tested in the running Far. The unit tests cover the `console` functions they call.
  - `InitConsole` fails with a message if there is no terminal, it does not support control sequences or its size or mode is not available.
  - Ctrl+C is an ordinary key, there is no Ctrl+Break. Signals restore the terminal and end the process immediately, without the usual exit of Far.
  - The initial title is unknown, the terminal restores it itself if it can. Icons cannot be changed, so `consoleicons` and the options `Interface.SetIcon`, `IconIndex` and `SetAdminIcon` are Windows only. `IsConsoleFullscreen` is always false: it is about the hardware text mode.
  - Alt+F9 asks the terminal to maximize or restore the window, or to switch between 80x25 and 80x50 if the `AltF9` option is off.
- The terminal cannot report or change lock keys. The macro returns -1. `xlat_initialize` is Windows only: it loads keyboard layouts.

Text, time and waiting on Linux:
- Case conversion and character classes use the `C.UTF-8` locale, whatever the user has. If there is none, the locale of the user, then only ASCII. The results can differ from Windows for rare characters.
- Fuzzy search in `string_utils.cpp` uses ICU NFKD decomposition, removes combining marks and maps decimal digits to ASCII. It also handles mappings such as `ł` → `l` and `ß` → `ss`. It preserves escaped bytes in non-UTF-8 file names and returns the match position and length in the original text.
- Far reads local month and weekday names, date and time formats from `LC_TIME`, and number separators and grouping from `LC_NUMERIC`. It uses the environment and falls back to the C locale if loading fails. `FormatNumberSeparators` overrides the thousands and decimal separators. For example, `pl_PL.UTF-8` gives day/month/year order with dots, a decimal comma and groups of three digits. Far uses one separator character per field.
- A timer uses a monotonic clock and a worker thread. A zero period runs the callback once. Periodic callbacks do not overlap and skip missed ticks. Destruction cancels pending work and waits for a running callback.
- Far supports threads, mutexes, unnamed events, `wait_any`, `wait_all` and ordinal comparison. Thread, mutex, event and wait failures raise `std::system_error`.
- `os::thread` can be waited for together with events. It is signaled when its function has returned and its `thread_local` objects are destroyed, `join` waits for the thread itself. `get_id` is the system id, the same as in `/proc/self/task`. A running thread needs two descriptors.
- `wait_all` resets automatic events only when everything is signaled at the same time. If another thread takes one of them at that very moment, the rest are set again, so for an instant they can look reset. The same handle twice is `EINVAL`.
- `os::mutex` is recursive, also through different instances with the same name. Named ones work between processes of the same user: `configdb` initialises the databases under them.
  - They are `flock` locks on `<name>.lock` in `/run/user/<uid>/far-manager-locks`, or in `/tmp/far-manager-locks-<uid>` if there is no `/run/user/<uid>`. The system releases them when the process ends, even after `SIGKILL`. There is no `WAIT_ABANDONED`.
  - The environment (`HOME`, `XDG_*`, `TMPDIR`) is not used, so all processes of the user find the same files. The exceptions are processes that see another `/run/user` or `/tmp`, e.g. in containers, and the moment when `/run/user/<uid>` appears or disappears (the first login, the last logout) while a mutex is in use.
  - The directories and files must belong to the user and be inaccessible to others, links are not followed. Anything else is an error, mostly `EPERM`, there is no fallback to another path. So another user can prevent the locking by creating that directory in `/tmp` first, but cannot interfere with it in any other way.
  - Far never deletes the empty files. Do not delete them while Far is running: the old and the new file are different locks. Their time is updated on each use, so that the periodic cleanup of `/tmp` does not touch those in use.
  - Unlike in Windows, a thread that ends without unlocking does not release the mutex until the process ends or all the instances with this name are destroyed. Do not use the instances created before `fork` in the child.
  - It is not a `handle`: `wait`, `is_signaled`, `wait_any` and `wait_all` with a mutex, alone or together with anything else, are compilation errors. Far does not use them.
- `os::shared_mutex` is `std::shared_mutex`: within one process, not recursive.
- Named events fail with `ENOTSUP`.

Regular expressions (`RegExp`) on Linux:
- This is the original engine, and its original tests run too.
- A character above U+FFFF is one character for `.`, classes, quantifiers, back references and match positions. In Windows it is two.
- It can be written as is, as `\x{1F600}` (up to 6 digits, up to `10FFFF`, Linux only) or as `\xD83D\xDE00`, including the bounds of ranges: `[\x{1F600}-\x{1F64F}]`. Without braces there are still up to 4 digits: `\x1F600` is U+1F60 and `0`.
- Expressions that match the halves separately, e.g. `\xD83D[\xDE00-\xDE4F]` or `[\xD800-\xDBFF][\xDC00-\xDFFF]`, do not find such characters: use ranges of whole ones. Unpaired surrogates, e.g. invalid bytes in file names, are found by `\xDC80` or `[\xDC80-\xDCFF]`.
- `\d` is only `0` - `9`, other decimal digits are `\i` and `\w`. `\s` is Unicode White_Space, including no-break spaces, and does not depend on the locale.
- Classes use the same 8 KB bitset as in Windows, characters above U+FFFF are a sorted list of ranges. The first character optimization does not skip them.

### Diagnostics on Linux

- On Linux, `Build date` shows when GCC compiled `cmdline.cpp`. With `SOURCE_DATE_EPOCH` set, GCC uses the specified time in UTC. Recompile this file after changing the variable.
- `tracer.current_stacktrace` uses `backtrace` on the calling thread. `dladdr` identifies loaded modules and dynamic symbols. Functions without exported names still have a module offset. Source lines and separate inline frames are unavailable.
- For an active C++ exception, `exception_stacktrace` returns an empty trace and sets `errno` to `ENOTSUP`. The ABI does not expose the stack at the throw site.
- Thread names fit in 15 UTF-8 bytes. Debug output goes to standard error. Debugger detection reads `TracerPid` from `/proc/thread-self/status`.

User interface and settings on Linux:
- Dialogs, menus, edit controls, filters, highlighting, history, macros, the plugin manager and the databases are the original ones and are linked into Far. Only what is listed at the beginning has been tested in the running Far.
- Plugin and other hierarchical settings (`configdb`): the database is closed synchronously before the call returns. Windows closes it in the background and uses a named event to wait for that. Creating, checking and importing a database is protected by a mutex between the Far processes of the user. After that SQLite handles concurrent access.
- For dialog lists and macro results, `os::memory::is_pointer` rejects small integers and checks whether the address lies in a readable mapping in `/proc/self/maps`. It returns false if the map is unavailable. The caller still needs a live object of the expected type.
- `KeyMacro::CallFar` handles POSIX paths and the terminal bell. `kbdLayout` returns 0 because the terminal does not expose its keyboard layout. `Window.Scroll` returns false because the terminal owns the scrollback.
- The task list reads PIDs and names from `/proc`. F2 shows the executable path when available and Ctrl+R refreshes the list. After confirmation Delete sends `SIGTERM` through a `pidfd`, avoiding PID reuse. Far excludes itself and PID 1. Entries without a process descriptor are view-only. A terminal cannot switch windows.
- The unit tests cover the edit controls, `use_forward_slashes`, `open_stream`, `copy_file` and the hotkey reservation in menus. `configdb`, `fnparse`, `hilight`, `map_file`, `plugins` and `sqlitedb` are not in the native unit tests.
- The double click time is 500 ms, the default one in Windows: terminals do not expose it.
- Key codes have only 16 bits for a character, so characters above U+FFFF cannot be keys yet. In the highlighting settings they are stored in `Mark`, and the legacy `MarkChar` is 0.
- The `S` modifier of list files (`!@S!`) does not change `\`: it is a part of the name.
- Plugin adapters are `Adapters/*.so`.
- Far loads the options (`config`) at startup. Changing and saving them has not been tested separately. The defaults that differ from Windows:
  - `System.Executor`: `~` is `%HOME%`, `Comspec` is `%SHELL%`, `ComspecArguments` is `-c {0}`.
  - `System.QuotedSymbols` also has `$*?|<>#~"\`, tab and newline. Names are still only enclosed in `"`, which does not disable `$`, `` ` ``, `"` and `\` in the shell.
  - The `exec` mask group is `*.sh,*.run,*.appimage`. The executable permission is not considered.
  - `System.Sort.DigitsAsNumbers` is on, as in Windows 7+.
  - There are no `Panel.Info.InfoComputerNameFormat` and `InfoUserNameFormat`: these are Windows name formats.
- The global settings (`GetFarIniString`, `GetFarIniInt`) are in `<path of the executable>.ini`, see `Far.exe.example.ini`. Names ignore the case, the first section and the first key win, `;` starts a comment only at the beginning of a line. The file is UTF-8, or UTF-16LE with the BOM. If it cannot be read, the defaults are used silently. The reader (`os::GetPrivateProfileString`, `os::GetPrivateProfileInt`) is tested.

Plugins on Linux. Set `LUA_DIR` as shown at the beginning, then run in the `plugins` directory:

| Command | Action |
| --- | --- |
| `make -f makefile_all_gcc_linux -j8 check` | Build the plugins that are already ported and verify that each `.so` exports the same functions as the DLL, loads with all the symbols resolved and returns the right metadata from `GetGlobalInfoW`. Then run `posix_test.cpp` of the plugin, if any. Must succeed. |
| `make -f makefile_all_gcc_linux status` | Rebuild all the plugins from `makefile_all_gcc`, print the first error of each failed one. Fails if any of them fails. |
| `make -f makefile_all_gcc_linux clean` | Remove the files made by this build. Anything else in the output directories is kept. |

- The names, sources, `.def` files and docs come from the original `makefile_gcc` of each plugin. One plugin: `make -C align -f ../makefile_gcc_linux`. The output goes to `<plugin>/Release.64.linux.gcc`.
- The build covers all the plugins from `makefile_all_gcc`. `compare`, `emenu`, `farcmds`, `filecase`, `hlfviewer`, `luamacro`, `network`, `proclist` and `tmppanel` have functional tests that call their exported functions, but with a test host (`common/posix/plugin_test_host.hpp`). `align`, `autowrap`, `brackets`, `drawline`, `editcase` and `samefolder` are checked only for loading and the metadata. `arclite` does not have functional tests of this kind yet. The running Far has been used to open the `compare` dialog, to run a Lua macro with F9 on x64, and to open a ZIP with `arclite`, extract from it with F5, create a ZIP and add a file to it. The CRC and contents of the files in the new ZIP were checked independently. Other plugin operations have not been tested in the running Far.
- `compare` treats names as case-sensitive. Content comparison reads symbolic link targets literally and skips recursion through links. Devices and pipes produce an open error. If panel names change order, the plugin skips selection. It leaves the terminal title unchanged.
- On Linux, `AdvControl(ACTL_CHECKESCAPE)` calls Far’s `CheckForEscSilent()`. It checks one input event and reports Esc, Break or shutdown. The plugin test simulates the host response. Interrupting an operation with Esc has not been tested in the running Far.
- `plugapi.cpp` compiles on Linux. `os::fs::create_file` ignores Windows sharing flags. Linux currently omits logging of regular expression errors in `RegExpControl`.
- `filecase`: nothing is ever overwritten. If the new name already exists, or the file system does not support `RENAME_NOREPLACE`, the item silently keeps its name. This most likely includes any change of case on case-insensitive file systems, e.g. FAT (not tested). Links are renamed, but not followed. `\` and the dot at the end are parts of the name.
- `hlfviewer`: `%NAME%` in the command line is case-sensitive. The temporary file for unsaved text is UTF-8 and readable only by the user.
- `tmppanel`: lists use UTF-8 or UTF-16 with a byte order mark. Without a mark the bytes are interpreted as native file names, including invalid UTF-8. Saving uses UTF-8 or UTF-16LE with a mark. A list cannot represent a name containing CR or LF. The `<` command runs through `/bin/sh` and captures standard output and errors. Opening a file from a menu requires `xdg-open`.
- `emenu` shows a text menu of its own commands and runs desktop tools without a shell. Opening uses `xdg-open` or `gio`. Trash and unmounting use `gio`. Showing a file or its properties uses the file manager through `gdbus` or `dbus-send`. Copying and cutting files require `wl-copy` or `xclip`, and cutting is unavailable in KDE. A command is disabled if its tool is not found. The GUI menu, pasting files, "Open with", "Send to" and commands of other applications are unavailable. Files inside plugin panels are not supported.
- `network` lists network file systems from the local mount table, grouped by server. It opens their mount points, keeps favorites and unmounts shares if the system allows it. It does not scan the network, connect, mount, or ask for and store passwords. Drive mapping and printers are unavailable.
- `proclist` reads local processes from `/proc`. F8 sends `SIGKILL`, and Shift+F1 and Shift+F2 change the nice value. Both are subject to the permissions of the current user. Only the names of environment variables are shown. Common forms of passwords and tokens in command lines are masked, but this cannot recognize all of them. Remote computers, window titles, switching to a window and some performance counters are unavailable.
- `farcmds` uses the native backend described in [its help](../plugins/farcmds/FARCmdsEng.hlf). Commands whose output is captured run through `/bin/sh -c` synchronously and without input. Console replay, live echo, interactive commands, Windows console aliases and `.lnk` shortcuts are unavailable.
- `arclite` uses the system libarchive instead of `7z.dll`. The formats and options depend on the installed version and differ from Windows. Windows 7-Zip libraries cannot be loaded, self-extracting Windows archives cannot be created and file names inside archives cannot be encrypted. An update writes a new archive. If something cannot be copied without loss, such as encrypted items or ZIP comments, the update is refused and the old archive stays intact. The commands below create a ZIP, add a second file and open the archive in the panel, where F5 extracts the selected files.

  ```text
  arc:c -t:zip out.zip first.txt
  arc:u out.zip second.txt
  arc:out.zip
  ```

- `luamacro` is the original LuaMacro adapted to POSIX. It includes its LuaFar and the original Lua 5.1.5 in one library. Its load and functional tests have passed on x64 and ARM64. For a quick check, type `lua:far.Message("OK")` in Far's command line and press Enter. A message box with `OK` should appear. LuaJIT and its `ffi` library are unavailable. So are `win.ShellExecute`, `win.GetRegKey`, `win.SetRegKey` and `win.GetConsoleScreenBufferInfo`. Macros that rely on Windows paths, programs or DLLs need changes. Binary Lua modules are not supported, even as native `.so` files, because the plugin does not export the Lua C API.
- The output directory is fixed. Accepted command line variables: `CC`, `CXX`, `GCC_PREFIX`, `DEBUG`, `USERC`, `USERCPP`, `INSTALL_DIR` (an absolute path, only for the `install` target), `LUA_DIR`. All others are errors, as well as `-e`, `-i` and `-t`.
- `plugins/common/posix/windows.h` has only the types and string functions used by the ported plugins. The no stubs rule applies there too. Comparison is ordinal, not linguistic.
- File names must be converted with `plugins/common/posix/native_name.hpp`: the rules are the same as in `os::fs`, including the names that are not UTF-8.
- Link with `-z defs`: an API that is not ported is a build error.

Plugin loader (`plclass`, `os::rtdl`) on Linux:
- This is the original `native_plugin_factory`. The tests cover what it calls: on the ported plugins they find the exports, load the original `native_plugin_module`, look up the functions, call `GetGlobalInfoW` and unload it. What follows, from `SetStartupInfoW` on, has been tested in the running Far only with the plugin operations listed above.
- Linux does not load OEM plugins from Far 1.x. The `-u` option for their registry settings is available only on Windows.
- A plugin is a `*.so` file (the case matters) that exports `GetGlobalInfoW`. As in Windows, the search only reads the file (`os::rtdl::find_export`, libelf): nothing is loaded or executed. Executables, libraries for other architectures, libraries without section headers, pipes and devices are not plugins. The reason is in the log.
- Modules are loaded with `RTLD_NOW | RTLD_LOCAL`: a missing dependency or symbol is an error with the text from `dlerror`. The directory of the plugin is not searched for its dependencies, use `RUNPATH` with `$ORIGIN`.
- Only the functions of the module itself are its exports, not those of its dependencies.
- `dlclose` does not guarantee that the library is unloaded, e.g. if it has `STB_GNU_UNIQUE` symbols. The tests check that the ported plugins are unloaded.
- C++ exceptions from plugins are handled as in Windows. There is no SEH: a crash in a plugin is a crash of Far.

Exceptions and crashes (`exception_handler`) on Linux:
- C++ exceptions, including those from plugins, go through the original `cpp_try`, `exception_ptr` and handlers. Uncaught exceptions and `std::terminate` produce the full report, then Far exits. Plugins can still be unloaded after an exception.
- The values of thrown numbers, `std::string` and `std::wstring` are in the report. For everything else, including `char const*` and `wchar_t const*`, there is only the type: a pointer can be invalid, and reading it could crash the report.
- Without the UI the message and the choices are in the terminal. If nobody can answer (standard input or error is not a terminal, end of file, Far is in the background), Far prints the message and exits with code 1.
- If the full report cannot be created, e.g. there is no memory, Far writes the type of the exception to standard error and calls `abort()`, see below.
- The report is `CrashLogs/<name>/bug_report.txt` in the local profile. It contains the exception, the system information, the threads, the modules and the stack of the place where the exception was caught: the ABI does not expose the stack at the throw site. There are no registers, disassembly or stacks of other threads. The folder is not opened automatically.
- `SIGSEGV`, `SIGBUS`, `SIGFPE`, `SIGILL` and `SIGABRT` restore the terminal and write a short report to `CrashLogs/crash_<time>_<pid>.txt`, and its path to standard error. It has the version, the signal and its code, the fault address or the sender, the thread, `RIP`, `RSP` and `EFLAGS`. There is no stack, because `backtrace` is not async-signal-safe: use a core dump or a debugger. The other registers are omitted, because they can hold user data. Then the default action follows, so the exit status and the core dump are the same as without Far's handler. There is no dialog and no way to continue: after such a signal only async-signal-safe functions may be used.
- If a report cannot be saved, all of it goes to standard error, not to the clipboard. This includes a profile path longer than the system limit (`PATH_MAX`, 4096 bytes): it is never truncated.
- Reports are readable only by the user (0600) and never overwrite existing files. They do not include the command line, the environment or memory contents, but the exception text and paths can contain user data. Far does not create memory dumps; core dumps are up to the system settings.
- A stack overflow is reported only in the main thread: other threads have no alternate signal stack.
- Signals that already have a handler are left alone. `-x` disables the reports: only the terminal is restored.
- The tests run every crash in a child process with core dumps disabled. The exception dialog is not tested. `exception_handler_test.cpp` is only compiled: its test needs the original `Plugin` class and `unhandled_exception_filter`, and these need the whole user interface.

Startup (`main.cpp`) on Linux:
- This is the original entry point of `Far`. Startup with the panels and the exit with F10 were tested in the running Far.
- The arguments are read from `/proc/self/cmdline`: they can be needed before `main()`.
- Only `-` starts a switch: `/` starts a path. Use `./-name` for names that start with `-`.
- Default profile: `$XDG_CONFIG_HOME/Far Manager/Profile` (`~/.config`), local profile: `$XDG_STATE_HOME/Far Manager/Profile` (`~/.local/state`). Missing directories are created with the default permissions (`umask`), not with 0700 recommended by the XDG specification. The unit tests create them in the same way as `InitProfile`, but do not run `InitProfile` itself.
- `%NAME%` is expanded in the same way as in Windows, but the names are case-sensitive.
- Not applicable, Windows only: SEH and vectored handlers, CRT reports and the invalid parameter handler, `SetErrorMode`, the low-fragmentation heap, `RegisterApplicationRestart`, `SetConsoleKeyShortcuts`.
- `exception.cpp` uses logging and stack traces. Linux system errors come from `errno`. `new_handler` handles failed C++ allocations through `std::set_new_handler`. On a terminal Enter retries and Esc declines (followed by Enter in canonical mode). Without a terminal it throws `std::bad_alloc`. This does not cover `malloc`.
### Running commands on Linux

- Far evaluates `IF [NOT] EXIST` and `IF [NOT] DEFINED`. Simple names can use Far associations. Shell commands go to `System.Executor.Comspec` (default `$SHELL`, fallback `/bin/sh`). In `ComspecArguments`, `{0}` must occur once as a separate argument. Aliases depend on the non-interactive shell. There are no DOSKEY aliases.
- The panel runs regular files with execute permission directly. Documents, URLs and folders use `xdg-open`. Each name is a single argument even with spaces or shell metacharacters. Panel paths in command history use POSIX shell quoting.
- The child gets Far’s working directory and takes control of the terminal for foreground commands. Far waits for termination, restores the terminal even after an error or signal and reports `128 + signal number` for signal termination. Far has no job table and immediately resumes a stopped foreground group (Ctrl+Z).
- `no_wait` starts a separate session with standard streams connected to `/dev/null`. It opens no terminal window. `RunAs` returns `ENOTSUP`. This requires glibc 2.35 or later with `posix_spawn_file_actions_addtcsetpgrp_np`.

### Logging (`log`) on Linux

- Far retains its log levels, filtering, `sync` and `async` modes and support for multiple sinks. The environment variable names contain dots, so use `env` in Bash instead of `export`. Run the example below in the directory with `Far`.

  ```sh
  env far.log.sink=file far.log.level=debug far.log.sink.file.path=/tmp ./Far
  ```

- `far.log.sink`: one of the names below or several, e.g. `file,console`. `far.log.sink.<name>.mode`: `async` (default) or `sync`. `far.log.trace.level` and `far.log.trace.depth` control the stack traces.
- `file`: a new `.txt` file in `far.log.sink.file.path`, by default in the current directory. UTF-8 with the BOM, LF. Invalid bytes of file names are written as they are. The permissions are subject to `umask`, and the log can contain paths and command lines.
- `stdout`: UTF-8. If Far is started with its interface, the output must be redirected to a file or a pipe, otherwise the sink is refused: it is the same screen. If writing fails, e.g. the disk is full, the rest of the log is silently lost.
- `console`: only with the interface. Far keeps the last 9999 lines in memory, and the `far:log` command or Ctrl+Shift+L shows them in place of the panels. New messages appear immediately. The arrows, PgUp, PgDn, Home, End and the wheel scroll, Esc returns. Long lines are not wrapped. Everything is gone when Far exits.
- The `debug` sink uses `os::debug::print` to write messages to standard error (`stderr`).
- `pipe` is Windows only, and so is the separate viewer (`/service:log_viewer`): there is no standard way to open a new terminal window. Use `file` and `tail -f` instead. Debug messages of other libraries cannot be intercepted either.
- An unknown or refused sink turns the logging off without a message, same as in Windows. In a composite one it is skipped, and the others get a warning.
- In the `async` mode the last messages are lost if a signal ends the process. Use `sync` to investigate crashes.
- The log begins with the kernel version and `PRETTY_NAME` from `os-release` (`platform.version`), without the host name.
- `mix.cpp` uses the logger. Some modules, including `console.cpp`, still omit log messages on Linux.

### System and directory notifications on Linux

- The original message queue wakes the input loop. Changes to `/proc/self/mountinfo` request a fresh mount list. The listener also watches `/etc/localtime` and `/etc/locale.conf` with inotify to invalidate Far’s locale cache. The process keeps its current locale and inherited environment.
- The information panel shows the host name, effective user, current mount and physical memory from `/proc/meminfo` (MemTotal and MemAvailable). With power status enabled, it reads `/sys/class/power_supply` and lists each system battery separately. Remaining time is shown only when the driver reports it.
- Power notifications depend on kernel `power_supply` events while a subscriber is active. There is no periodic battery check. If a container blocks a source, the other sources still work.
- `FileSystemWatcher` uses inotify for one directory and its immediate entries. It groups ordinary changes into at most one refresh request per second. Moving or removing the directory, unmounting it or overflowing the queue invalidates the watch and requests a refresh immediately. On refresh, `restart_if_needed()` retries the original path.


Sorting (`string_sort`) on Linux:
- Ordinal order compares character values. Invariant order uses ICU `root` and puts uppercase letters before lowercase letters. Linguistic order uses `LC_ALL`, `LC_COLLATE` or `LANG`, in that order. For Polish collation, set e.g. `LC_COLLATE=pl_PL.UTF-8` with `LC_ALL` unset.
- By default linguistic order ignores case and compares digit runs as numbers. For equal numbers more leading zeroes sort first. ICU splits runs longer than 254 significant digits into chunks. In linguistic order names with invalid UTF-8 bytes follow valid names and use ordinal comparison with the selected options.

### Terminal progress and notifications

- Far sends `OSC 9;4` for progress, pause, error and indeterminate states. A terminal that supports this sequence decides how to display it. Far skips progress on the Linux virtual console (`TERM=linux`).
- `taskbar::flash()` sends the terminal bell (`BEL`). The terminal decides whether to flash, ring or stay silent, including when focused. Neither progress nor the bell is sent to redirected output or with `TERM=dumb`.
