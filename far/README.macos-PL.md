# Natywna kompilacja dla macOS ARM64 (wersja eksperymentalna)

[English](README.macos.md)

**Wersja eksperymentalna.** Oryginalne źródła Fara są kompilowane do natywnego programu terminalowego dla Apple Silicon (ARM64). Obsługiwany jest wyłącznie natywny macOS ARM64. Maki z procesorem Intel nie są obsługiwane i nie ma planów ich obsługi. Pliki kompilacji dla Windows i Linuksa pozostają bez zmian.

### Wymagania i kompilacja

- Mac ARM64 z Xcode / Command Line Tools udostępniającymi Apple Clang 21, libc++ z obsługą C++23 oraz SDK macOS wybranym przez `xcrun`. Starsze narzędzia nie zostały sprawdzone.
- Python 3.9+ i GNU awk (`gawk`) w `PATH`.
- ICU z Homebrew (`icu4c`) w `/opt/homebrew/opt/icu4c`. Skrypt budujący Fara ma tę ścieżkę wpisaną na stałe. Używane są systemowe `m4` i GNU make 3.81 dostarczany z macOS. Nie trzeba osobno instalować nowszej wersji make.
- `libarchive` z Homebrew, ponieważ SDK macOS nie zawiera plików nagłówkowych tej biblioteki. `arclite` jest linkowany z systemowym `/usr/lib/libarchive.2.dylib`, więc libarchive z Homebrew nie jest potrzebne podczas działania.
- Oryginalne Lua 5.1.5 przygotowane przez `plugins/prepare-lua.py`. Skrypt potrzebuje `curl` przy pierwszym pobraniu i sprawdza archiwum. Podczas budowania wtyczek `LUA_DIR` musi wskazywać jego wynik.

Zainstaluj zależności z Homebrew, a następnie zbuduj i uruchom program z katalogu głównego repozytorium za pomocą poniższych poleceń.

```sh
brew install icu4c gawk libarchive
LUA_DIR=$(python3 plugins/prepare-lua.py)
export LUA_DIR
python3 far/build-mac.py
python3 plugins/build-mac.py
./mac-build/Far -h
./mac-build/Far -s mac-build/profile mac-build/profile
```

Dwa polecenia `build-mac.py` budują osobno Fara i wtyczki. Far używa Apple `/usr/bin/clang++`, dołączonego SQLite, bibliotek systemowych i ICU, uruchamiając najwyżej pięć zadań kompilatora. Skrypt wtyczek uruchamia najwyżej dwa zadania i sprawdza każdą bibliotekę. Żaden z tych skryptów nie pobiera ani nie instaluje zależności.

Program, pliki językowe, pomoc i `Plugins/` znajdują się w `mac-build/`. Należy je zachować razem. Tam też trafiają pliki obiektowe i diagnostyka. Polecenia i błędy kompilacji Fara są zapisywane w `mac-build/progress.txt`. Poniższe polecenie pozwala sprawdzić pojedyncze jednostki bez linkowania.

```sh
python3 far/build-mac.py main.cpp locale.cpp
```

### Uruchamianie w terminalu

Użyj interaktywnego terminala UTF-8. `-h` wyświetla pomoc. `-s <profil> [<profil_lokalny>]` wybiera katalogi konfiguracji (przykład umieszcza oba w `mac-build/`). `-e <plik>` otwiera edytor, `-v <plik>` — podgląd, a `-ro` włącza konfigurację tylko do odczytu. `-p<ścieżka>` wybiera katalog wtyczek. Domyślnie Far znajduje `Plugins` obok programu.

Aby używać Alt+F1, Alt+F2 i Alt+litera, ustaw w terminalu wysyłanie Option jako Esc (prefiks Esc). Klawisze funkcyjne muszą docierać do terminala. Użyj Fn, jeśli macOS przypisuje je do funkcji systemowych. Raportowanie modyfikatorów zależy od terminala. Pasek klawiszy może śledzić przytrzymane Ctrl, Alt i Shift w zewnętrznym terminalu przy raportowaniu naciśnięć i zwolnień przez protokół klawiatury kitty. Poniższe testy PTY nie potwierdzają zgodności z każdym terminalem.

Terminal.app może wyświetlać standardowe F1–F12 na Touch Barze po zmianie ustawienia systemowego macOS dotyczącego klawiszy funkcyjnych. Nie wyświetla własnych etykiet paska klawiszy Fara.

### Opcjonalna aplikacja Far.app

