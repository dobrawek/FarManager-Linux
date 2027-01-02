# Native macOS ARM64 build (experimental)

[Polski](README.macos-PL.md)

**Experimental.** Builds the original Far sources as a native terminal program on Apple Silicon (ARM64). macOS x64 is not supported yet. Windows and Linux build files are unchanged.

### Requirements and build

- An ARM64 Mac with Xcode / Command Line Tools providing Apple Clang 21, libc++ with C++23 support, and a macOS SDK selected by `xcrun`. Older toolchains have not been validated.
- Python 3.9+ and GNU awk (`gawk`) in `PATH`.
- Homebrew ICU (`icu4c`) at `/opt/homebrew/opt/icu4c`. This path is fixed in the Far build driver. System `m4` and GNU make 3.81, supplied with macOS, are used. No separate installation of a newer make is needed.

Install the Homebrew dependencies, then build and run from the repository root using the following commands.

```sh
brew install icu4c gawk
python3 far/build-mac.py
python3 plugins/build-mac.py
./mac-build/Far -h
./mac-build/Far -s mac-build/profile mac-build/profile
```

The two Python commands build Far and the plugins separately. Far uses Apple `/usr/bin/clang++`, bundled SQLite, system frameworks and ICU, with at most five compiler jobs. The plugin driver uses at most two jobs and verifies each library. Neither driver installs dependencies.

The executable, languages, help and `Plugins/` are in `mac-build/`. Keep them together. Objects and diagnostics also stay there. Far build commands and failures are recorded in `mac-build/progress.txt`. Use the following command to check individual translation units without linking.

```sh
python3 far/build-mac.py main.cpp locale.cpp
```

### Running in a terminal

Use an interactive UTF-8 terminal. `-h` prints help. `-s <profile> [<localprofile>]` selects configuration directories (the example keeps both under `mac-build/`). `-e <file>` opens the editor, `-v <file>` opens the viewer, and `-ro` uses read-only configuration. `-p<path>` selects a plugin directory. Normally Far finds `Plugins` next to the executable.

Configure the terminal to send Option as Esc (an Esc prefix) for Alt+F1, Alt+F2 and Alt+letter. Function keys must reach the terminal. Use Fn if macOS assigns them to system actions. Modifier reporting depends on the terminal. The key bar can follow held Ctrl, Alt and Shift only with kitty keyboard protocol press/release reports. The PTY checks below do not establish compatibility with every terminal.

### Verified status

On the development ARM64 Mac, all 147 translation units compiled and Far linked. An isolated PTY check covered `Far -h`, both panels, F5 copying of a Polish UTF-8 file, Alt+F1 / Alt+F2, Alt+letter, opening Compare from F11, and exit through F10. Opening Compare in Far is not an end-to-end comparison test.

All 10 ported plugins passed independent build and load checks. Functional suites passed for Compare, FileCase, HlfViewer and TmpPanel, with filesystem-dependent skips where applicable. These are separate from the Far PTY checks, not full interactive validation of all plugins. See [plugin build and verification details](../plugins/README.mac.md).

### Limitations

- Only 10 of 16 plugins are ported. `arclite`, `luamacro`, `network`, `proclist`, `farcmds` and `emenu` are unavailable.
- The directory watcher detects membership changes (creation, deletion and renaming), not changes to existing files' contents. Refresh the panel manually with Ctrl+R when needed.
- Hidden files are identified by a leading dot, not Finder hidden flags.
- Far's trash does not record Finder restoration metadata. Finder's **Put Back** is unavailable for items trashed by Far.
- File operations use the current process's permissions, without elevation. The process list reads names through libproc. Termination requires permission to acquire a Mach task port. Entries without that permission remain visible but cannot be terminated.
- The checks above are smoke checks and selected functional tests, not exhaustive validation of commands, terminals or filesystem operations.
