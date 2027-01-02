# Native macOS ARM64 build (experimental)

[Polski](README.macos-PL.md)

**Experimental.** Builds the original Far sources as a native terminal program on Apple Silicon (ARM64). Only native ARM64 macOS is supported. Intel Macs are unsupported and there are no Intel plans. Windows and Linux build files are unchanged.

### Requirements and build

- An ARM64 Mac with Xcode / Command Line Tools providing Apple Clang 21, libc++ with C++23 support, and a macOS SDK selected by `xcrun`. Older toolchains have not been validated.
- Python 3.9+ and GNU awk (`gawk`) in `PATH`.
- Homebrew ICU (`icu4c`) at `/opt/homebrew/opt/icu4c`. This path is fixed in the Far build driver. System `m4` and GNU make 3.81, supplied with macOS, are used. No separate installation of a newer make is needed.
- Homebrew `libarchive` for the headers missing from the macOS SDK. `arclite` links to the system `/usr/lib/libarchive.2.dylib`, so Homebrew libarchive is not needed at run time.
- The original Lua 5.1.5 prepared by `plugins/prepare-lua.py`. The script needs `curl` for the first download and verifies the archive. `LUA_DIR` must point to its result when the plugins are built.

Install the Homebrew dependencies, then build and run from the repository root using the following commands.

```sh
brew install icu4c gawk libarchive
LUA_DIR=$(python3 plugins/prepare-lua.py)
export LUA_DIR
python3 far/build-mac.py
python3 plugins/build-mac.py
./mac-build/Far -h
./mac-build/Far -s mac-build/profile mac-build/profile
```

The two `build-mac.py` commands build Far and the plugins separately. Far uses Apple `/usr/bin/clang++`, bundled SQLite, system frameworks and ICU, with at most five compiler jobs. The plugin driver uses at most two jobs and verifies each library. Neither driver downloads or installs dependencies.

The executable, languages, help and `Plugins/` are in `mac-build/`. Keep them together. Objects and diagnostics also stay there. Far build commands and failures are recorded in `mac-build/progress.txt`. Use the following command to check individual translation units without linking.

```sh
python3 far/build-mac.py main.cpp locale.cpp
```

### Running in a terminal

Use an interactive UTF-8 terminal. `-h` prints help. `-s <profile> [<localprofile>]` selects configuration directories (the example keeps both under `mac-build/`). `-e <file>` opens the editor, `-v <file>` opens the viewer, and `-ro` uses read-only configuration. `-p<path>` selects a plugin directory. Normally Far finds `Plugins` next to the executable.

Configure the terminal to send Option as Esc (an Esc prefix) for Alt+F1, Alt+F2 and Alt+letter. Function keys must reach the terminal. Use Fn if macOS assigns them to system actions. Modifier reporting depends on the terminal. The key bar can follow held Ctrl, Alt and Shift in an external terminal with kitty keyboard protocol press/release reports. The PTY checks below do not establish compatibility with every terminal.

Terminal.app can show standard F1–F12 on the Touch Bar through the macOS system setting for function keys. It does not display Far's custom keybar captions.

### Optional Far.app

The optional AppKit application hosts the original Far executable through SwiftTerm. It requires native ARM64 macOS 13+, Swift 6.2+, and a local SwiftTerm 1.99.8 checkout at `mac-build/vendor/SwiftTerm` pinned to commit `4f6daccd1c63da27deac354d112472d3299627a1`. Follow [the app build instructions](../macos/README.md), including dependency preparation, then run `./macos/build.sh` from the repository root to produce `mac-build/Far.app`. SwiftPM may need network access for transitive dependencies on the first build.

Its native `NSTouchBar` shows F1–F12 with real localized Far keybar titles for eight modifier groups. These are plain, Shift, Alt, Shift+Alt, Ctrl, Ctrl+Shift, Ctrl+Alt and Ctrl+Alt+Shift. Option maps to Alt. Command is not a Far modifier. No Touch Bar hardware is required for the terminal window. Physical layout and modifier tracking still need hardware or simulator checks as described in the app documentation.

### Verified status

On the development ARM64 Mac, all 147 translation units compiled and Far linked. An isolated PTY check covered `Far -h`, both panels, F5 copying of a Polish UTF-8 file, Alt+F1 / Alt+F2, Alt+letter, opening Compare from F11, and exit through F10. Opening Compare in Far is not an end-to-end comparison test.

The plugin driver checks that every plugin builds and loads, and runs the functional suites. The suites for Compare, FileCase, HlfViewer, LuaMacro, TmpPanel and FARCmds have passed on Mac, with filesystem-dependent skips where applicable. A Lua macro has also been run with F9 in Far. ArcLite has been used in Far to open a ZIP, extract from it with F5, create a ZIP and add a file to it. The CRC and contents of the files in the new ZIP were checked independently. No functional suite result is recorded here yet for ArcLite, EMenu, Network and ProcList. These suites are separate from the Far PTY checks and are not full interactive validation. See [plugin build and verification details](../plugins/README.mac.md).

Ctrl+A Finder Hidden handling using `UF_HIDDEN` is verified. Hidden status includes both the Finder flag and a leading dot. Clearing the flag does not rename a dotfile or make it visible. FSEvents panel updates for changes to existing files in place are also verified.

Trash uses the native `NSFileManager` bridge. Finder **Put Back** has not been successfully verified, so restoration through Finder is not established.

### Limitations

- The native ArcLite, EMenu, FARCmds, LuaMacro, Network and ProcList do not offer everything the Windows versions do. ArcLite uses the system libarchive instead of `7z.dll` and cannot create self-extracting Windows archives. The restrictions and an ArcLite example are in [the plugin documentation](../plugins/README.mac.md#available-plugins).
- File operations use the current process's permissions, without elevation. Far's own process list, which is separate from the ProcList plugin, reads names through libproc. Termination requires permission to acquire a Mach task port. Entries without that permission remain visible but cannot be terminated.
- The checks above are smoke checks and selected functional tests, not exhaustive validation of commands, terminals or filesystem operations.
