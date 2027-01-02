# Natywna kompilacja dla macOS ARM64 (wersja eksperymentalna)

[English](README.macos.md)

**Wersja eksperymentalna.** Oryginalne źródła Fara są kompilowane do natywnego programu terminalowego dla Apple Silicon (ARM64). macOS x64 nie jest jeszcze obsługiwany. Pliki kompilacji dla Windows i Linuksa pozostają bez zmian.

### Wymagania i kompilacja

- Mac ARM64 z Xcode / Command Line Tools udostępniającymi Apple Clang 21, libc++ z obsługą C++23 oraz SDK macOS wybranym przez `xcrun`. Starsze narzędzia nie zostały sprawdzone.
- Python 3.9+ i GNU awk (`gawk`) w `PATH`.
- ICU z Homebrew (`icu4c`) w `/opt/homebrew/opt/icu4c`. Skrypt budujący Fara ma tę ścieżkę wpisaną na stałe. Używane są systemowe `m4` i GNU make 3.81 dostarczany z macOS. Nie trzeba osobno instalować nowszej wersji make.

Zainstaluj zależności z Homebrew, a następnie zbuduj i uruchom program z katalogu głównego repozytorium za pomocą poniższych poleceń.

```sh
brew install icu4c gawk
python3 far/build-mac.py
python3 plugins/build-mac.py
./mac-build/Far -h
./mac-build/Far -s mac-build/profile mac-build/profile
```

Polecenia Pythona budują osobno Fara i wtyczki. Far używa Apple `/usr/bin/clang++`, dołączonego SQLite, bibliotek systemowych i ICU, uruchamiając najwyżej pięć zadań kompilatora. Skrypt wtyczek uruchamia najwyżej dwa zadania i sprawdza każdą bibliotekę. Żaden ze skryptów nie instaluje zależności.

Program, pliki językowe, pomoc i `Plugins/` znajdują się w `mac-build/`. Należy je zachować razem. Tam też trafiają pliki obiektowe i diagnostyka. Polecenia i błędy kompilacji Fara są zapisywane w `mac-build/progress.txt`. Poniższe polecenie pozwala sprawdzić pojedyncze jednostki bez linkowania.

```sh
python3 far/build-mac.py main.cpp locale.cpp
```

### Uruchamianie w terminalu

Użyj interaktywnego terminala UTF-8. `-h` wyświetla pomoc. `-s <profil> [<profil_lokalny>]` wybiera katalogi konfiguracji (przykład umieszcza oba w `mac-build/`). `-e <plik>` otwiera edytor, `-v <plik>` — podgląd, a `-ro` włącza konfigurację tylko do odczytu. `-p<ścieżka>` wybiera katalog wtyczek. Domyślnie Far znajduje `Plugins` obok programu.

Aby używać Alt+F1, Alt+F2 i Alt+litera, ustaw w terminalu wysyłanie Option jako Esc (prefiks Esc). Klawisze funkcyjne muszą docierać do terminala. Użyj Fn, jeśli macOS przypisuje je do funkcji systemowych. Raportowanie modyfikatorów zależy od terminala. Pasek klawiszy może śledzić przytrzymane Ctrl, Alt i Shift tylko przy raportowaniu naciśnięć i zwolnień przez protokół klawiatury kitty. Poniższe testy PTY nie potwierdzają zgodności z każdym terminalem.

### Stan weryfikacji

Na używanym do prac Macu ARM64 skompilowano wszystkie 147 jednostek i zlinkowano Fara. Test w izolowanym PTY objął `Far -h`, oba panele, kopiowanie polskiego pliku UTF-8 przez F5, Alt+F1 / Alt+F2, Alt+litera, otwarcie Compare z F11 oraz wyjście przez F10. Otwarcie Compare w Farze nie jest testem całej operacji porównania.

Wszystkie 10 przeniesionych wtyczek przeszło niezależne testy kompilacji i ładowania. Przeszły też zestawy testów funkcjonalnych Compare, FileCase, HlfViewer i TmpPanel, z pominięciami zależnymi od systemu plików tam, gdzie miały zastosowanie. Są one odrębne od testów PTY Fara i nie stanowią pełnej interaktywnej weryfikacji wszystkich wtyczek. Zobacz [szczegóły kompilacji i weryfikacji wtyczek](../plugins/README.mac.md).

### Ograniczenia

- Przeniesiono tylko 10 z 16 wtyczek. Niedostępne są `arclite`, `luamacro`, `network`, `proclist`, `farcmds` i `emenu`.
- Obserwator katalogu wykrywa zmiany jego składu (tworzenie, usuwanie i zmianę nazw), ale nie zmiany zawartości istniejących plików. W razie potrzeby odśwież panel ręcznie przez Ctrl+R.
- Pliki ukryte są rozpoznawane po kropce na początku nazwy, nie po flagach ukrycia Findera.
- Kosz Fara nie zapisuje metadanych przywracania Findera. Funkcja **Put Back** w Finderze jest niedostępna dla elementów przeniesionych do kosza przez Fara.
- Operacje na plikach korzystają z uprawnień bieżącego procesu, bez ich podnoszenia. Lista procesów odczytuje nazwy przez libproc. Zakończenie procesu wymaga uprawnienia do uzyskania portu zadania Mach. Wpisy bez tego uprawnienia są widoczne, ale nie można zakończyć tych procesów.
- Powyższa weryfikacja obejmuje podstawowe działanie i wybrane testy funkcjonalne, nie wszystkie polecenia, terminale i operacje na systemie plików.
