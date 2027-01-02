# Natywna kompilacja dla Linuksa (wersja eksperymentalna)

[English](README.linux.md)

**Wersja eksperymentalna.** Ta kompilacja buduje oryginalne źródła z listy `SRCS` w `makefile_gcc` natywnym GCC
i linkuje z nich oryginalnego Fara. Far działa, ale nie wszystko, co jest w Windows, jest dostępne. Kompilacja dla Windows pozostaje bez zmian.

Budowanie i uruchamianie, z głównego katalogu repozytorium:

```sh
LUA_DIR=$(python3 plugins/prepare-lua.py)
export LUA_DIR
make -C far -f makefile_gcc_linux ENABLE_TESTS=0 -j8 far
far/Release.64.linux.notests.gcc/Far
```

- `prepare-lua.py` pobiera oryginalne Lua 5.1.5 za pomocą `curl`, sprawdza SHA-256 i buduje interpreter poleceniem `cc`. Wynik pozostaje w `~/.cache/farmanager` lub w katalogu z `XDG_CACHE_HOME`, więc kolejne uruchomienia nie pobierają go ponownie. Opcja `--archive` pozwala użyć wcześniej pobranego pliku.
- Zmienna `LUA_DIR` musi być ustawiona dla każdego celu, który buduje wtyczki. Jej ścieżka nie może zawierać spacji. Same pliki makefile niczego nie pobierają.
- Do katalogu wynikowego trafiają też pliki językowe, pomoc i przeniesione wtyczki (`Plugins/<nazwa>`). Far szuka ich obok siebie, więc katalog należy przenosić w całości.
- SQLite to dołączona oryginalna wersja, wlinkowana w `Far`. Pozostałe biblioteki pochodzą z systemu.
- 10 plików przeznaczonych tylko dla Windows nie jest linkowanych, zob. `WINDOWS_ONLY_SRCS`. Każda inna brakująca funkcja to błąd linkera.
- `DEBUG=1` tworzy wersję debug w `Debug.64.linux.notests.gcc`.
- Na ARM64 nazwy katalogów zawierają `ARM64` zamiast `64`, np. `Release.ARM64.linux.notests.gcc`.

Workflow GitHub Actions [`port-artifacts.yml`](../.github/workflows/port-artifacts.yml) buduje cztery pakiety:
- `FarManager-linux-x64` i `FarManager-linux-arm64` (`.tar.gz`): budowane na Ubuntu 26.04, z przeniesionymi wtyczkami i licencją Lua. Publikowane tylko wtedy, gdy powiodą się `Far -h` i `check`. Korzystają z bibliotek systemowych, więc w innych dystrybucjach mogą się nie uruchomić.
- `FarManager-windows-x64` i `FarManager-windows-arm64` (`.zip`): budowane przez LLVM-MinGW, ze wszystkimi 16 wtyczkami. Sprawdzana jest tylko zawartość i architektura, Far nie jest uruchamiany.

Wymagania: Linux x86_64 lub ARM64 (AArch64), glibc z `statx`, `renameat2` i `fchmodat` bez podążania za dowiązaniami, zamontowany `/proc`, GCC 14+, GNU make 4+, m4, gawk, python3, curl, binutils, pkg-config, libsystemd, libelf (elfutils), libarchive, ICU (icu-i18n), GTK 3 z obsługą X11 i libX11 1.7+ z plikami deweloperskimi (np. `libsystemd-dev`, `libelf-dev`, `libarchive-dev`, `libicu-dev`, `libgtk-3-dev`, `libx11-dev`). Testy wymagają też `xvfb-run` (np. `xvfb`, `xauth`), ale nie sesji graficznej.

Lokalnie testowano tylko na x86_64 z glibc 2.43 i GCC 15.2.0. Obsługa ARM64 jest eksperymentalna i nie była testowana interaktywnie. Minimalna wersja glibc nie jest znana, inne biblioteki C nie były testowane.

Przetestowane w działającym Farze, w izolowanym terminalu VTE:
- panele, Tab i tytuł okna;
- na plikach tymczasowych: kopiowanie przez F5, wraz z zawartością, przenoszenie między panelami przez F6, tworzenie katalogu przez F7;
- podgląd pliku UTF-8 zawierającego `Łódź` przez F3, jego edycja przez F4 i zapis przez F2, wraz z zapisanymi bajtami;
- strzałki i kółko myszy po trzykrotnym wykonaniu `ls -l`;
- przełączanie paneli kliknięciem myszy;
- Alt+F1 i Alt+F2 po właściwych stronach, wyszukiwanie Alt+L w panelu;
- otwarcie okna zaawansowanego porównywania (Advanced compare) z menu F11, ale nie samo porównywanie;
- poprawne zakończenie przez F10.

Pasek klawiszy reaguje na Ctrl, Alt i Shift tylko w terminalach, które zgłaszają ich naciśnięcie i zwolnienie przez protokół klawiatury kitty. Nie robi tego każdy terminal oparty na VTE ani konsola wirtualna Linuksa. Sprawdzono to, wstrzykując sekwencje klawiszy.

Wiele terminali wysyła te same znaki `+` i `-` dla klawiatury numerycznej i głównej. Dlatego gdy panel plików jest widoczny, a wiersz poleceń pusty, zarówno klawisze numeryczne, jak i główne otwierają okno zaznaczania (`+`) lub usuwania zaznaczenia (`-`). Aby zacząć polecenie od znaku `+` lub `-`, należy najpierw wpisać spację: Far usunie ją przy wykonaniu. Nie dotyczy to makr ani terminali z protokołem klawiatury kitty, który rozróżnia te klawisze.

Najważniejsze ograniczenia:
- Natywne wersje `arclite`, `luamacro`, `network`, `proclist`, `farcmds` i `emenu` nie oferują wszystkiego, co wersje dla Windows. Szczegóły są niżej, w części o wtyczkach.
- Sam Far niczego nie montuje, nie odmontowuje ani nie wysuwa. Wtyczki `network` i `emenu` mogą zlecić systemowi odmontowanie.
- Drukowanie przez `lp` nie było testowane.
- Nie ma list kontroli dostępu Windows (DACL), kompresji, szyfrowania i strumieni NTFS, podnoszenia uprawnień ani rejestru.
- To, czego nie wymieniono tu lub niżej jako przetestowane, może zawierać błędy.

Polecenia należy uruchamiać w katalogu `far`:

| Polecenie | Działanie |
| --- | --- |
| `make -f makefile_gcc_linux ENABLE_TESTS=0 -j8 far` | Buduje Fara z plikami językowymi, pomocą i wtyczkami. Bez `ENABLE_TESTS=0` zawiera on testy jednostkowe, a wyniki trafiają do `Release.64.linux.gcc`. |
| `make -f makefile_gcc_linux ENABLE_TESTS=0 -j8 plugins` | Tylko buduje przeniesione wtyczki i kopiuje je do `Plugins`. |
| `make -f makefile_gcc_linux -j8 check` | Kompiluje już przeniesione pliki i sprawdza, czy powstały niepuste obiekty ELF, a potem uruchamia `test`. Musi się udać. |
| `make -f makefile_gcc_linux -j8 test` | Linkuje oryginalne pliki z `TEST_SRCS` z oryginalnym `testing.cpp` (Catch2) i wykonuje ich testy jednostkowe. `testing_native.cpp` zawiera tylko `main()`, więc te testy nie wymagają całego Fara. `-service:test` Fara nie jest uruchamiane. Buduje też przeniesione wtyczki, bo testy je ładują. Musi się udać. |
| `make -f makefile_gcc_linux test_clipboard` | Tylko testy schowka systemowego, w tymczasowym Xvfb. Są też częścią `test`. Musi się udać. |
| `make -f makefile_gcc_linux -j8 status` | Próbuje skompilować wszystkie pliki, wypisuje podsumowanie i pierwszy błąd każdego nieudanego. |
| `make -f makefile_gcc_linux main` | Kompiluje oryginalny `main.cpp`. Musi się udać. |
| `make -f makefile_gcc_linux -j8 -k` | Kompiluje wszystko. |
| `make -f makefile_gcc_linux clean` | Czyści. Katalog `Plugins` pozostaje, bo mogą w nim być własne wtyczki użytkownika. Należy podać te same `ENABLE_TESTS` i `DEBUG`, co przy budowaniu. |

`status` i budowanie bez podania celu **kończą się błędem i jest to oczekiwane**: próbują też skompilować pliki przeznaczone tylko dla Windows.

Zasady:
- Nie dodawać zaślepek tylko po to, żeby plik się skompilował. Brak implementacji ma pozostać błędem.
- `platform.sdk/sdk_posix.h` jest wyłącznie na typy danych i stałe, które Far sam przechowuje lub udostępnia wtyczkom, nie na funkcje API.
- `wchar_t` ma 32 bity. `-fshort-wchar` nie wchodzi w grę: jest niezgodne z libstdc++ i glibc.
- Gdy kolejny plik zacznie się kompilować, należy dopisać go do `READY_SRCS` w `makefile_gcc_linux`. Gdy da się zlinkować jego testy, także do `TEST_SRCS`.

