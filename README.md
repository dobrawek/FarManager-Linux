[Polski](README-PL.md) | [Русский](README-RU.md)

[![Far Manager][logo-img]][logo-url]

# Far Manager Multiplatform

[![Port artifacts][ci-img]][ci-url]

Far Manager is a fast, keyboard-driven file manager with two panels and a built-in viewer and editor. This fork of the original [FarGroup/FarManager][upstream] runs natively on Windows, Linux and Apple Silicon Macs.

| Platform | Architecture | Plugins | Artifact |
|-|-|-|-|
| Windows | x64 | 16 | `FarManager-windows-x64` |
| Windows | ARM64 | 16 | `FarManager-windows-arm64` |
| Linux (experimental) | x64 | 16 | `FarManager-linux-x64` |
| Linux (experimental) | ARM64 | 16 | `FarManager-linux-arm64` |
| macOS 26 or later (experimental) | Apple Silicon ARM64 only | 16 | `FarManager-macos-arm64` |

## Download

1. Sign in to GitHub and open the [Port artifacts workflow][ci-url].
2. Select a successful run on the `linux` branch and download the package for your system from the **Artifacts** section.
3. Unzip the file downloaded from GitHub, then unpack the ZIP or TAR archive inside it.

Artifacts expire after a while. If a package is no longer available, pick a newer run. Packages from older runs can contain fewer plugins than the table shows.

## Run

Run these commands from the unpacked folder and keep its files together.

**Windows**

```powershell
.\Far.exe
```

**Linux**

```sh
./Far
```

**macOS**

```sh
open Far.app
```

To use Far in your own terminal instead of the app window, start the bundled executable directly.

```sh
./Far.app/Contents/Resources/Far/Far
```

The downloadable app currently requires macOS 26 or later on Apple Silicon. It includes ICU, so it does not need Homebrew. It is signed ad hoc and not notarized, so macOS may block the first launch. If you trust the download, allow it in **System Settings → Privacy & Security**.

## macOS highlights

- **Native menu bar.** Far.app mirrors the Left, Files, Commands, Options and Right menus from F9, with localized names, checkmarks and shortcut hints.
- **Touch Bar.** F1–F12 show Far's own key captions and follow Control, Option and Shift.
- **Terminal.app.** Panels now redraw correctly in Apple's terminal.

## Good to know

- The Linux and macOS builds use native versions of `arclite`, `luamacro`, `network`, `proclist`, `emenu` and `farcmds`. They do not offer everything the Windows versions do. The Windows versions remain in place.
- `network` shows only shares that the system has already mounted. `proclist` shows only local processes. `emenu` has a text menu without commands added by other applications.
- Native `arclite` uses the system libarchive instead of `7z.dll`, so the available formats and options differ from Windows. It cannot create self-extracting Windows archives. To try it, type the commands below in Far's command line. They create a ZIP, add a second file and open the archive in the panel, where F5 extracts the selected files.

  ```text
  arc:c -t:zip out.zip first.txt
  arc:u out.zip second.txt
  arc:out.zip
  ```

- Native `luamacro` is the original LuaMacro with its LuaFar library, adapted to Linux and macOS and built with the original Lua 5.1.5. To try it, type `lua:far.Message("OK")` in Far's command line and press Enter. A message box with `OK` should appear.
- LuaJIT and its `ffi` library are unavailable in native `luamacro`, and so are Windows-only functions such as `win.ShellExecute` and the registry functions. Macros that use them or rely on Windows paths, programs or DLLs need changes. Binary Lua modules are not supported, even as native `.so` files, because the plugin does not export the Lua C API.
- Linux packages are built on Ubuntu 26.04 and use system libraries, so they may not start on other distributions.
- The menu bar integration and custom Touch Bar captions require Far.app. Terminal.app can show only the standard F1–F12 keys.
- For Alt shortcuts in a macOS terminal, configure Option to send Esc.
- Intel Macs are not supported.

See the detailed notes for [Linux](far/README.linux.md), [macOS](far/README.macos.md), [Far.app](macos/README.md) and [macOS plugins](plugins/README.mac.md).

## Build from source

Clone this repository and run the commands from its root.

### Windows

Open [`_build/vc/far.slnx`](_build/vc/far.slnx) in Visual Studio. The [workflow file](.github/workflows/port-artifacts.yml) shows how the x64 and ARM64 packages are built with LLVM-MinGW.

### Linux

Install the [required packages](far/README.linux.md), including GCC 14 or later and `libarchive-dev`, then build Far with its plugins. The first command downloads Lua 5.1.5 if needed, verifies it and finds the directory required by `luamacro`.

```sh
LUA_DIR=$(python3 plugins/prepare-lua.py)
export LUA_DIR
make -C far -f makefile_gcc_linux ENABLE_TESTS=0 -j8 far
./far/Release.64.linux.notests.gcc/Far
```

On ARM64 the output directory is `far/Release.ARM64.linux.notests.gcc`.

### macOS

You need an Apple Silicon Mac, Apple Clang 21, Python 3.9 or later and Homebrew. Local builds use ICU from Homebrew and need it at run time. Only the headers of Homebrew libarchive are used, because `arclite` links to the library supplied with macOS.

```sh
brew install icu4c gawk libarchive
LUA_DIR=$(python3 plugins/prepare-lua.py)
export LUA_DIR
python3 far/build-mac.py
python3 plugins/build-mac.py
./mac-build/Far
```

Building Far.app also requires Swift 6.2 or later and SwiftTerm 1.99.8 at the pinned commit. The app wrapper supports macOS 13 or later, but the bundled Far executable can require a newer system. The current CI build targets macOS 26. Build Far and its plugins first, then run these commands.

```sh
git clone https://github.com/migueldeicaza/SwiftTerm.git mac-build/vendor/SwiftTerm
git -C mac-build/vendor/SwiftTerm checkout 4f6daccd1c63da27deac354d112472d3299627a1
./macos/build.sh
open mac-build/Far.app
```

## Original project and community

Far Manager is developed by [FarGroup and its contributors][upstream]. This fork builds on their work and keeps the original [license](LICENSE).

The channels below belong to the original project. Please do not use them for problems specific to this fork.

- [Website][logo-url]
- [Plugins API documentation](https://api.farmanager.com/)
- [English forum](https://enforum.farmanager.com/) and [Russian forum](https://forum.farmanager.com/)
- [Bug tracker](https://bugs.farmanager.com/)
- [Developer mailing list in English](https://groups.google.com/group/fardeven) and [in Russian](https://groups.google.com/group/fardev)
- [Commits mailing list](https://groups.google.com/group/farcommits)

[logo-img]: ./logo.svg
[logo-url]: https://www.farmanager.com
[upstream]: https://github.com/FarGroup/FarManager
[ci-img]: https://github.com/dobrawek/FarManager-Multiplatform/actions/workflows/port-artifacts.yml/badge.svg?branch=linux
[ci-url]: https://github.com/dobrawek/FarManager-Multiplatform/actions/workflows/port-artifacts.yml
