[English](README.md) | [Русский](README-RU.md)

[![Far Manager][logo-img]][logo-url]

# Far Manager Multiplatform

[![Port artifacts][ci-img]][ci-url]

Far Manager to szybki, dwupanelowy menedżer plików obsługiwany z klawiatury, z wbudowaną przeglądarką i edytorem. Ten fork oryginalnego projektu [FarGroup/FarManager][upstream] działa natywnie w systemach Windows i Linux oraz na Macach z Apple Silicon.

| System | Architektura | Wtyczki | Artefakt |
|-|-|-|-|
| Windows | x64 | 16 | `FarManager-windows-x64` |
| Windows | ARM64 | 16 | `FarManager-windows-arm64` |
| Linux (eksperymentalnie) | x64 | 16 | `FarManager-linux-x64` |
| Linux (eksperymentalnie) | ARM64 | 16 | `FarManager-linux-arm64` |
| macOS 26 lub nowszy (eksperymentalnie) | tylko Apple Silicon ARM64 | 16 | `FarManager-macos-arm64` |

## Pobieranie

1. Zaloguj się do GitHuba i otwórz [workflow Port artifacts][ci-url].
2. Wybierz zakończony powodzeniem przebieg z gałęzi `linux` i pobierz pakiet dla swojego systemu z sekcji **Artifacts**.
3. Rozpakuj plik ZIP pobrany z GitHuba, a potem znajdujące się w nim archiwum ZIP lub TAR.

Artefakty po pewnym czasie wygasają. Jeśli pakiet nie jest już dostępny, wybierz nowszy przebieg. Pakiety ze starszych przebiegów mogą zawierać mniej wtyczek, niż podano w tabeli.

## Uruchamianie

Uruchom polecenie w rozpakowanym folderze i nie rozdzielaj jego plików.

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

Aby korzystać z Fara we własnym terminalu zamiast w oknie aplikacji, uruchom bezpośrednio dołączony program.

```sh
./Far.app/Contents/Resources/Far/Far
```

Aplikacja do pobrania wymaga obecnie macOS 26 lub nowszego na Macu z Apple Silicon. Zawiera ICU, więc nie potrzebuje Homebrew. Jest podpisana ad hoc i nie przeszła notaryzacji, dlatego macOS może zablokować pierwsze uruchomienie. Jeśli ufasz pobranemu plikowi, zezwól na jego otwarcie w **Ustawieniach systemowych → Prywatność i ochrona**.

## Najważniejsze funkcje w macOS

- **Natywny pasek menu.** Far.app odwzorowuje menu Lewy, Pliki, Polecenia, Opcje i Prawy spod F9, wraz z przetłumaczonymi nazwami, zaznaczeniami i skrótami.
- **Touch Bar.** Klawisze F1–F12 mają etykiety z Fara i reagują na Control, Option i Shift.
- **Terminal.app.** Panele poprawnie się odświeżają w systemowym terminalu Apple.

## Warto wiedzieć

- Kompilacje dla Linuksa i macOS używają natywnych wersji wtyczek `arclite`, `luamacro`, `network`, `proclist`, `emenu` i `farcmds`. Nie oferują one wszystkiego, co wersje dla Windows. Wersje dla Windows pozostają w projekcie.
- `network` pokazuje tylko zasoby już zamontowane przez system. `proclist` pokazuje tylko procesy lokalne. `emenu` ma menu tekstowe bez poleceń dodawanych przez inne aplikacje.
- Natywny `arclite` korzysta z systemowej biblioteki libarchive zamiast `7z.dll`, dlatego dostępne formaty i opcje różnią się od wersji dla Windows. Nie tworzy samorozpakowujących się archiwów dla Windows. Aby go wypróbować, wpisz poniższe polecenia w wierszu poleceń Fara. Tworzą one archiwum ZIP, dodają drugi plik i otwierają archiwum w panelu, gdzie F5 rozpakowuje zaznaczone pliki.

  ```text
  arc:c -t:zip out.zip first.txt
  arc:u out.zip second.txt
  arc:out.zip
  ```

- Natywny `luamacro` to oryginalny LuaMacro z biblioteką LuaFar, dostosowany do Linuksa i macOS i zbudowany z oryginalnym Lua 5.1.5. Aby go wypróbować, wpisz `lua:far.Message("OK")` w wierszu poleceń Fara i naciśnij Enter. Powinno pojawić się okno z komunikatem `OK`.
- W natywnym `luamacro` nie ma LuaJIT i jego biblioteki `ffi` ani funkcji dostępnych tylko w Windows, takich jak `win.ShellExecute` i funkcje rejestru. Makra, które ich używają albo zależą od ścieżek, programów lub bibliotek DLL z Windows, wymagają zmian. Binarne moduły Lua nie są obsługiwane, nawet jako natywne pliki `.so`, ponieważ wtyczka nie eksportuje API C języka Lua.
- Pakiety dla Linuksa powstają na Ubuntu 26.04 i korzystają z bibliotek systemowych, więc w innych dystrybucjach mogą się nie uruchomić.
- Integracja z paskiem menu i własne etykiety na Touch Barze wymagają Far.app. Terminal.app może pokazywać tylko standardowe klawisze F1–F12.
- Aby używać skrótów z Alt w terminalu macOS, ustaw wysyłanie Esc przez klawisz Option.
- Maki z procesorem Intel nie są obsługiwane.