`os::fs` (`platform.fs.hpp`) w Linuksie:
- Wszystko, co jest zadeklarowane, jest zaimplementowane. To, co nie jest przeniesione, jest pod `_WIN32`, więc jego użycie jest błędem kompilacji.
- Kod błędu jest w `errno`. Nieobsługiwane parametry kończą się błędem `ENOTSUP`. Bez wpływu pozostają tylko tryb współdzielenia (nie ma obowiązkowych blokad) i zwykłe podpowiedzi.
- `CREATE_ALWAYS` i `TRUNCATE_EXISTING` wymagają prawa do zapisu (samo dopisywanie nie wystarcza). Po nieudanym `SetPointer` odczyt, zapis i `SetEnd` kończą się błędem aż do następnego udanego ustawienia pozycji bezwzględnej.
- Końcowy ukośnik jest przekazywany do systemu: `nazwa/` to katalog lub cel dowiązania do niego, nigdy plik ani samo dowiązanie. Ani `delete_file`, ani `remove_directory` nie usuwa `dowiązanie/`. `move_file` do `nazwa/` przenosi do tego katalogu.
- Bajty nazw niebędące poprawnym UTF-8 są zamieniane na U+DC80 - U+DCFF i z powrotem.
- `FILE_ATTRIBUTE_READONLY` oznacza brak praw do zapisu, `FILE_ATTRIBUTE_HIDDEN` - kropkę na początku nazwy, `FILE_ATTRIBUTE_REPARSE_POINT` - dowiązanie symboliczne.
- `fileattr` zmienia prawa zapisu, właściciela oraz czas dostępu i modyfikacji. Właściciela można podać jako nazwę konta lub numeryczny UID. Zmiana właściciela i czasu dotyczy samego dowiązania i zachowuje grupę. Kompresja, szyfrowanie i zmiana flagi pliku rzadkiego z NTFS są dostępne tylko w Windows.
- Drukowanie wymaga narzędzi CUPS `lpstat` i `lp` w `PATH`. Far odczytuje listę drukarek i przekazuje zawartość zwykłego pliku do `lp` przez standardowe wejście, bez powłoki. Przetestowany jest tylko odczyt listy drukarek z tekstu, a nie samo drukowanie.
- Lista urządzeń wymiennych pokazuje aktywne montowania nośników wymiennych i napędów optycznych. Ctrl+R odświeża listę. Delete zgłasza `ENOTSUP` bez odmontowywania i wysuwania nośnika.
- Dialog atrybutów pozwala zmieniać prawa zapisu, właściciela oraz czas dostępu i modyfikacji. Zapisuje tylko zmienione pola. Pokazuje cel dowiązania bez możliwości edycji i nie podąża za dowiązaniami przy przetwarzaniu podkatalogów.
- Czas utworzenia można odczytać, ale nie ustawić.
- `copy_file` kopiuje zawartość, uprawnienia (z uwzględnieniem `umask`, tylko dla nowych plików) oraz czasy dostępu i modyfikacji zwykłych plików. Dziury są zapisywane jako zera. Flagi nie są obsługiwane.
  - Istniejący plik jest zastępowany kompletną kopią, a nie nadpisywany: po błędzie, anulowaniu lub wyjątku pozostaje nienaruszony. Dowiązania symboliczne do niego pozostają dowiązaniami. Jego inne twarde dowiązania zachowują starą zawartość. Tylko `PROGRESS_STOP` zastępuje go niekompletną kopią.
  - Nowy plik zachowuje właściciela, uprawnienia, ACL i atrybuty `user.*` zastępowanego. Jeśli to niemożliwe albo w jego katalogu nie można tworzyć plików, jest to błąd.
  - Jeśli plik docelowy zostanie w trakcie kopiowania przeniesiony lub zastąpiony, wynikiem jest `EBUSY` i nic nie jest nadpisywane. Zabity proces może zostawić `.far-*.tmp` obok istniejącego pliku albo niekompletny nowy plik.
- Okna kopiowania i przenoszenia (F5 i F6) obsługują postęp, anulowanie i dopisywanie. Dopisywanie wymaga prawa odczytu i zapisu oraz miejsca na cały wynik. Zatrzymanie lub anulowanie operacji z panelu odrzuca niekompletną kopię. Panel odmawia zastąpienia dowiązania symbolicznego lub pliku tylko do odczytu. Opcje zabezpieczeń, szyfrowania i punktów połączenia NTFS są niedostępne.
- Przy przenoszeniu Far używa zmiany nazwy, jeśli to możliwe. Po skopiowaniu między systemami plików sprawdza tożsamość źródła przed usunięciem. Przenoszenie katalogu to seria operacji. Po anulowaniu już przeniesione pliki mogą zostać w miejscu docelowym.

Ścieżki (`pathmix`, `cvtname`) w Linuksie:
- Jedynym separatorem jest `/`. `\` i `:` to zwykłe znaki, nie ma dysków, ścieżek UNC ani prefiksów `\\?\`. Ścieżka bezwzględna to `root_type::posix`.
- `/` nigdy nie jest skracane do pustego napisu i jest zachowywane przez `path::join`.
- Prefiks wtyczki to wszystko przed pierwszym `:`, o ile nie zawiera `/`: `far:config` ma prefiks, a `/tmp/a:b`, `katalog/a:b` i `./a:b` to ścieżki. `a:b` ma prefiks, plik o tej nazwie to `./a:b`.
- `ConvertNameToFull` usuwa `katalog/..` tylko wtedy, gdy `katalog` jest prawdziwym katalogiem, a system potrafi w tym momencie odnaleźć `katalog/..`. `dowiązanie/..`, `brak/..` oraz `..` po katalogu bez prawa przeszukiwania pozostają bez zmian, więc ścieżka, której nie da się odnaleźć, nie staje się poprawna. To samo dotyczy `.` na końcu. Końcowy ukośnik jest zachowywany. Równoczesne lub późniejsze zmiany w systemie plików mogą sprawić, że wynik będzie się różnił od źródła.
- `equal_paths` rozróżnia wielkość liter, `/tmp/A` i `/tmp/a` to różne katalogi. Na razie używają go tylko panele (w tym drzewo), menu dysków, katalog wiersza poleceń, ścieżki profili, edytor, wyszukiwanie plików, obliczanie rozmiaru katalogów i wyszukiwanie załadowanej wtyczki po ścieżce.
- `ConvertNameToReal` rozwija dowiązania. Nieistniejąca część jest dołączana bez zmian.
- Nie ma krótkich nazw: `ConvertNameToShort` i `ConvertNameToLong` zwracają nazwę źródłową.
- Nieprzeniesione: `ConvertNameToUNC` (błąd linkera), `kernel_path` i `get_volume_drive` (błędy kompilacji). `unique_name` jest przeniesione, ale nieprzetestowane.

Katalogi (`dirmix`) w Linuksie:
- Far korzysta z uprawnień bieżącego procesu. Gdy system odmawia dostępu, Far nie ponawia operacji z podwyższonymi uprawnieniami. Jawne żądanie podniesienia uprawnień przy otwieraniu pliku zwraca `ENOTSUP`.
- `FarChDir` wymaga prawa zarówno do odczytu, jak i do przeszukiwania katalogu. Ścieżka przez dowiązanie jest zachowywana, ale `..` po dowiązaniu to katalog nadrzędny jego celu. Po błędzie bieżący katalog się nie zmienia, a przyczyna jest w `errno`. Tak jak w Windows, jest to katalog samego Fara, a nie procesu.
- Nie ma osobnych bieżących katalogów dla dysków ani łączenia z zasobami sieciowymi: montuje je system.
- `TestFolder`: brak obiektu lub zerwane dowiązanie to `TSTFLD_NOTFOUND`, plik to `TSTFLD_ERROR`, a brak uprawnień to `TSTFLD_NOTACCESS`, także gdy dotyczy katalogu nadrzędnego.
- Bieżący katalog jest sprawdzany za każdym razem, nawet gdy ścieżka jest ta sama: mógł zostać usunięty lub zastąpiony czymś innym.
- `CutToExistingParent` zwraca tylko katalogi lub dowiązania do nich, nigdy pliki.
- `/` w ustawieniach panelu to katalog główny, a nie katalog Fara. Jeśli folder nie jest katalogiem, panel zaczyna w najbliższym istniejącym katalogu nadrzędnym.
- `CreatePath` podąża za dowiązaniami do katalogów, ale niczego nie zastępuje: plik lub zerwane dowiązanie na drodze to błąd.
- Testy obejmują `TestFolder`, `CutToExistingParent` oraz kod wywoływany przez `FarChDir` i `CreatePath` (`change_directory`, `create_path`). Powiadomienie konsoli i wywołanie `TreeList::AddTreeName` wymagają jeszcze testów integracyjnych.

Menu dysków (`diskmenu`, `drivemix`) i panel plików (`filelist`) w Linuksie:
- To oryginalne menu Alt+F1 / Alt+F2 i oryginalny panel plików. Testy jednostkowe obejmują listę lokalizacji, pozycję początkową, tekst i skróty pozycji oraz kody klawiszy. Menu, przełączanie paneli i wyszukiwanie przez Alt+litera sprawdzono w działającym Farze.
- Nie ma liter dysków. Menu pokazuje `/`, katalog domowy, `/media`, `/mnt`, `/run/media` (jeśli istnieją), a potem zamontowane systemy plików według ścieżki. Skróty to `/` dla katalogu głównego oraz `1` - `9` i `0` dla następnych dziesięciu.
- Ctrl+H pokazuje też punkty montowania w `/boot`, `/dev`, `/etc`, `/proc`, `/run`, `/snap`, `/sys`, `/usr` i `/var`. Interfejsy jądra (`proc`, `sysfs`, `cgroup2` itp.), zamontowane pliki i punkty zasłonięte przez inne nie są pokazywane nigdy.
- Pozycja początkowa to najdłuższa lokalizacja zawierająca bieżący katalog: `/mnt/a` nie jest nadrzędne dla `/mnt/ab`. Ścieżka jest porównywana bez zmian, dowiązania nie są rozwijane.
- Punkty montowania są odczytywane z `/proc/self/mountinfo` przy otwarciu menu i po Ctrl+R. Nie ma powiadomień, więc otwarte menu samo się nie zmienia.
- Sieciowe systemy plików są rozpoznawane po typie i przy budowaniu listy nie są odczytywane, więc martwy serwer jej nie zablokuje. Ich etykieta i rozmiar są pobierane tylko po włączeniu w ustawieniach menu (F9), a wybranie takiej pozycji nadal może się zablokować. Pozostałe systemy plików FUSE są uznawane za lokalne.
- Etykieta pochodzi z `/dev/disk/by-label`. Każdy dysk optyczny to „CD-ROM”, a `tmpfs` to dysk RAM.
- Tylko w Windows, niedostępne w menu: odłączanie i wysuwanie (Del, Shift+Del), zamykanie szuflady (Ins), zmiana etykiety (Shift+F6), nazwy z powłoki, dyski wirtualne. Far niczego nie montuje ani nie odmontowuje.
- W panelu: twarde dowiązania są uznawane za obsługiwane wszędzie poza FAT i exFAT, strumieni nie ma. Jeśli odczyt katalogu się nie uda, komunikat pokazuje błąd systemu.
- Po usunięciu lub zmianie nazwy kursor i zaznaczenie są przywracane według dokładnej nazwy: jeśli zniknie `readme`, `README` pozostaje nietknięte. To samo dotyczy wszystkich innych wyszukiwań po pełnej nazwie, także w makrach i na panelach wtyczek, również w systemach plików nierozróżniających wielkości liter. Wyszukiwanie Alt+litera nadal ignoruje wielkość liter. Przetestowana jest sama reguła (`find_file_name`), a nie przywracanie kursora i zaznaczenia w panelu.
- `GetPathRoot` rozwija dowiązania i zwraca punkt montowania z ukośnikiem na końcu: `/`, `/home/`, `/mnt/server/` (zamontowany plik jest zwracany bez ukośnika). Odpowiada to dyskowi w Windows, więc dostają go także wtyczki i `!:`. Bez `/proc` wynikiem jest zawsze `/`.
- `ExtractComputerName` zawsze zwraca pusty napis: nie ma ścieżek sieciowych, a źródło montowania (`server:/export`) nie jest używane zamiast nich.
- `flink` tworzy dowiązania twarde i symboliczne. Kopia dowiązania symbolicznego zachowuje jego cel, także względny lub nieistniejący. `HoldTarget` zachowuje podany zapis celu. Junction i montowanie woluminu zwracają `ENOTSUP`. Linux nie udostępnia strumieni NTFS. Panel pokazuje jeden strumień o rozmiarze pliku.
- Dla montowań NFS i SMB Far wyświetla rozpoznane źródła w formacie `serwer:/eksport` lub `//serwer/udział`. Pomija źródła o nieznanym formacie lub z danymi uwierzytelniającymi. Ctrl+Alt+F używa lokalnej ścieżki rzeczywistej. Przeglądarka odświeża pliki na nośnikach wymiennych co sekundę.
- `GroupDigits` grupuje cyfry rozmiarów plików zgodnie z ustawieniami regionalnymi użytkownika.
- Wyszukiwanie na dyskach używa listy montowań z `/proc/self/mountinfo`. Tryby wszystkich dysków i bieżącego dysku nie wchodzą w zagnieżdżone montowania. Far przeszukuje dyski stałe, dyski RAM i opcjonalnie sieciowe. Rozpoznawanie sieci zależy od typu systemu plików.
- Wyszukiwanie w `PATH` używa separatora `:`. Pusty wpis wskazuje bieżący katalog. Wyszukiwanie omija `/proc`, `/sys` i `/dev`. Treść jest czytana tylko ze zwykłych plików przez `/proc/self/fd`. Nie ma alternatywnych strumieni NTFS, a dwukropek jest częścią nazwy.
- Wyszukiwanie UTF-16LE i UTF-16BE obsługuje oba wyrównania bajtowe i pary zastępcze na granicach bloków. Wątek wyszukiwania przekazuje wyjątki C++ do wątku interfejsu po zakończeniu pracy.