Opcjonalna aplikacja AppKit uruchamia oryginalny program Far przez SwiftTerm. Wymaga natywnego macOS ARM64 w wersji 13+, Swift 6.2+ i lokalnej kopii SwiftTerm 1.99.8 w `mac-build/vendor/SwiftTerm` na commicie `4f6daccd1c63da27deac354d112472d3299627a1`. Wykonaj [instrukcje budowania aplikacji](../macos/README.md), w tym przygotowanie zależności, a następnie uruchom `./macos/build.sh` z katalogu głównego repozytorium, aby utworzyć `mac-build/Far.app`. Przy pierwszej kompilacji SwiftPM może potrzebować sieci do pobrania zależności pośrednich.

Natywny `NSTouchBar` pokazuje F1–F12 z rzeczywistymi, przetłumaczonymi etykietami paska klawiszy Fara dla ośmiu grup modyfikatorów. Są to klawisze bez modyfikatorów, Shift, Alt, Shift+Alt, Ctrl, Ctrl+Shift, Ctrl+Alt i Ctrl+Alt+Shift. Option odpowiada Alt. Command nie jest modyfikatorem Fara. Okno terminala działa bez sprzętowego Touch Bara. Układ przycisków i śledzenie modyfikatorów nadal wymagają sprawdzenia na sprzęcie lub w symulatorze zgodnie z dokumentacją aplikacji.

### Stan weryfikacji

Na używanym do prac Macu ARM64 skompilowano wszystkie 147 jednostek i zlinkowano Fara. Test w izolowanym PTY objął `Far -h`, oba panele, kopiowanie polskiego pliku UTF-8 przez F5, Alt+F1 / Alt+F2, Alt+litera, otwarcie Compare z F11 oraz wyjście przez F10. Otwarcie Compare w Farze nie jest testem całej operacji porównania.

Skrypt wtyczek sprawdza kompilację i ładowanie każdej wtyczki oraz uruchamia testy funkcjonalne. Na Macu przeszły testy Compare, FileCase, HlfViewer, LuaMacro, TmpPanel i FARCmds, z pominięciami zależnymi od systemu plików tam, gdzie miały zastosowanie. W Farze uruchomiono też makro Lua klawiszem F9. W ArcLite sprawdzono w działającym Farze otwarcie archiwum ZIP, rozpakowanie z niego przez F5, utworzenie archiwum ZIP i dodanie do niego pliku. CRC i zawartość plików w nowym archiwum sprawdzono niezależnie. Dla ArcLite, EMenu, Network i ProcList nie odnotowano tu jeszcze wyników testów funkcjonalnych. Testy te są odrębne od testów PTY Fara i nie stanowią pełnej interaktywnej weryfikacji. Zobacz [szczegóły kompilacji i weryfikacji wtyczek](../plugins/README.mac.md).

Zweryfikowano obsługę atrybutu ukrycia Findera przez Ctrl+A z użyciem `UF_HIDDEN`. Plik jest ukryty, jeśli ma flagę Findera lub kropkę na początku nazwy. Wyczyszczenie flagi nie zmienia nazwy pliku z kropką ani nie czyni go widocznym. Zweryfikowano też aktualizacje panelu przez FSEvents po zmianie zawartości istniejących plików.

Kosz korzysta z natywnego mostka `NSFileManager`. Nie potwierdzono pomyślnego działania funkcji **Put Back** w Finderze, więc przywracanie przez Finder pozostaje niezweryfikowane.

### Ograniczenia

- Natywne wersje ArcLite, EMenu, FARCmds, LuaMacro, Network i ProcList nie oferują wszystkiego, co wersje dla Windows. ArcLite korzysta z systemowej biblioteki libarchive zamiast `7z.dll` i nie tworzy samorozpakowujących się archiwów dla Windows. Ograniczenia i przykład użycia ArcLite opisano po angielsku w [dokumentacji wtyczek](../plugins/README.mac.md#available-plugins).
- Operacje na plikach korzystają z uprawnień bieżącego procesu, bez ich podnoszenia. Własna lista procesów Fara, niezależna od wtyczki ProcList, odczytuje nazwy przez libproc. Zakończenie procesu wymaga uprawnienia do uzyskania portu zadania Mach. Wpisy bez tego uprawnienia są widoczne, ale nie można zakończyć tych procesów.
- Powyższa weryfikacja obejmuje podstawowe działanie i wybrane testy funkcjonalne, nie wszystkie polecenia, terminale i operacje na systemie plików.