Szczegóły opisują dokumenty dla [Linuksa](far/README.linux-PL.md) i [macOS](far/README.macos-PL.md) oraz dostępne po angielsku opisy [Far.app](macos/README.md) i [wtyczek dla macOS](plugins/README.mac.md).

## Budowanie ze źródeł

Sklonuj to repozytorium i uruchamiaj polecenia z jego katalogu głównego.

### Windows

Otwórz [`_build/vc/far.slnx`](_build/vc/far.slnx) w Visual Studio. Sposób budowania pakietów x64 i ARM64 za pomocą LLVM-MinGW pokazuje [plik workflow](.github/workflows/port-artifacts.yml).

### Linux

Zainstaluj [wymagane pakiety](far/README.linux-PL.md), w tym GCC 14 lub nowsze i `libarchive-dev`, a następnie zbuduj Fara razem z wtyczkami. Pierwsze polecenie w razie potrzeby pobiera Lua 5.1.5, sprawdza je i ustala katalog wymagany przez `luamacro`.

```sh
LUA_DIR=$(python3 plugins/prepare-lua.py)
export LUA_DIR
make -C far -f makefile_gcc_linux ENABLE_TESTS=0 -j8 far
./far/Release.64.linux.notests.gcc/Far
```

Na ARM64 katalog wynikowy to `far/Release.ARM64.linux.notests.gcc`.

### macOS

Potrzebujesz Maca z Apple Silicon, Apple Clang 21, Pythona 3.9 lub nowszego i Homebrew. Lokalnie zbudowany Far korzysta z ICU z Homebrew i wymaga go także podczas działania. Z libarchive z Homebrew używane są tylko pliki nagłówkowe, ponieważ `arclite` jest linkowany z biblioteką dostarczaną z macOS.

```sh
brew install icu4c gawk libarchive
LUA_DIR=$(python3 plugins/prepare-lua.py)
export LUA_DIR
python3 far/build-mac.py
python3 plugins/build-mac.py
./mac-build/Far
```

Zbudowanie Far.app wymaga dodatkowo Swift 6.2 lub nowszego oraz SwiftTerm 1.99.8 na wskazanym commicie. Sama powłoka aplikacji obsługuje macOS 13 lub nowszy, ale dołączony program Far może wymagać nowszego systemu. Obecna kompilacja w CI jest przeznaczona dla macOS 26. Najpierw zbuduj Fara i wtyczki, a potem uruchom poniższe polecenia.

```sh
git clone https://github.com/migueldeicaza/SwiftTerm.git mac-build/vendor/SwiftTerm
git -C mac-build/vendor/SwiftTerm checkout 4f6daccd1c63da27deac354d112472d3299627a1
./macos/build.sh
open mac-build/Far.app
```

## Oryginalny projekt i społeczność

Far Manager jest rozwijany przez [FarGroup i współtwórców][upstream]. Ten fork opiera się na ich pracy i zachowuje oryginalną [licencję](LICENSE).

Poniższe kanały należą do oryginalnego projektu. Nie zgłaszaj tam problemów dotyczących wyłącznie tego forka.

- [Strona projektu][logo-url]
- [Dokumentacja API wtyczek](https://api.farmanager.com/)
- [Forum po angielsku](https://enforum.farmanager.com/) i [po rosyjsku](https://forum.farmanager.com/)
- [Zgłaszanie błędów](https://bugs.farmanager.com/)
- [Lista mailingowa dla programistów po angielsku](https://groups.google.com/group/fardeven) i [po rosyjsku](https://groups.google.com/group/fardev)
- [Lista mailingowa ze zmianami w kodzie](https://groups.google.com/group/farcommits)

[logo-img]: ./logo.svg
[logo-url]: https://www.farmanager.com
[upstream]: https://github.com/FarGroup/FarManager
[ci-img]: https://github.com/dobrawek/FarManager-Multiplatform/actions/workflows/port-artifacts.yml/badge.svg?branch=linux
[ci-url]: https://github.com/dobrawek/FarManager-Multiplatform/actions/workflows/port-artifacts.yml