Edytor, podgląd, szybki podgląd, drzewo i usuwanie w Linuksie:
- `editor`, `fileedit`, `viewer`, `qview`, `treelist`, `dirinfo`, `delete`, `file_io`, `editcontrol`, `stddlg`, `mix`, `copy_progress` i `codepage_selection` to oryginalne pliki. W działającym Farze sprawdzono tylko podstawowy podgląd, edycję i zapis pliku UTF-8, zob. listę na początku. Szybki podgląd, drzewo, usuwanie, inne strony kodowe i kopie zapasowe nie były sprawdzane. Używane przez nie funkcje `os::fs`, `codepage`, `encoding`, `filestr` i `flink` są przetestowane.
- Strony kodowe konwertuje `iconv`. Dostępne są tylko te, które znają i Windows, i `iconv`. ANSI i OEM są dobierane według języka użytkownika, np. 1250 i 852 dla polskiego, a 1252 i 850, gdy jest nieznany.
- Znak powyżej U+FFFF to jeden `wchar_t`. Pliki UTF-16 są czytane i zapisywane bez strat, także z niesparowanymi surogatami, a pozycje w nich nadal są liczone w jednostkach UTF-16.
- Automatyczne wykrywanie: BOM, UTF-8, UTF-16 na podstawie treści (własna heurystyka, wyniki mogą się różnić od `IsTextUnicode`), `uchardet`. Nie ma drugiej opinii z MLang.
- Zapis istniejącego pliku (`save_file_with_replace`, używany także dla opisów i menu użytkownika) odbywa się na jeden z dwóch sposobów:
  - **Zastąpienie**: tekst trafia do `FAR*.tmp` w tym samym katalogu, dostaje uprawnienia, właściciela, ACL i atrybuty `user.*` pliku, jest utrwalany (`fsync`) i przejmuje nazwę jednym `rename`. Kto otworzy plik, widzi albo cały stary tekst, albo cały nowy. Pozostałe atrybuty, np. etykiety bezpieczeństwa, capabilities i czas utworzenia, nie są zachowywane, a set-user-ID i set-group-ID są usuwane.
  - **Bezpośrednie obcięcie**, jeśli bezpieczny zapis jest wyłączony albo plik należy do innego użytkownika lub grupy, jest dowiązaniem symbolicznym, punktem montowania lub ma inne twarde dowiązania, albo w jego katalogu nie można pisać. **Nie jest to operacja atomowa**: plik jest najpierw obcinany, więc po błędzie (np. pełnym dysku), awarii lub zaniku zasilania może być pusty albo niekompletny, a starego tekstu już nie ma. **`.bak` wtedy nie powstaje**, nawet przy włączonych kopiach, tak samo jak w Windows. Po błędzie tekst nadal jest w edytorze.
  - Nie ma automatycznego przejścia z pierwszego sposobu na drugi: jeśli zastąpienie się nie uda, jest to błąd, a plik pozostaje bez zmian.
- Kopie zapasowe (`<nazwa>.bak`), tylko przy zastępowaniu:
  - Stary i nowy plik są atomowo zamieniane miejscami (`RENAME_EXCHANGE`), a potem stary staje się `.bak`. Gdzie nie jest to obsługiwane, np. w NFS, używane jest tymczasowe twarde dowiązanie. Jeśli nie ma też twardych dowiązań, pliku brakuje przez chwilę między dwiema zmianami nazwy z `RENAME_NOREPLACE`. Jeśli i to nie jest obsługiwane, wynikiem jest `ENOTSUP` i nic się nie zmienia: takie pliki można zapisać tylko bez kopii zapasowych lub bez bezpiecznego zapisu.
  - Poprzedni `.bak` jest zastępowany na końcu, gdy nowy plik jest już na miejscu. Jeśli to się nie uda, wszystko wraca na miejsce. Jeśli nawet to się nie uda albo proces zostanie w tym czasie zabity, stary tekst pozostaje w `FAR*.tmp` lub `.far-*-backup-*.tmp`, który nie jest automatycznie usuwany.
  - `.bak` nie może być samym plikiem ani nowym plikiem pod żadną nazwą, także przez dowiązania: jest to `EINVAL`, zanim cokolwiek się zmieni. Każde inne dowiązanie symboliczne o tej nazwie jest zastępowane, a jego cel pozostaje nietknięty. Katalogi, potoki i urządzenia są błędem.
- Zmiany z zewnątrz: jeśli przed zastąpieniem nazwę przejmie inny plik, wynikiem jest `EBUSY` i nic nie jest nadpisywane. Bez kopii zapasowej między sprawdzeniem a `rename` jest bardzo krótkie okno, podobnie jak przy tymczasowym twardym dowiązaniu. Z `RENAME_EXCHANGE` sprawdzenie następuje po zamianie, a `RENAME_NOREPLACE` nigdy niczego nie zastępuje. Zmiany wprowadzone w tym samym pliku przez inny program w trakcie zapisu nie są wykrywane: są w `.bak` albo przepadają. Nie ma blokad. Programy, które mają plik otwarty, nadal używają starego.
- Edytor i podgląd odmawiają otwarcia potoków i urządzeń znakowych błędem `ENOTSUP`: otwarcie może się zablokować, a danych nie da się odczytać dwa razy. `far -v -` czyta standardowe wejście.
- Kosz jest zgodny z freedesktop.org: `~/.local/share/Trash`, a w innych systemach plików `.Trash/<uid>` lub `.Trash-<uid>` w punkcie montowania. Nic nie jest kopiowane między systemami plików: jeśli czegoś nie da się przenieść do kosza, jest to błąd z wyborem dla każdego obiektu: usunąć trwale, pominąć, pominąć wszystkie albo anulować. Pytanie pojawia się także przy wyłączonych potwierdzeniach usuwania. Inaczej niż w Windows, pierwszy obiekt nie decyduje o pozostałych. Przywracanie należy do środowiska graficznego.
- Wymazywanie nie rusza danych, na które wskazują dowiązania, urządzenia, potoki i gniazda, usuwana jest tylko nazwa. Tak jak w Windows, niczego nie gwarantuje na SSD, przy copy-on-write i dla danych w dzienniku.
- Drzewo dotyczy zamontowanego systemu plików, a nie całego `/`: to, co jest zamontowane wewnątrz, jest pokazywane, ale bez zawartości, więc `/proc` ani serwer sieciowy nie są skanowane. Pamięć podręczna jest rozpoznawana po punkcie montowania i identyfikatorze systemu plików. Jeśli nie jest on unikalny, np. inny pendrive z FAT w tym samym miejscu, drzewo może być nieaktualne do czasu Ctrl+R.
- Podczas długich operacji `wakeful` prosi logind przez magistralę systemową, żeby nie usypiał komputera i nie uznawał sesji za bezczynną (`os::inhibit_sleep`). Jeśli zasady nie pozwalają blokować usypiania, prosi tylko o to drugie, bez żadnych pytań. Gdy nie ma magistrali lub logind albo odpowiedzi przez 1 sekundę, operacja trwa bez blokady. Blokada znika wraz z obiektem lub procesem. Test używa fałszywego logind, prawdziwy nie był testowany.
- Niedostępne: lista procesów blokujących plik (nie ma obowiązkowych blokad), nazwy nieobsługiwanych znaków, opis typu pliku w szybkim podglądzie, ponowne wczytanie środowiska (błąd linkera).

