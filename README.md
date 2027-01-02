|[Polski](README-PL.md)|[Русский](README-RU.md)|
|-|-|

[![Header][logo-img]][logo-url]

### Far Manager
| | AppVeyor | Azure |
|-|-|-|
| VS | [![AppVeyor][VS-AppVeyor-img]][VS-AppVeyor-url] | [![Azure Pipelines][VS-Azure-img]][VS-Azure-url] |
| GCC | [![AppVeyor][GCC-AppVeyor-img]][GCC-AppVeyor-url] | TBD |
| Clang | [![AppVeyor][Clang-AppVeyor-img]][Clang-AppVeyor-url] | TBD |


### Far Manager — what is it?
Far Manager is a program for managing files and archives in Windows operating systems. Far Manager works in text mode and provides a simple and intuitive interface for performing most of the necessary actions:
* viewing files and directories;
* editing, copying and renaming files;
* and many other actions.

### Customize it
Far Manager has a multi-language, easily configurable interface. File system navigation is made easier through the use of color highlighting and sort groups.

### Your task — your way
The functionality of Far Manager is greatly extended by external DLL modules — plugins (made possible by a special set of interfaces — the [Plugins API](https://api.farmanager.com/)). For example: archive support, FTP client, temporary panel and network browser are all implemented as plugins included in the standard distribution of Far.

### Linux (experimental)
The same Far sources can also be built as a native Linux terminal program for x86_64 and ARM64. The Windows build is unchanged. The [Port artifacts](.github/workflows/port-artifacts.yml) workflow makes packages for Windows and Linux, x64 and ARM64.

```sh
make -C far -f makefile_gcc_linux ENABLE_TESTS=0 -j8 far
./far/Release.64.linux.notests.gcc/Far
```

On ARM64 the directory is `Release.ARM64.linux.notests.gcc`.

Not everything from Windows is available: for example, 10 of 16 plugins are ported. See [requirements, test status and limitations](far/README.linux.md).


### macOS (experimental)
Native terminal build for Apple Silicon (ARM64). Only native ARM64 macOS is supported. Intel Macs are unsupported and there are no Intel plans. Requires Xcode / Command Line Tools with Apple Clang 21 and C++23 support, Python 3.9+, and Homebrew `icu4c` and `gawk`.

Run these commands from the repository root.

```sh
python3 far/build-mac.py
python3 plugins/build-mac.py
./mac-build/Far -s mac-build/profile mac-build/profile
```

The second command builds and verifies 11 ported plugins, including FARCmds. Five functional suites pass on Mac. Configure the terminal to send Option as Esc for Alt shortcuts. See [requirements, terminal options, test status and limitations](far/README.macos.md).


An optional native `Far.app` is built with `./macos/build.sh` using a local SwiftTerm checkout as described in [the app build instructions](macos/README.md). Its `NSTouchBar` displays real Far keybar titles for all eight Ctrl, Alt and Shift modifier groups. Terminal.app can show standard F1–F12 through the macOS system setting, but cannot show Far’s custom captions.

Ctrl+A Finder Hidden (`UF_HIDDEN`) and FSEvents updates for files changed in place are verified. Dotfiles remain hidden by name. Trash uses a native `NSFileManager` bridge. Finder **Put Back** has not been successfully verified.

#### Support forum
https://enforum.farmanager.com/<br/>
https://forum.farmanager.com/

#### Bug tracker
https://bugs.farmanager.com/

#### Developers mailing list (english)
https://groups.google.com/group/fardeven<br/>
<fardeven@googlegroups.com>

#### Developers mailing list (russian)
https://groups.google.com/group/fardev<br/>
<fardev@googlegroups.com>

#### Commits mailing list
https://groups.google.com/group/farcommits<br/>
<farcommits@googlegroups.com>

#### Source code
https://github.com/FarGroup/FarManager

[logo-img]: ./logo.svg
[logo-url]: https://www.farmanager.com
[VS-AppVeyor-img]: https://ci.appveyor.com/api/projects/status/6pca73evwo3oxvr9?svg=true
[VS-AppVeyor-url]: https://ci.appveyor.com/project/FarGroup/farmanager/history
[GCC-AppVeyor-img]: https://ci.appveyor.com/api/projects/status/k7ln3edp8nt5aoay?svg=true
[GCC-AppVeyor-url]: https://ci.appveyor.com/project/FarGroup/farmanager-5lhsj/history
[Clang-AppVeyor-img]: https://ci.appveyor.com/api/projects/status/pvwnc6gc5tjlpmti?svg=true
[Clang-AppVeyor-url]: https://ci.appveyor.com/project/FarGroup/farmanager-tgu1s/history
[VS-Azure-img]: https://img.shields.io/azure-devops/build/FarGroup/66d0ddcf-a098-4b98-9470-1c90632c4ba3/1.svg?logo=azuredevops
[VS-Azure-url]: https://dev.azure.com/FarGroup/FarManager/_build?definitionId=1
