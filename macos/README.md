# Optional native Far.app (Apple Silicon)

AppKit hosts the original Far executable in SwiftTerm's `LocalProcessTerminalView`.
Terminal.app configuration is unaffected. No Far2l code or private APIs are used.
Requires native arm64 macOS, Swift 6.2+, and the original Far build with
languages, help files and Plugins in `mac-build/`. The app wrapper targets
macOS 13+, but the bundled Far executable can require a newer system. The
current CI artifact targets macOS 26.

Build Far and the plugins first as described in
[the macOS build instructions](../far/README.macos.md). The plugin build needs
the Homebrew libarchive headers and `LUA_DIR`.

SwiftTerm must already be cloned at `mac-build/vendor/SwiftTerm`, version 1.99.8,
commit `4f6daccd1c63da27deac354d112472d3299627a1`. The package uses a local path,
not a remote SwiftTerm dependency. SwiftPM still resolves SwiftTerm's transitive
packages; network access may be needed on the first build.

From the repository root:

```sh
./macos/build.sh --prepare
CLANG_MODULE_CACHE_PATH="$PWD/mac-build/app-module-cache" swift build --package-path mac-build/app-package --scratch-path mac-build/app-build --cache-path mac-build/app-cache --config-path mac-build/app-config --security-path mac-build/app-security -c release --arch arm64
./macos/build.sh
mac-build/Far.app/Contents/MacOS/FarApp --smoke-test
```

`build.sh` builds release arm64, runs unit tests, copies Far, all `.lng` and `.hlf`
files and Plugins, signs nested Mach-O files and the app ad hoc, and verifies the
signature. It produces `mac-build/Far.app`; it does not install it. `--smoke-test`
on the build script also runs the app smoke test after packaging. Build without
network access by fetching the dependencies first with the command above.
All SwiftPM state is staged under ignored `mac-build/`, including its lockfile.
Keep that generated Package.resolved to reproduce transitive dependency versions.
Do not use plain `swift build` inside `macos/` if you want to avoid local artifacts.

Normal launches start Far in the user's home directory. Far retains its existing
XDG profile behavior (`~/.config/Far Manager/Profile` and
`~/.local/state/Far Manager/Profile` by default), outside the application bundle.
Closing the window or quitting terminates the child. Exiting Far closes the app.

## Native menu bar

Far.app mirrors the five F9 menus (Left, Files, Commands, Options and Right)
in the macOS menu bar. Far supplies the localized names, custom view modes,
separators, checkmarks and shortcut hints. Keyboard input still goes through
the terminal. Menu commands are available while the file panels are active.

The app sets `FAR_NATIVE_MENU=1` and uses the same private session directory
as the Touch Bar. Far atomically replaces `menu.tsv` and listens on `menu.pipe`
in its terminal input loop. Each selection is a 32-bit little-endian word
with a 16-bit menu generation followed in significance by the 8-bit group
and row indices. Far validates the selection against the active F9 menu before
running its normal handler. Captions never become input or shell commands.

## Touch Bar

One custom item contains twelve compact buttons. Every button keeps its F number
on the first line; the second line displays Far's localized caption. Long captions
truncate visually, with the full caption in the accessibility label. Active
Control, Option and Shift appear as standard macOS symbols beside the F number.
The row is sampled at click time and updated every 100 ms, including modifier
changes that occur without keydown or while another application is active.
No Touch Bar hardware is required to use the normal terminal window.

Each app session creates a unique mode-0700 directory with `mkdtemp` and passes an
absolute `FAR_TOUCHBAR_FILE` pointing to `labels.tsv` inside it. Far's writer must
atomically rename a UTF-8 snapshot into place on keybar redraw only. The snapshot
has eight newline-separated rows, each with twelve tab-separated captions; an
optional final newline is accepted. Row bits: Shift=1, Alt=2, Ctrl=4. Empty
captions are valid. Missing or malformed snapshots leave the last valid labels
(or bare F numbers) visible. A 100 ms stat poll reads only changed files; size is
limited to 128 KiB and control characters are rejected. The session directory is
removed on normal exit; a force-killed process can leave its private directory.

Captions never control input. The fixed encoder uses SS3 P/Q/R/S for plain F1–F4,
CSI 1;modifier P/Q/R/S for modified F1–F4, and CSI 15/17/18/19/20/21/23/24 with
optional `;modifier` and final `~` for F5–F12. The xterm modifier parameter is
1 + Shift + 2*Option + 4*Control. Command is not transmitted as a Far modifier.

## Checks

Unit tests cover all 96 fixed sequences, all label rows, Unicode, empty captions,
and malformed or control-containing snapshots. The isolated `--smoke-test` runs
the actual bundled Far through SwiftTerm's PTY with private HOME, profile and
panel directories. It invokes Make folder through the native Files menu and
verifies the resulting directory. It requires the Far label writer. It observes a marker in
real rendered panels, checks the twelve production buttons against all eight
caption rows, clicks F7 through the production target/action to create a folder,
verifies the folder on disk and in rendered panels, then clicks F10 and checks a
successful child exit. Failure or timeout exits nonzero; success prints PASS.
It also clicks all 96 function/modifier combinations through the production
buttons into a raw PTY receiver and compares the received bytes. Only F7 and F10
are exercised as actions inside Far; all other Far actions remain untouched. Run in a logged-in GUI session. Physical Touch
Bar layout and modifier tracking should additionally be checked on hardware (or
Xcode's Touch Bar simulator using its public developer UI).

## Local app and CI artifact

The original Far links Homebrew ICU libraries. The local app produced by
`build.sh` keeps those runtime dependencies and is not a standalone distribution
to other Macs.

For the `FarManager-macos-arm64` CI artifact, `package.py` copies that app, adds
ICU and the licenses, signs the copy ad hoc and verifies the extracted ZIP.
The Lua license comes from `plugins/build-mac.py`. Libarchive is not bundled.
ArcLite must link to the library supplied with macOS, and the package check
rejects any other copy.
The result does not need Homebrew and is not notarized. Its minimum macOS
version in `Info.plist` is the highest one required by any bundled Mach-O file,
currently macOS 26. Run this command after `build.sh` to make a package locally.

```sh
python3 macos/package.py mac-build/FarManager-macos-arm64.zip
```