Terminal (`console`, `platform.terminal`) w Linuksie:
- Działają wejście, wyświetlanie na ekranie, kursor, kolory, tryby, rozmiar, tytuł i integracja z powłoką oryginalnej klasy `console`. To, co nie działa, jest wymienione niżej.
- Terminalowy selektor RGB zachowuje kostkę kolorów, powiększenie, regulację kanałów i 16 własnych kolorów. Przycisk otwierający systemowe okno wyboru koloru jest dostępny tylko w Windows.
- Terminal to standardowe wejście i wyjście. Nic się nie zmienia, dopóki nie zostanie ustawiony tryb, tak samo jak w Windows:

  ```cpp
  const auto Input = console.GetInputHandle();
  DWORD Mode;
  console.GetMode(Input, Mode); // Zapamiętanie trybu początkowego
  console.SetMode(Input, ENABLE_WINDOW_INPUT | ENABLE_MOUSE_INPUT | ENABLE_EXTENDED_FLAGS); // Wejście: bez ENABLE_LINE_INPUT
  INPUT_RECORD Record;
  console.ReadOneInput(Record); // PeekOneInput, WriteInput, FlushInputBuffer, GetNumberOfInputEvents
  console.SetMode(Input, Mode); // Wyjście
  ```

- Żeby to przetestować, wystarczy `TEST_CASE` we własnym pliku i `make -f makefile_gcc_linux test EXTRA_TEST_SRCS=my_test.cpp`. Należy wywołać `forkpty` i w procesie potomnym użyć globalnego `console`. W procesie Catch2 trzeba najpierw przywrócić `SIG_DFL`: zastępowana jest tylko domyślna obsługa sygnałów. Terminal jest gotowy, gdy na wyjściu pojawi się `ESC [ ? 1006 h`.
- `SetMode` z trybem początkowym, zwykłe zakończenie, `SIGHUP`, `SIGINT`, `SIGQUIT`, `SIGTERM` i awarie przywracają ustawienia `termios` i wyłączają wszystko, co zostało włączone. Tak samo `SIGTSTP`, a `SIGCONT` wchodzi ponownie. `SIGKILL` i `_exit` niczego nie przywracają. Nieodczytane wejście jest przy wyjściu odrzucane, a już odebrane rekordy nie.
- `PeekOneInput` i `GetNumberOfInputEvents` nigdy nie czekają, `ReadOneInput` czeka. Błędy są w `errno`, zamknięty terminal to `EIO`, a nieobsługiwane tryby to `ENOTSUP`.
- Esc jest zgłaszany po 100 ms bez kolejnych bajtów: do tego czasu może to być Alt+klawisz lub początek sekwencji. Niedokończone sekwencje są odrzucane po 1 sekundzie.
- Przy wejściu włączane są: zgłaszanie fokusu, mysz SGR, `modifyOtherKeys` z xterma i protokół klawiatury kitty. Ctrl+Enter wymaga jednego z dwóch ostatnich. Osobne zdarzenia naciśnięcia i zwolnienia, także samych Ctrl, Alt i Shift, wymagają protokołu kitty. Bez niego zwolnienie następuje od razu po naciśnięciu.
- Wejście przełącza też na ekran alternatywny i go czyści, a wyjście wraca na główny z domyślnymi kolorami i widocznym kursorem. Polecenia powłoki działają więc na ekranie głównym, a ich wyników nie widać pod panelami.
- `WriteOutput` używa oryginalnego `make_vt_sequence`. Obszar jest przycinany do ekranu i bufora, a jeśli nic nie zostaje, jest to `EINVAL`. Podczas rysowania zawijanie wierszy jest wyłączone, więc nic nie może przewinąć ekranu, nawet gdy okno właśnie się zmniejszyło. Poza naszym trybem jest to `ENXIO`.
- Znaki sterujące w komórkach są zastępowane tymi samymi symbolami co w Windows. Wszystko, co `wcwidth` uznaje za niedrukowalne lub o zerowej szerokości (znaki łączące, bidi, niepoprawne bajty nazw plików), jest pokazywane jako U+FFFD, podobnie jak szerokie znaki przy wyłączonym `char_width`. Szerokości pochodzą z glibc, terminal może mieć inne.
- Terminale nie mówią, co jest na ekranie, więc `ReadOutput` zwraca to, co umieściło tam `WriteOutput`. Po zmianie rozmiaru, wstrzymaniu lub `console.Write` zawartość jest nieznana: `ENODATA`, dopóki nie zostanie narysowana ponownie.
- Po `console.Write` pozycja kursora jest pobierana z terminala. Brak odpowiedzi przez 1 sekundę to `ETIMEDOUT` i do następnego wejścia nie ma kolejnych zapytań. Klawisze naciśnięte w tym czasie nie giną.
- Rozmiar kursora to kształt: 25 to domyślny kształt terminala, do 50 - podkreślenie, powyżej - blok.
- Po `SIGCONT` pojawia się `WINDOW_BUFFER_SIZE_EVENT`, nawet jeśli rozmiar się nie zmienił (wtedy 0x0): wszystko trzeba narysować od nowa.
- `TERM=dumb`: żadnych sekwencji, tylko klawisze, rysowanie to `ENOTSUP`. `TERM=linux`: bez protokołów klawiatury i kształtów kursora.
- Terminale nie udostępniają układu klawiatury: kody klawiszy pochodzą z układu US, a znaki spoza niego, np. Alt+ą, mają kod 0 i właściwy `UnicodeChar`. Kombinacje z Win są ignorowane.
- Znaki sterujące w tytułach są zastępowane, a katalogi (`OSC 7`) kodowane procentowo, więc nie da się w nich przemycić sekwencji.
- Testy jednostkowe używają prawdziwych pseudoterminali, ale nie prawdziwych emulatorów terminala: wyjście sprawdza minimalny emulator w `platform.terminal.cpp`. Działają też oryginalne testy `console.vt_*`. `ScreenBuf` jest testowany bez `Flush`, który wymaga makr i menedżera okien.
- `SetPalette` zmienia kolory tylko wtedy, gdy terminal najpierw poda obecne (`OSC 4`), bo są one przywracane przy wyjściu, wstrzymaniu i sygnałach kończących proces. W przeciwnym razie kończy się błędem i niczego nie zmienia. `TERM=linux` i `TERM=dumb` to `ENOTSUP`.
- Zapytania o paletę i klastry grafemów (tryb 2027) czekają 1 sekundę. Po jednym przekroczeniu czasu nie ma kolejnych do następnego wejścia. Nieznany stan klastrów grafemów jest uznawany za wyłączony.
- `SetSize` i `SetScreenBufferSize` robią to samo: proszą terminal o zmianę rozmiaru okna, co najmniej 20x10. Wiele terminali to ignoruje. Jeśli po 500 ms rozmiar nie jest taki jak żądany, jest to `ENOTSUP`. Maksymalizacja to też tylko prośba, jej wynik nie jest znany.
- Strony kodowe: tylko UTF-8, pozostałe to `ENOTSUP`. Jest jeden bufor ekranu, `SetActiveScreenBuffer` przyjmuje tylko bieżące wyjście. `GetWindow` zawsze zwraca null: okno i jego ikona należą do terminala.
- `OpenInput` i `OpenOutput` zastępują przekierowane standardowe wejście i wyjście przez `/dev/tty`, a oryginalne pozostają dostępne. Przekierowane stderr pozostaje bez zmian.
- Nieprzeniesione, błędy linkera: przewijanie, `unstash_output`, układy klawiatury, `SetControlHandler`, `SetWindowRect`. `wAttributes` w `get_console_screen_buffer_info` ma zawsze wartość 0, bo wymaga zapytania do terminala: należy używać `GetTextAttributes`.

Schowek (`clipboard`, `platform.clipboard`) w Linuksie:
- Schowek systemowy to zaznaczenie `CLIPBOARD` serwera X, obsługiwane przez GTK 3 w osobnym wątku. Wątek rusza przy pierwszym użyciu schowka. Zaznaczenie wklejane środkowym przyciskiem myszy (`PRIMARY`) nie jest używane.
- W Waylandzie działa przez Xwayland: natywny protokół udostępnia schowek tylko aktywnemu oknu, a jest nim okno terminala. Wymiana z aplikacjami Waylanda zależy od kompozytora: niektóre pozwalają na nią tylko wtedy, gdy aktywne jest okno X11. Testowano tylko z Xvfb.
- Bez `DISPLAY` nic nie jest uruchamiane, a wszystkie operacje kończą się błędem. Schowek wewnętrzny nigdy nie jest używany zamiast systemowego. `GDK_BACKEND`, jeśli jest ustawione, musi dopuszczać `x11`.
- Tekst jest w UTF-8, a znaki NUL wewnątrz są zachowywane. To, czego nie da się zapisać w UTF-8, np. niepoprawne bajty nazw plików, jest przenoszone dokładnie tylko między Farami w Linuksie, inne programy dostają U+FFFD. Jeden NUL na końcu cudzego tekstu jest uznawany za jego zakończenie.
- Bloki pionowe mają te same nazwy formatów co w Windows: `FAR_VerticalBlock_Unicode`, `MSDEVColumnSelect`, `Borland IDE Block Type`. Format OEM starych wersji nie jest obsługiwany.
- Pliki to `text/uri-list`, `x-special/gnome-copied-files` i `application/x-kde-cutselection` (kopiowanie lub wycinanie). Są wklejane jako tekst, po jednej ścieżce w wierszu. Sam Far nie wkleja plików, tak samo jak w Windows.
- `eol::system` to LF, więc skopiowane listy nazw i fragmenty ekranu mają linuksowe końce wierszy.
- Dane należą do procesu: po zakończeniu Fara znikają, chyba że przejmie je menedżer schowka. Gdy Far jest wstrzymany, inne aplikacje nie mogą ich wkleić.
- Limit to 5 sekund na operację, np. gdy właściciel danych się zawiesi, wynikiem jest wtedy `ETIMEDOUT`. Operacja, która przekroczyła limit, nie zmienia później schowka. Jedyny wyjątek to serwer, który przestaje odpowiadać już w trakcie samej zmiany: Far czeka jeszcze 5 sekund, a potem wynik nie jest znany.
- Jeśli połączenie z serwerem X zostanie zerwane podczas inicjalizacji GTK, zanim Far przejmie obsługę błędu, proces może się zakończyć. GTK może też wypisywać ostrzeżenia na stderr.
- Jeśli serwer X zostanie zamknięty, Far działa dalej, ale do ponownego uruchomienia bez schowka systemowego (`ENOTCONN`). Nie wpływa to na połączenia wtyczek z serwerami X. Gdy serwer nie odpowiada, zakończenie Fara trwa do 4 sekund.
- `ClipboardUnicodeWorkaround` nie ma znaczenia: nie ma niejawnych konwersji z ANSI.
- Testy nigdy nie używają schowka użytkownika: są pomijane, jeśli `FAR_TEST_CLIPBOARD_DISPLAY` nie jest takie samo jak `DISPLAY`, a `test_clipboard` ustawia je tylko dla własnego Xvfb.

