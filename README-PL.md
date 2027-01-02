|[English](README.md)|[Русский](README-RU.md)|
|-|-|

[![Header][logo-img]][logo-url]

### Far Manager
| | AppVeyor | Azure |
|-|-|-|
| VS | [![AppVeyor][VS-AppVeyor-img]][VS-AppVeyor-url] | [![Azure Pipelines][VS-Azure-img]][VS-Azure-url] |
| GCC | [![AppVeyor][GCC-AppVeyor-img]][GCC-AppVeyor-url] | TBD |
| Clang | [![AppVeyor][Clang-AppVeyor-img]][Clang-AppVeyor-url] | TBD |


### Far Manager — czym jest?
Far Manager to program do zarządzania plikami i archiwami w systemach operacyjnych Windows. Far Manager pracuje w trybie tekstowym i oferuje prosty oraz intuicyjny interfejs do przeprowadzania większości niezbędnych czynności:
* podgląd plików i folderów;
* edytowanie, kopiowanie i zmienianie nazw plików;
* i wiele innych operacji.

### Dostosowanie
Far Manager posiada wielojęzykowy, łatwy do skonfigurowania interfejs. Nawigacja po systemie plików jest łatwiejsza dzięki użyciu grup sortowania i podświetlania kolorami.

### Twoje zadanie - Twój sposób
Funkcjonalność Far Manager jest znacznie rozszerzona o zewnętrzne moduły DLL — wtyczki (tworzone dzięki specjalnemu zestawowi interfejsów [API dla wtyczek](https://api.farmanager.com/)). Dla przykładu: obsługa archiwów, klient FTP, panel tymczasowy oraz przeglądarka sieci są zaimplementowane jako wtyczki zawarte w standardowej dystrybucji Far.

### Linux (wersja eksperymentalna)
Z tych samych źródeł Fara można zbudować natywny program terminalowy dla Linuksa x86_64 i ARM64. Kompilacja dla Windows pozostaje bez zmian. Workflow [Port artifacts](.github/workflows/port-artifacts.yml) tworzy pakiety dla Windows i Linuksa, x64 i ARM64.

```sh
make -C far -f makefile_gcc_linux ENABLE_TESTS=0 -j8 far
./far/Release.64.linux.notests.gcc/Far
```

Na ARM64 katalog nazywa się `Release.ARM64.linux.notests.gcc`.

Nie wszystko, co działa w Windows, jest dostępne: przeniesiono na przykład 10 z 16 wtyczek. Zobacz [wymagania, stan testów i ograniczenia](far/README.linux-PL.md).


### macOS (wersja eksperymentalna)
Natywna wersja terminalowa dla Apple Silicon (ARM64). Obsługiwany jest wyłącznie natywny macOS ARM64. Maki z procesorem Intel nie są obsługiwane i nie ma planów ich obsługi. Wymaga Xcode / Command Line Tools z Apple Clang 21 i obsługą C++23, Pythona 3.9+ oraz pakietów Homebrew `icu4c` i `gawk`.

Uruchom te polecenia z katalogu głównego repozytorium.

```sh
python3 far/build-mac.py
python3 plugins/build-mac.py
./mac-build/Far -s mac-build/profile mac-build/profile
```

Drugie polecenie buduje i sprawdza 11 przeniesionych wtyczek, w tym FARCmds. Pięć zestawów testów funkcjonalnych przechodzi na Macu. Aby używać skrótów z Alt, ustaw w terminalu wysyłanie Option jako Esc. Zobacz [wymagania, opcje terminala, stan testów i ograniczenia](far/README.macos-PL.md).


Opcjonalną natywną aplikację `Far.app` buduje się przez `./macos/build.sh` z lokalną kopią SwiftTerm zgodnie z [instrukcją budowania aplikacji](macos/README.md). Jej `NSTouchBar` wyświetla rzeczywiste etykiety paska klawiszy Fara dla wszystkich ośmiu grup modyfikatorów Ctrl, Alt i Shift. Terminal.app może wyświetlać standardowe F1–F12 po zmianie ustawienia systemowego macOS, ale nie własne etykiety Fara.

Zweryfikowano obsługę atrybutu ukrycia Findera (`UF_HIDDEN`) przez Ctrl+A oraz aktualizacje FSEvents po zmianie zawartości istniejącego pliku. Pliki z kropką na początku nazwy pozostają ukryte. Kosz korzysta z natywnego mostka `NSFileManager`. Nie potwierdzono pomyślnego działania funkcji **Put Back** w Finderze.

#### Forum wsparcia (po angielsku i rosyjsku)
https://enforum.farmanager.com/<br/>
https://forum.farmanager.com/

#### Zgłaszanie błędów (po angielsku i rosyjsku)
https://bugs.farmanager.com/

#### Lista mailingowa dla programistów (po angielsku)
https://groups.google.com/group/fardeven<br/>
<fardeven@googlegroups.com>

#### Lista mailingowa dla programistów (po rosyjsku)
https://groups.google.com/group/fardev<br/>
<fardev@googlegroups.com>

#### Lista mailingowa z poprawkami kodu
https://groups.google.com/group/farcommits<br/>
<farcommits@googlegroups.com>

#### Kod źródłowy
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