Klawiatura (`keyboard`) w Linuksie:
- Obliczanie i konwersja klawiszy są oryginalne: `InputRecordToKey`, `KeyToInputRecord`, `TranslateKeyToVK`, `FarKeyToInputRecord`, `KeyNameToKey`, `KeyToText`, `KeyToKeyLayout`.
- `Xlat` zamienia znaki w obu kierunkach według `XLat.Table1` i `XLat.Table2` oraz stosuje reguły `XLat.Rules1`–`XLat.Rules3`. Terminal nie podaje bieżącego układu ani nie pozwala go przełączyć, więc Far pomija `XLat.Layouts` i reguły przypisane do konkretnych układów.
- `GetInputRecord` czeka jednocześnie na konsolę i na zdarzenie z `main_loop_process_messages`, bez aktywnego odpytywania. Zdarzenie można ustawić z dowolnego wątku, przed oczekiwaniem lub w jego trakcie, także w środku sekwencji. Kilka sygnałów przed oczekiwaniem to jeden. Jeśli jest też wejście, ma pierwszeństwo, a zdarzenie pozostaje. Wejście powinien czytać tylko jeden wątek.
- `GetInputRecord`, `PeekInputRecord` i `WaitKey` nie mają testów jednostkowych: wymagają makr, wtyczek i menedżera okien. Testy jednostkowe obejmują to, z czego korzystają: oczekiwanie i obliczenia.
- Jeśli terminal zniknął, a `SIGHUP` jest ignorowany (w przeciwnym razie kończy proces), Far dostaje polecenie zakończenia, tak jak po zamknięciu okna w Windows. Wszystko, co nadal czeka na klawisz, dostaje Esc, najwyżej 5 razy na sekundę. Ta część nie jest przetestowana.
- Znak powyżej U+FFFF, np. emoji, nie ma kodu klawisza: klawisz to `KEY_NONE`, a znak jest tylko w `INPUT_RECORD`. Nie da się go więc jeszcze wpisać.
- Układ to zawsze US: nie ma układów narodowych, martwych klawiszy ani wykrywania AltGr. Alt+ą to `KEY_ALT` + U+0105, a nie Alt+A. `KeyToKeyLayout` znajduje odpowiednik z układu US tylko wtedy, gdy jest on w tabelach XLat.
- Terminale nie udostępniają ustawień systemu, więc obowiązują wartości domyślne: kółko przewija 3 wiersze lub znaki, a powtarzanie to 500 ms i około 16 na sekundę.
- Start i zakończenie Fara używają `InitConsole` i `CloseConsole` z `interf`. `SetVideoMode` nie było testowane w działającym Farze. Testy jednostkowe obejmują wywoływane przez nie funkcje `console`.
  - `InitConsole` kończy się błędem z komunikatem, jeśli nie ma terminala, nie obsługuje on sekwencji sterujących albo nie da się odczytać jego rozmiaru lub ustawić trybu.
  - Ctrl+C to zwykły klawisz, nie ma Ctrl+Break. Sygnały przywracają terminal i od razu kończą proces, bez zwykłego zamykania Fara.
  - Początkowy tytuł nie jest znany, terminal przywraca go sam, jeśli potrafi. Ikon nie da się zmienić, więc `consoleicons` i opcje `Interface.SetIcon`, `IconIndex` i `SetAdminIcon` są tylko w Windows. `IsConsoleFullscreen` zawsze zwraca false: dotyczy sprzętowego trybu tekstowego.
  - Alt+F9 prosi terminal o zmaksymalizowanie lub przywrócenie okna, a przy wyłączonej opcji `AltF9` o przełączenie między 80x25 i 80x50.
- Terminal nie udostępnia stanu klawiszy Lock ani ich przełączania. Makro zwraca -1. `xlat_initialize` jest tylko w Windows: ładuje układy klawiatury.

Tekst, czas i oczekiwanie w Linuksie:
- Zmiana wielkości liter i klasy znaków używają locale `C.UTF-8`, niezależnie od ustawień użytkownika. Jeśli go nie ma, używane jest locale użytkownika, a w ostateczności tylko ASCII. Dla rzadkich znaków wyniki mogą się różnić od Windows.
- Wyszukiwanie rozmyte w `string_utils.cpp` stosuje dekompozycję NFKD z ICU, usuwa znaki łączące i zamienia cyfry dziesiętne na ASCII. Obsługuje też m.in. `ł` → `l` i `ß` → `ss`. Zachowuje zakodowane bajty nazw spoza UTF-8 i zwraca pozycję oraz długość dopasowania w oryginalnym tekście.
- Far odczytuje nazwy miesięcy i dni tygodnia oraz format daty i czasu z `LC_TIME`, a separatory liczb i grupowanie cyfr z `LC_NUMERIC`. Korzysta ze zmiennych środowiskowych, a gdy wczytanie ustawień się nie powiedzie, używa locale C. `FormatNumberSeparators` pozwala zmienić separator tysięcy i separator dziesiętny. W `pl_PL.UTF-8` data ma kolejność dzień, miesiąc, rok z kropkami, a liczby mają przecinek dziesiętny i grupy po trzy cyfry. Far używa jednoznakowych separatorów.
- Timer używa zegara monotonicznego i osobnego wątku. Zerowy okres oznacza jedno wywołanie. Wywołania okresowe nie nakładają się, a pominięte terminy nie są nadrabiane. Destruktor anuluje oczekujące wywołania i czeka na zakończenie trwającego.
- Far obsługuje wątki, muteksy, nienazwane zdarzenia, `wait_any`, `wait_all` i porównywanie binarne. Błędy wątków, muteksów, zdarzeń i oczekiwania to `std::system_error`.
- Na `os::thread` można czekać razem ze zdarzeniami. Jest sygnalizowany, gdy jego funkcja się zakończyła, a jego obiekty `thread_local` zostały zniszczone, `join` czeka na sam wątek. `get_id` to identyfikator systemowy, ten sam co w `/proc/self/task`. Działający wątek potrzebuje dwóch deskryptorów.
- `wait_all` resetuje zdarzenia automatyczne dopiero wtedy, gdy wszystko jest sygnalizowane jednocześnie. Jeśli dokładnie w tym momencie inny wątek przejmie jedno z nich, pozostałe są ustawiane ponownie, więc przez chwilę mogą wyglądać na zresetowane. Dwa razy ten sam uchwyt to `EINVAL`.
- `os::mutex` jest rekurencyjny, także przez różne obiekty o tej samej nazwie. Nazwane działają między procesami tego samego użytkownika: `configdb` inicjalizuje pod nimi bazy danych.
  - Są to blokady `flock` na plikach `<nazwa>.lock` w `/run/user/<uid>/far-manager-locks`, a jeśli nie ma `/run/user/<uid>`, w `/tmp/far-manager-locks-<uid>`. System zwalnia je, gdy proces się kończy, nawet po `SIGKILL`. Nie ma odpowiednika `WAIT_ABANDONED`.
  - Środowisko (`HOME`, `XDG_*`, `TMPDIR`) nie jest używane, więc wszystkie procesy użytkownika znajdują te same pliki. Wyjątki to procesy, które widzą inny `/run/user` lub `/tmp`, np. w kontenerach, oraz chwila, gdy `/run/user/<uid>` pojawia się lub znika (pierwsze logowanie, ostatnie wylogowanie) podczas używania muteksu.
  - Katalogi i pliki muszą należeć do użytkownika i być niedostępne dla innych, dowiązania nie są śledzone. Wszystko inne to błąd, zwykle `EPERM`, bez przechodzenia na inną ścieżkę. Inny użytkownik może więc uniemożliwić blokowanie, tworząc wcześniej ten katalog w `/tmp`, ale nie może na nie wpłynąć w żaden inny sposób.
  - Far nigdy nie usuwa pustych plików. Nie należy ich usuwać, gdy Far działa: stary i nowy plik to różne blokady. Ich czas jest aktualizowany przy każdym użyciu, żeby okresowe czyszczenie `/tmp` nie ruszało tych używanych.
  - Inaczej niż w Windows, wątek, który zakończył się bez odblokowania, nie zwalnia muteksu, dopóki nie zakończy się proces lub nie zostaną zniszczone wszystkie obiekty o tej nazwie. Obiektów utworzonych przed `fork` nie należy używać w procesie potomnym.
  - Nie jest to `handle`: `wait`, `is_signaled`, `wait_any` i `wait_all` z muteksem, samym lub razem z czymkolwiek innym, to błędy kompilacji. Far ich nie używa.
- `os::shared_mutex` to `std::shared_mutex`: w obrębie jednego procesu, nierekurencyjny.
- Nazwane zdarzenia kończą się błędem `ENOTSUP`.

Wyrażenia regularne (`RegExp`) w Linuksie:
- To oryginalny silnik, działają też jego oryginalne testy.
- Znak powyżej U+FFFF to jeden znak dla `.`, klas, kwantyfikatorów, odwołań wstecznych i pozycji dopasowania. W Windows to dwa znaki.
- Można go zapisać wprost, jako `\x{1F600}` (do 6 cyfr, najwyżej `10FFFF`, tylko w Linuksie) albo jako `\xD83D\xDE00`, także na granicach zakresów: `[\x{1F600}-\x{1F64F}]`. Bez nawiasów nadal obowiązują najwyżej 4 cyfry: `\x1F600` to U+1F60 i `0`.
- Wyrażenia dopasowujące połówki osobno, np. `\xD83D[\xDE00-\xDE4F]` lub `[\xD800-\xDBFF][\xDC00-\xDFFF]`, nie znajdują takich znaków: należy użyć zakresów całych znaków. Niesparowane surogaty, np. niepoprawne bajty nazw plików, znajduje `\xDC80` lub `[\xDC80-\xDCFF]`.
- `\d` to tylko `0` - `9`, pozostałe cyfry dziesiętne pasują do `\i` i `\w`. `\s` to White_Space z Unicode, także spacje niełamliwe, niezależnie od locale.
- Klasy używają tej samej mapy bitowej 8 KB co w Windows, a znaki powyżej U+FFFF są posortowaną listą zakresów. Optymalizacja pierwszego znaku ich nie pomija.

### Diagnostyka w Linuksie

- W Linuksie pole `Build date` pokazuje datę i godzinę kompilacji `cmdline.cpp`. Przy ustawionym `SOURCE_DATE_EPOCH` GCC używa podanego czasu w UTC. Po zmianie tej zmiennej trzeba ponownie skompilować ten plik.
- `tracer.current_stacktrace` pobiera stos bieżącego wątku przez `backtrace`. `dladdr` rozpoznaje załadowane moduły i symbole dynamiczne. Dla funkcji bez wyeksportowanej nazwy pozostaje przesunięcie w module. Brak numerów wierszy i osobnych ramek funkcji rozwiniętych przez kompilator.
- Przy aktywnym wyjątku C++ `exception_stacktrace` zwraca pusty stos i ustawia `errno` na `ENOTSUP`. ABI nie udostępnia stosu z miejsca rzucenia wyjątku.
- Nazwa wątku mieści do 15 bajtów UTF-8. Komunikaty diagnostyczne trafiają na standardowe wyjście błędów. Wykrywanie debuggera korzysta z `TracerPid` w `/proc/thread-self/status`.

Interfejs użytkownika i ustawienia w Linuksie:
- Dialogi, menu, pola edycji, filtry, kolorowanie plików, historia, makra, menedżer wtyczek i bazy danych są oryginalne i wlinkowane w Fara. W działającym Farze sprawdzono tylko to, co wymieniono na początku.
- Ustawienia wtyczek i inne ustawienia hierarchiczne (`configdb`): baza jest zamykana synchronicznie, przed powrotem z wywołania. Windows zamyka ją w tle i czeka na to przez nazwane zdarzenie. Tworzenie, sprawdzanie i import bazy chroni muteks wspólny dla procesów Fara danego użytkownika. Potem równoczesny dostęp obsługuje SQLite.
- Przy obsłudze list w oknach dialogowych i wyników makr `os::memory::is_pointer` odrzuca małe liczby i sprawdza w `/proc/self/maps`, czy adres należy do obszaru z prawem odczytu. Gdy mapa jest niedostępna, zwraca fałsz. Za istnienie obiektu właściwego typu nadal odpowiada wywołujący.
- `KeyMacro::CallFar` obsługuje ścieżki POSIX i sygnał dźwiękowy terminala. `kbdLayout` zwraca 0, bo terminal nie udostępnia układu klawiatury. `Window.Scroll` zwraca fałsz, ponieważ historia przewijania należy do terminala.
- Lista zadań odczytuje PID i nazwę z `/proc`. F2 przełącza na ścieżkę programu, jeśli jest dostępna, a Ctrl+R odświeża listę. Delete po potwierdzeniu wysyła `SIGTERM` przez `pidfd`, bez ponownego użycia numeru PID. Far nie kończy siebie ani procesu 1. Bez deskryptora procesu można tylko przeglądać wpis. Terminal nie pozwala przełączać okien.
- Testy jednostkowe obejmują pola edycji, `use_forward_slashes`, `open_stream`, `copy_file` i rezerwowanie skrótów w menu. `configdb`, `fnparse`, `hilight`, `map_file`, `plugins` i `sqlitedb` nie są objęte natywnymi testami jednostkowymi.
- Czas podwójnego kliknięcia to 500 ms, czyli wartość domyślna w Windows: terminale go nie udostępniają.
- Kody klawiszy mają tylko 16 bitów na znak, więc znaki powyżej U+FFFF nie mogą być jeszcze klawiszami. W ustawieniach kolorowania plików są zapisywane w `Mark`, a dawne `MarkChar` ma wartość 0.
- Modyfikator `S` plików listy (`!@S!`) nie zmienia `\`: jest to część nazwy.
- Adaptery wtyczek to `Adapters/*.so`.
- Far wczytuje opcje (`config`) przy starcie. Ich zmiana i zapis nie były osobno testowane. Wartości domyślne inne niż w Windows:
  - `System.Executor`: `~` to `%HOME%`, `Comspec` to `%SHELL%`, `ComspecArguments` to `-c {0}`.
  - `System.QuotedSymbols` zawiera dodatkowo `$*?|<>#~"\`, tabulator i znak nowego wiersza. Nazwy są nadal tylko ujmowane w `"`, co nie wyłącza w powłoce znaków `$`, `` ` ``, `"` i `\`.
  - Grupa masek `exec` to `*.sh,*.run,*.appimage`. Prawo do wykonywania nie jest brane pod uwagę.
  - `System.Sort.DigitsAsNumbers` jest włączone, jak w Windows 7+.
  - Nie ma `Panel.Info.InfoComputerNameFormat` ani `InfoUserNameFormat`: to formaty nazw Windows.
- Ustawienia globalne (`GetFarIniString`, `GetFarIniInt`) są w pliku `<ścieżka pliku wykonywalnego>.ini`, zob. `Far.exe.example.ini`. Wielkość liter w nazwach nie ma znaczenia, liczy się pierwsza sekcja i pierwszy klucz, `;` zaczyna komentarz tylko na początku wiersza. Plik jest w UTF-8 albo w UTF-16LE z BOM. Jeśli nie da się go odczytać, bez komunikatu używane są wartości domyślne. Kod odczytu (`os::GetPrivateProfileString`, `os::GetPrivateProfileInt`) jest przetestowany.

Wtyczki w Linuksie. Należy ustawić `LUA_DIR` tak jak na początku, a polecenia uruchamiać w katalogu `plugins`:

| Polecenie | Działanie |
| --- | --- |
| `make -f makefile_all_gcc_linux -j8 check` | Buduje już przeniesione wtyczki i sprawdza, czy każdy plik `.so` eksportuje te same funkcje co DLL, ładuje się z kompletem symboli i zwraca właściwe metadane z `GetGlobalInfoW`. Potem uruchamia `posix_test.cpp` wtyczki, jeśli istnieje. Musi się udać. |
| `make -f makefile_all_gcc_linux status` | Przebudowuje wszystkie wtyczki z `makefile_all_gcc` i wypisuje pierwszy błąd każdej nieudanej. Kończy się błędem, jeśli nie uda się którakolwiek z nich. |
| `make -f makefile_all_gcc_linux clean` | Usuwa pliki utworzone przez tę kompilację. Wszystko inne w katalogach wynikowych pozostaje. |

- Nazwy, źródła, pliki `.def` i dokumentacja pochodzą z oryginalnego `makefile_gcc` każdej wtyczki. Jedna wtyczka: `make -C align -f ../makefile_gcc_linux`. Wyniki trafiają do `<wtyczka>/Release.64.linux.gcc`.
- Kompilacja obejmuje wszystkie wtyczki z `makefile_all_gcc`. `compare`, `emenu`, `farcmds`, `filecase`, `hlfviewer`, `luamacro`, `network`, `proclist` i `tmppanel` mają testy funkcjonalne, które wywołują eksportowane funkcje, ale z hostem testowym (`common/posix/plugin_test_host.hpp`). W `align`, `autowrap`, `brackets`, `drawline`, `editcase` i `samefolder` sprawdzane są tylko ładowanie i metadane. `arclite` nie ma jeszcze takich testów funkcjonalnych. W działającym Farze sprawdzono otwarcie okna `compare`, uruchomienie makra Lua klawiszem F9 na x64, a w `arclite` otwarcie archiwum ZIP, rozpakowanie z niego przez F5, utworzenie archiwum ZIP i dodanie do niego pliku. CRC i zawartość plików w nowym archiwum sprawdzono niezależnie. Innych operacji wtyczek nie testowano w działającym Farze.
- `compare` rozróżnia wielkość liter. Przy porównywaniu zawartości odczytuje cele dowiązań symbolicznych i nie wchodzi do wskazywanych katalogów. Urządzenia i potoki zgłasza jako błąd otwarcia. Po zmianie kolejności nazw w panelu pomija zaznaczanie wyników. Nie zmienia tytułu terminala.
- W Linuksie `AdvControl(ACTL_CHECKESCAPE)` wywołuje `CheckForEscSilent()` w Farze. Sprawdza jedno zdarzenie wejściowe i sygnalizuje Esc, Break lub zamykanie Fara. Test wtyczki symuluje odpowiedź hosta. Przerywanie operacji przez Esc nie było testowane w działającym Farze.
- `plugapi.cpp` kompiluje się w Linuksie. `os::fs::create_file` pomija flagi współdzielenia plików z Windows. W Linuksie `RegExpControl` nie zapisuje jeszcze błędów wyrażeń regularnych w dzienniku.
- `filecase`: nic nigdy nie jest nadpisywane. Jeśli nowa nazwa już istnieje albo system plików nie obsługuje `RENAME_NOREPLACE`, element bez komunikatu zachowuje nazwę. Najprawdopodobniej dotyczy to każdej zmiany wielkości liter w systemach plików, które jej nie rozróżniają, np. FAT (nietestowane). Nazwy dowiązań są zmieniane, ale ich cele nie są odwiedzane. `\` i kropka na końcu są częścią nazwy.
- `hlfviewer`: w `%NAZWA%` w wierszu poleceń wielkość liter ma znaczenie. Plik tymczasowy na niezapisany tekst jest w UTF-8 i może go czytać tylko użytkownik.
- `tmppanel`: listy są w UTF-8 lub UTF-16 ze znacznikiem kolejności bajtów. Bez znacznika bajty są odczytywane jako natywne nazwy plików, także gdy nie są poprawnym UTF-8. Zapis używa UTF-8 lub UTF-16LE ze znacznikiem. Lista nie może zawierać nazwy z CR lub LF. Polecenie po `<` wykonuje `/bin/sh`, a wtyczka przechwytuje standardowe wyjście i błędy. Do otwarcia pliku z menu potrzebny jest `xdg-open`.
- `emenu` pokazuje menu tekstowe z własnymi poleceniami i uruchamia narzędzia pulpitu bez użycia powłoki. Do otwierania służy `xdg-open` lub `gio`. Kosz i odmontowywanie korzystają z `gio`. Plik lub jego właściwości pokazuje menedżer plików wywołany przez `gdbus` lub `dbus-send`. Kopiowanie i wycinanie plików wymaga `wl-copy` lub `xclip`, a wycinanie jest niedostępne w KDE. Jeśli brakuje narzędzia, polecenie jest nieaktywne. Niedostępne są menu graficzne, wklejanie plików, „Otwórz za pomocą”, „Wyślij do” i polecenia innych aplikacji. Pliki w panelach wtyczek nie są obsługiwane.
- `network` pokazuje sieciowe systemy plików z lokalnej tablicy montowań, pogrupowane według serwerów. Otwiera ich punkty montowania, przechowuje ulubione i odmontowuje zasoby, jeśli system na to pozwala. Nie skanuje sieci, nie łączy się z serwerami, niczego nie montuje, nie pyta o hasła ani ich nie zapisuje. Mapowanie dysków i drukarki są niedostępne.
- `proclist` odczytuje lokalne procesy z `/proc`. F8 wysyła `SIGKILL`, a Shift+F1 i Shift+F2 zmieniają wartość nice. Obie operacje zależą od uprawnień bieżącego użytkownika. Ze zmiennych środowiskowych widoczne są tylko nazwy. Typowe zapisy haseł i tokenów w wierszach poleceń są maskowane, ale nie da się w ten sposób rozpoznać wszystkich. Niedostępne są zdalne komputery, tytuły okien, przełączanie na okno i część liczników wydajności.
- `farcmds` korzysta z natywnego kodu opisanego w [pomocy wtyczki](../plugins/farcmds/FARCmdsEng.hlf). Polecenia, których wyjście jest przechwytywane, działają synchronicznie przez `/bin/sh -c` i bez danych wejściowych. Niedostępne są odtwarzanie wyjścia na konsoli, podgląd na żywo, polecenia interaktywne, aliasy konsoli Windows i skróty `.lnk`.
- `arclite` korzysta z systemowej biblioteki libarchive zamiast `7z.dll`. Formaty i opcje zależą od zainstalowanej wersji i różnią się od wersji dla Windows. Nie można załadować bibliotek 7-Zip dla Windows, tworzyć samorozpakowujących się archiwów dla Windows ani szyfrować nazw plików w archiwum. Aktualizacja zapisuje nowe archiwum. Jeśli czegoś nie da się skopiować bez strat, np. zaszyfrowanych elementów lub komentarzy ZIP, wtyczka odmawia aktualizacji, a stare archiwum pozostaje nienaruszone. Poniższe polecenia tworzą archiwum ZIP, dodają drugi plik i otwierają archiwum w panelu, gdzie F5 rozpakowuje zaznaczone pliki.

  ```text
  arc:c -t:zip out.zip first.txt
  arc:u out.zip second.txt
  arc:out.zip
  ```

- `luamacro` to oryginalny LuaMacro dostosowany do POSIX. Zawiera swój LuaFar i oryginalne Lua 5.1.5 w jednej bibliotece. Testy ładowania i testy funkcjonalne przeszły na x64 i ARM64. Aby szybko sprawdzić działanie, wpisz `lua:far.Message("OK")` w wierszu poleceń Fara i naciśnij Enter. Powinno pojawić się okno z komunikatem `OK`. LuaJIT i jego biblioteka `ffi` są niedostępne. Nie ma też `win.ShellExecute`, `win.GetRegKey`, `win.SetRegKey` ani `win.GetConsoleScreenBufferInfo`. Makra zależne od ścieżek, programów lub bibliotek DLL z Windows wymagają zmian. Binarne moduły Lua nie są obsługiwane, nawet jako natywne pliki `.so`, ponieważ wtyczka nie eksportuje API C języka Lua.
- Katalog wynikowy jest stały. Dozwolone zmienne w wierszu poleceń: `CC`, `CXX`, `GCC_PREFIX`, `DEBUG`, `USERC`, `USERCPP`, `INSTALL_DIR` (ścieżka bezwzględna, tylko dla celu `install`), `LUA_DIR`. Wszystkie inne są błędem, podobnie jak `-e`, `-i` i `-t`.
- `plugins/common/posix/windows.h` zawiera tylko typy i funkcje tekstowe używane przez przeniesione wtyczki. Zakaz zaślepek obowiązuje także tam. Porównywanie jest binarne, nie językowe.
- Nazwy plików należy konwertować przez `plugins/common/posix/native_name.hpp`: zasady są takie same jak w `os::fs`, także dla nazw niebędących UTF-8.
- Linkowanie z `-z defs`: użycie nieprzeniesionego API jest błędem kompilacji lub linkowania.

Ładowanie wtyczek (`plclass`, `os::rtdl`) w Linuksie:
- To oryginalna `native_plugin_factory`. Testy obejmują to, co wywołuje: na przeniesionych wtyczkach znajdują eksporty, ładują oryginalny `native_plugin_module`, pobierają funkcje, wywołują `GetGlobalInfoW` i wyładowują moduł. Dalsze kroki, od `SetStartupInfoW`, sprawdzono w działającym Farze tylko na operacjach wtyczek wymienionych wyżej.
- Linux nie ładuje wtyczek OEM z Far 1.x. Opcja `-u` dotycząca ich ustawień w rejestrze jest dostępna tylko w Windows.
- Wtyczka to plik `*.so` (wielkość liter ma znaczenie), który eksportuje `GetGlobalInfoW`. Tak jak w Windows, wyszukiwanie tylko czyta plik (`os::rtdl::find_export`, libelf): niczego nie ładuje ani nie wykonuje. Programy, biblioteki dla innych architektur, biblioteki bez nagłówków sekcji, potoki i urządzenia nie są wtyczkami. Przyczyna trafia do logu.
- Moduły są ładowane z `RTLD_NOW | RTLD_LOCAL`: brak zależności lub symbolu to błąd z tekstem z `dlerror`. Zależności nie są szukane w katalogu wtyczki, należy użyć `RUNPATH` z `$ORIGIN`.
- Eksporty modułu to tylko jego własne funkcje, a nie funkcje jego zależności.
- `dlclose` nie gwarantuje wyładowania biblioteki, np. gdy ma ona symbole `STB_GNU_UNIQUE`. Testy sprawdzają, czy przeniesione wtyczki są wyładowywane.
- Wyjątki C++ z wtyczek są obsługiwane tak jak w Windows. Nie ma SEH: awaria wtyczki to awaria Fara.

Wyjątki i awarie (`exception_handler`) w Linuksie:
- Wyjątki C++, także z wtyczek, przechodzą przez oryginalne `cpp_try`, `exception_ptr` i funkcje obsługi. Nieprzechwycony wyjątek i `std::terminate` dają pełny raport, po czym Far kończy pracę. Po wyjątku wtyczkę nadal można wyładować.
- Raport podaje wartości rzuconych liczb, `std::string` i `std::wstring`. Dla pozostałych typów, także `char const*` i `wchar_t const*`, zawiera tylko nazwę typu: wskaźnik może być nieprawidłowy, a jego odczyt mógłby przerwać tworzenie raportu.
- Gdy interfejs nie działa, komunikat i pytanie pojawiają się w terminalu. Jeśli nikt nie może odpowiedzieć (standardowe wejście lub wyjście błędów nie jest terminalem, koniec pliku, Far działa w tle), Far wypisuje komunikat i kończy pracę z kodem 1.
- Jeśli pełnego raportu nie da się utworzyć, np. z braku pamięci, Far wypisuje typ wyjątku na standardowym wyjściu błędów i wywołuje `abort()`, zob. niżej.
- Raport to `CrashLogs/<nazwa>/bug_report.txt` w profilu lokalnym. Zawiera wyjątek, informacje o systemie, wątki, moduły i stos z miejsca przechwycenia wyjątku: ABI nie udostępnia stosu z miejsca rzucenia. Nie ma w nim rejestrów, deasemblacji ani stosów innych wątków. Katalog nie jest otwierany automatycznie.
- `SIGSEGV`, `SIGBUS`, `SIGFPE`, `SIGILL` i `SIGABRT` powodują przywrócenie terminala i zapis krótkiego raportu w `CrashLogs/crash_<czas>_<pid>.txt`, a jego ścieżka trafia na standardowe wyjście błędów. Raport zawiera wersję, sygnał i jego kod, adres błędu lub nadawcę, wątek oraz `RIP`, `RSP` i `EFLAGS`. Nie ma w nim stosu, bo `backtrace` nie jest async-signal-safe: do tego służy zrzut core lub debugger. Pozostałe rejestry są pominięte, bo mogą zawierać dane użytkownika. Potem następuje akcja domyślna, więc kod zakończenia i zrzut core są takie same jak bez obsługi w Farze. Nie ma okna dialogowego ani możliwości kontynuowania: po takim sygnale wolno używać tylko funkcji async-signal-safe.
- Jeśli raportu nie da się zapisać, cały trafia na standardowe wyjście błędów, a nie do schowka. Dotyczy to też ścieżki profilu dłuższej niż limit systemu (`PATH_MAX`, 4096 bajtów): nigdy nie jest ona obcinana.
- Raporty może czytać tylko użytkownik (0600) i nigdy nie nadpisują istniejących plików. Nie zawierają wiersza poleceń, środowiska ani zawartości pamięci, ale w tekście wyjątku i ścieżkach mogą być dane użytkownika. Far nie tworzy zrzutów pamięci; o zrzutach core decydują ustawienia systemu.
- Przepełnienie stosu jest raportowane tylko w głównym wątku: pozostałe wątki nie mają alternatywnego stosu sygnałów.
- Sygnały, które mają już obsługę, pozostają bez zmian. `-x` wyłącza raporty: przywracany jest tylko terminal.
- Testy wykonują każdą awarię w procesie potomnym z wyłączonymi zrzutami core. Okno dialogowe wyjątku nie jest testowane. `exception_handler_test.cpp` jest tylko kompilowany: jego test wymaga oryginalnej klasy `Plugin` i `unhandled_exception_filter`, a one całego interfejsu użytkownika.

Uruchamianie (`main.cpp`) w Linuksie:
- To oryginalny punkt wejścia programu `Far`. Start z panelami i zakończenie przez F10 sprawdzono w działającym Farze.
- Argumenty są czytane z `/proc/self/cmdline`: mogą być potrzebne jeszcze przed `main()`.
- Tylko `-` rozpoczyna przełącznik: `/` rozpoczyna ścieżkę. Nazwy zaczynające się od `-` należy podawać jako `./-nazwa`.
- Domyślny profil: `$XDG_CONFIG_HOME/Far Manager/Profile` (`~/.config`), profil lokalny: `$XDG_STATE_HOME/Far Manager/Profile` (`~/.local/state`). Brakujące katalogi są tworzone z domyślnymi uprawnieniami (`umask`), a nie z zalecanymi przez specyfikację XDG 0700. Testy jednostkowe tworzą je tak samo jak `InitProfile`, ale nie uruchamiają samego `InitProfile`.
- `%NAZWA%` jest rozwijana tak samo jak w Windows, ale wielkość liter w nazwach ma znaczenie.
- Nie dotyczy, tylko Windows: SEH i vectored handlers, raporty CRT i obsługa jego nieprawidłowych parametrów, `SetErrorMode`, low-fragmentation heap, `RegisterApplicationRestart`, `SetConsoleKeyShortcuts`.
- `exception.cpp` używa dziennika i śladów stosu. W Linuksie błędy systemowe pochodzą z `errno`. `new_handler` obsługuje nieudane alokacje C++ przez `std::set_new_handler`. Na terminalu Enter ponawia próbę, Esc odmawia (w trybie kanonicznym wymaga Enter). Bez terminala zgłaszane jest `std::bad_alloc`. Nie obejmuje `malloc`.
### Uruchamianie poleceń w Linuksie

- Far sprawdza `IF [NOT] EXIST` i `IF [NOT] DEFINED`. Proste nazwy mogą korzystać ze skojarzeń Fara. Polecenia powłoki trafiają do `System.Executor.Comspec` (domyślnie `$SHELL`, awaryjnie `/bin/sh`). W `ComspecArguments` parametr `{0}` musi wystąpić raz jako osobny argument. Aliasy zależą od powłoki działającej nieinteraktywnie. Nie ma aliasów DOSKEY.
- Panel rozpoznaje zwykłe pliki z prawem wykonania i uruchamia je bez powłoki. Dokumenty, adresy URL i katalogi otwiera przez `xdg-open`. Nazwa pozostaje jednym argumentem, także gdy zawiera spacje lub znaki specjalne. W historii poleceń ścieżki z panelu mają składnię cytowania powłoki POSIX.
- Proces potomny otrzymuje katalog roboczy Fara i przy pracy na pierwszym planie przejmuje terminal. Far czeka na zakończenie, przywraca terminal również po błędzie lub sygnale i zgłasza kod `128 + numer sygnału` przy przerwaniu sygnałem. Bez kontroli zadań zatrzymana grupa (Ctrl+Z) jest od razu wznawiana.
- Tryb `no_wait` tworzy osobną sesję ze standardowymi strumieniami podłączonymi do `/dev/null`. Nie otwiera okna terminala. `RunAs` zwraca `ENOTSUP`. Potrzebne jest glibc 2.35 lub nowsze z `posix_spawn_file_actions_addtcsetpgrp_np`.

### Dziennik (`log`) w Linuksie

- Far zachowuje poziomy dziennika, filtrowanie, tryby `sync` i `async` oraz możliwość łączenia kilku wyjść. Nazwy zmiennych środowiskowych zawierają kropki, dlatego w Bashu użyj `env` zamiast `export`. Poniższe polecenie uruchom w katalogu z programem `Far`.

  ```sh
  env far.log.sink=file far.log.level=debug far.log.sink.file.path=/tmp ./Far
  ```

- `far.log.sink`: jedna z poniższych nazw lub kilka, np. `file,console`. `far.log.sink.<nazwa>.mode`: `async` (domyślnie) lub `sync`. `far.log.trace.level` i `far.log.trace.depth` sterują śladami stosu.
- `file`: nowy plik `.txt` w katalogu `far.log.sink.file.path`, domyślnie w bieżącym. UTF-8 z BOM, LF. Niepoprawne bajty nazw plików są zapisywane bez zmian. Uprawnienia zależą od `umask`, a dziennik może zawierać ścieżki i wiersze poleceń.
- `stdout`: UTF-8. Jeśli Far działa z interfejsem, wyjście musi być przekierowane do pliku lub potoku, inaczej zostanie odrzucone: to ten sam ekran. Gdy zapis się nie uda, np. na pełnym dysku, reszta dziennika przepada bez komunikatu.
- `console`: tylko z interfejsem. Far przechowuje w pamięci ostatnie 9999 wierszy, a polecenie `far:log` lub Ctrl+Shift+L pokazuje je w miejscu paneli. Nowe komunikaty pojawiają się od razu. Strzałki, PgUp, PgDn, Home, End i kółko przewijają, Esc wraca. Długie wiersze nie są zawijane. Po zamknięciu Fara wszystko znika.
- Wyjście `debug` korzysta z `os::debug::print`, które zapisuje komunikaty na standardowe wyjście błędów (`stderr`).
- `pipe` jest tylko w Windows, podobnie jak osobna przeglądarka dziennika (`/service:log_viewer`): nie ma standardowego sposobu na otwarcie nowego okna terminala. Zamiast tego można użyć `file` i `tail -f`. Nie da się też przechwycić komunikatów diagnostycznych innych bibliotek.
- Nieznane lub odrzucone wyjście wyłącza dziennik bez komunikatu, tak samo jak w Windows. Gdy wyjść jest kilka, jest pomijane, a pozostałe dostają ostrzeżenie.
- W trybie `async` ostatnie komunikaty przepadają, jeśli proces zakończy sygnał. Do badania awarii należy użyć `sync`.
- Dziennik zaczyna się od wersji jądra i `PRETTY_NAME` z `os-release` (`platform.version`), bez nazwy komputera.
- `mix.cpp` korzysta już z dziennika. Nie wszystkie moduły zapisują komunikaty w Linuksie. Dotyczy to m.in. `console.cpp`.

### Powiadomienia systemowe i zmiany w katalogach w Linuksie

- Oryginalna kolejka komunikatów wybudza pętlę obsługi wejścia. Zmiany w `/proc/self/mountinfo` sygnalizują potrzebę ponownego odczytu listy montowań. Zmiany w `/etc/localtime` i `/etc/locale.conf` wykrywane przez inotify unieważniają pamięć podręczną ustawień regionalnych Fara. Proces zachowuje bieżące ustawienia regionalne i odziedziczone środowisko.
- Panel informacji pokazuje nazwę komputera, użytkownika według efektywnego UID, bieżący punkt montowania i pamięć fizyczną z `/proc/meminfo` (MemTotal i MemAvailable). Po włączeniu informacji o zasilaniu odczytuje `/sys/class/power_supply` i pokazuje osobno każdą baterię systemową. Pozostały czas pracy pojawia się tylko wtedy, gdy podaje go sterownik.
- Powiadomienia o zasilaniu trafiają do aktywnych odbiorców po zdarzeniach `power_supply` z jądra. Far nie odpytuje okresowo baterii. Jeśli kontener blokuje jedno ze źródeł, pozostałe nadal działają.
- `FileSystemWatcher` obserwuje przez inotify jeden katalog i jego bezpośrednią zawartość. Łączy zwykłe zmiany w najwyżej jedno żądanie odświeżenia na sekundę. Przeniesienie, usunięcie lub odmontowanie katalogu albo przepełnienie kolejki przerywa obserwację i od razu wywołuje żądanie odświeżenia. Podczas odświeżania `restart_if_needed()` ponawia próbę obserwacji pod pierwotną ścieżką.


Sortowanie (`string_sort`) w Linuksie:
- Porządek binarny porównuje wartości znaków. Niezmienny korzysta z tablic ICU `root` i stawia wielkie litery przed małymi. Językowy używa ustawień `LC_ALL`, `LC_COLLATE` lub `LANG` w tej kolejności. Dla polskich reguł ustaw np. `LC_COLLATE=pl_PL.UTF-8` przy pustym `LC_ALL`.
- Domyślnie sortowanie językowe ignoruje wielkość liter i porównuje ciągi cyfr jako liczby. Przy równych liczbach więcej zer wiodących daje wcześniejszą pozycję. ICU dzieli ciągi dłuższe niż 254 cyfry znaczące na części. W trybie językowym nazwy z niepoprawnymi bajtami UTF-8 trafiają za poprawne i są porównywane binarnie z uwzględnieniem wybranych opcji.

### Postęp i powiadomienia w terminalu

- Far wysyła sekwencję `OSC 9;4`, aby wskazać postęp, wstrzymanie, błąd lub operację o nieznanym czasie trwania. Sposób prezentacji zależy od terminala. Na konsoli wirtualnej Linuksa (`TERM=linux`) Far pomija tę sekwencję.
- `taskbar::flash()` wysyła sygnał terminala (`BEL`). Terminal decyduje, czy mignąć, wydać dźwięk lub pozostać bez reakcji, również przy aktywnym oknie. Far nie wysyła postępu ani sygnału przy przekierowanym wyjściu lub `TERM=dumb`.
