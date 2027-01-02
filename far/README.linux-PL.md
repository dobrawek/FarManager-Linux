# Natywna kompilacja dla Linuksa (w trakcie prac)

[English](README.linux.md)

**Nie ma jeszcze działającego Far Managera dla Linuksa.** Ta kompilacja buduje oryginalne źródła
z listy `SRCS` w `makefile_gcc` natywnym GCC, plik po pliku, i służy do prowadzenia portu.
Nie linkuje Fara. Kompilacja dla Windows pozostaje bez zmian.

Wymagania: Linux x86_64, glibc z `statx`, `renameat2` i `fchmodat` bez podążania za dowiązaniami, zamontowany `/proc`, GCC 14+, GNU make 4+, m4, gawk, python3, binutils.

Testowano tylko z glibc 2.43 i GCC 15.2.0: kompilację przeniesionych plików i ich testy jednostkowe, nie samego Fara. Minimalna wersja glibc nie jest znana, inne biblioteki C nie były testowane.

Polecenia należy uruchamiać w katalogu `far`:

| Polecenie | Działanie |
| --- | --- |
| `make -f makefile_gcc_linux -j8 check` | Kompiluje już przeniesione pliki i sprawdza, czy powstały niepuste obiekty ELF, a potem uruchamia `test`. Musi się udać. |
| `make -f makefile_gcc_linux -j8 test` | Linkuje oryginalne pliki z `TEST_SRCS` z programem uruchamiającym Catch2 (`testing_native.cpp`) i wykonuje ich testy jednostkowe. Musi się udać. |
| `make -f makefile_gcc_linux -j8 status` | Próbuje skompilować wszystkie pliki, wypisuje podsumowanie i pierwszy błąd każdego nieudanego. |
| `make -f makefile_gcc_linux main` | Kompiluje oryginalny `main.cpp`. Musi się udać. |
| `make -f makefile_gcc_linux -j8 -k` | Kompiluje wszystko. |
| `make -f makefile_gcc_linux clean` | Czyści. |

Wszystko poza `check`, `test`, `main` i `clean` obecnie **kończy się błędem i jest to oczekiwane**: kod wyjścia jest niezerowy,
dopóki nie skompilują się wszystkie pliki. Wyniki trafiają do `Release.64.linux.gcc`.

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
- Czas utworzenia można odczytać, ale nie ustawić.
- `copy_file` kopiuje zawartość, uprawnienia (z uwzględnieniem `umask`, tylko dla nowych plików) oraz czasy dostępu i modyfikacji zwykłych plików. Dziury są zapisywane jako zera. Flagi nie są obsługiwane.
  - Istniejący plik jest zastępowany kompletną kopią, a nie nadpisywany: po błędzie, anulowaniu lub wyjątku pozostaje nienaruszony. Dowiązania symboliczne do niego pozostają dowiązaniami. Jego inne twarde dowiązania zachowują starą zawartość. Tylko `PROGRESS_STOP` zastępuje go niekompletną kopią.
  - Nowy plik zachowuje właściciela, uprawnienia, ACL i atrybuty `user.*` zastępowanego. Jeśli to niemożliwe albo w jego katalogu nie można tworzyć plików, jest to błąd.
  - Jeśli plik docelowy zostanie w trakcie kopiowania przeniesiony lub zastąpiony, wynikiem jest `EBUSY` i nic nie jest nadpisywane. Zabity proces może zostawić `.far-*.tmp` obok istniejącego pliku albo niekompletny nowy plik.

Ścieżki (`pathmix`, `cvtname`) w Linuksie:
- Jedynym separatorem jest `/`. `\` i `:` to zwykłe znaki, nie ma dysków, ścieżek UNC ani prefiksów `\\?\`. Ścieżka bezwzględna to `root_type::posix`.
- `/` nigdy nie jest skracane do pustego napisu i jest zachowywane przez `path::join`.
- Prefiks wtyczki to wszystko przed pierwszym `:`, o ile nie zawiera `/`: `far:config` ma prefiks, a `/tmp/a:b`, `katalog/a:b` i `./a:b` to ścieżki. `a:b` ma prefiks, plik o tej nazwie to `./a:b`.
- `ConvertNameToFull` usuwa `katalog/..` tylko wtedy, gdy `katalog` jest prawdziwym katalogiem, a system potrafi w tym momencie odnaleźć `katalog/..`. `dowiązanie/..`, `brak/..` oraz `..` po katalogu bez prawa przeszukiwania pozostają bez zmian, więc ścieżka, której nie da się odnaleźć, nie staje się poprawna. To samo dotyczy `.` na końcu. Końcowy ukośnik jest zachowywany. Równoczesne lub późniejsze zmiany w systemie plików mogą sprawić, że wynik będzie się różnił od źródła.
- `equal_paths` rozróżnia wielkość liter, `/tmp/A` i `/tmp/a` to różne katalogi. Na razie używają go tylko panele, menu dysków, katalog wiersza poleceń i ścieżki profili.
- `ConvertNameToReal` rozwija dowiązania. Nieistniejąca część jest dołączana bez zmian.
- Nie ma krótkich nazw: `ConvertNameToShort` i `ConvertNameToLong` zwracają nazwę źródłową.
- Nieprzeniesione: `ConvertNameToUNC` (błąd linkera), `kernel_path` i `get_volume_drive` (błędy kompilacji). `unique_name` jest przeniesione, ale nieprzetestowane.

Katalogi (`dirmix`) w Linuksie:
- `FarChDir` wymaga prawa zarówno do odczytu, jak i do przeszukiwania katalogu. Ścieżka przez dowiązanie jest zachowywana, ale `..` po dowiązaniu to katalog nadrzędny jego celu. Po błędzie bieżący katalog się nie zmienia, a przyczyna jest w `errno`. Tak jak w Windows, jest to katalog samego Fara, a nie procesu.
- Nie ma osobnych bieżących katalogów dla dysków ani łączenia z zasobami sieciowymi: montuje je system.
- `TestFolder`: brak obiektu lub zerwane dowiązanie to `TSTFLD_NOTFOUND`, plik to `TSTFLD_ERROR`, a brak uprawnień to `TSTFLD_NOTACCESS`, także gdy dotyczy katalogu nadrzędnego.
- Bieżący katalog jest sprawdzany za każdym razem, nawet gdy ścieżka jest ta sama: mógł zostać usunięty lub zastąpiony czymś innym.
- `CutToExistingParent` zwraca tylko katalogi lub dowiązania do nich, nigdy pliki.
- `/` w ustawieniach panelu to katalog główny, a nie katalog Fara. Jeśli folder nie jest katalogiem, panel zaczyna w najbliższym istniejącym katalogu nadrzędnym.
- `CreatePath` podąża za dowiązaniami do katalogów, ale niczego nie zastępuje: plik lub zerwane dowiązanie na drodze to błąd.
- Testy obejmują `TestFolder`, `CutToExistingParent` oraz kod wywoływany przez `FarChDir` i `CreatePath` (`change_directory`, `create_path`). Powiadomienie konsoli i `TreeList::AddTreeName` kompilują się, ale nie da się ich zlinkować ani przetestować, dopóki nie zostaną przeniesione `treelist` i reszta `interf`.

Menu dysków (`diskmenu`, `drivemix`) i panel plików (`filelist`) w Linuksie:
- To oryginalne menu Alt+F1 / Alt+F2 i oryginalny panel plików. Kompilują się, ale nie da się ich zlinkować ani uruchomić, dopóki nie zostaną przeniesione potrzebne im pliki. Testy obejmują listę lokalizacji, pozycję początkową, tekst i skróty pozycji oraz kody klawiszy, ale nie menu na ekranie, przełączanie panelu ani wyszukiwanie w nim przez Alt+litera.
- Nie ma liter dysków. Menu pokazuje `/`, katalog domowy, `/media`, `/mnt`, `/run/media` (jeśli istnieją), a potem zamontowane systemy plików według ścieżki. Skróty to `/` dla katalogu głównego oraz `1` - `9` i `0` dla następnych dziesięciu.
- Ctrl+H pokazuje też punkty montowania w `/boot`, `/dev`, `/etc`, `/proc`, `/run`, `/snap`, `/sys`, `/usr` i `/var`. Interfejsy jądra (`proc`, `sysfs`, `cgroup2` itp.), zamontowane pliki i punkty zasłonięte przez inne nie są pokazywane nigdy.
- Pozycja początkowa to najdłuższa lokalizacja zawierająca bieżący katalog: `/mnt/a` nie jest nadrzędne dla `/mnt/ab`. Ścieżka jest porównywana bez zmian, dowiązania nie są rozwijane.
- Punkty montowania są odczytywane z `/proc/self/mountinfo` przy otwarciu menu i po Ctrl+R. Nie ma powiadomień, więc otwarte menu samo się nie zmienia.
- Sieciowe systemy plików są rozpoznawane po typie i przy budowaniu listy nie są odczytywane, więc martwy serwer jej nie zablokuje. Ich etykieta i rozmiar są pobierane tylko po włączeniu w ustawieniach menu (F9), a wybranie takiej pozycji nadal może się zablokować. Pozostałe systemy plików FUSE są uznawane za lokalne.
- Etykieta pochodzi z `/dev/disk/by-label`. Każdy dysk optyczny to „CD-ROM”, a `tmpfs` to dysk RAM.
- Tylko w Windows, niedostępne w menu: odłączanie i wysuwanie (Del, Shift+Del), zamykanie szuflady (Ins), zmiana etykiety (Shift+F6), nazwy z powłoki, dyski wirtualne. Far niczego nie montuje ani nie odmontowuje.
- W panelu: twarde dowiązania są uznawane za obsługiwane wszędzie poza FAT i exFAT, strumieni nie ma. Jeśli odczyt katalogu się nie uda, komunikat pokazuje błąd systemu.
- Po usunięciu lub zmianie nazwy kursor i zaznaczenie są przywracane według dokładnej nazwy: jeśli zniknie `readme`, `README` pozostaje nietknięte. To samo dotyczy wszystkich innych wyszukiwań po pełnej nazwie, także w makrach i na panelach wtyczek, również w systemach plików nierozróżniających wielkości liter. Wyszukiwanie Alt+litera nadal ignoruje wielkość liter. Przetestowana jest sama reguła (`find_file_name`), a nie panel.
- `GetPathRoot` rozwija dowiązania i zwraca punkt montowania z ukośnikiem na końcu: `/`, `/home/`, `/mnt/server/` (zamontowany plik jest zwracany bez ukośnika). Odpowiada to dyskowi w Windows, więc dostają go także wtyczki i `!:`. Bez `/proc` wynikiem jest zawsze `/`.
- `ExtractComputerName` zawsze zwraca pusty napis: nie ma ścieżek sieciowych, a źródło montowania (`server:/export`) nie jest używane zamiast nich.
- Z `flink` i `network` przeniesione są tylko te funkcje, reszta to błąd linkera: dowiązania i ich cele, liczba twardych dowiązań, strumienie, połączenia sieciowe.
- Nadal błędy linkera: obserwowanie systemu plików (automatyczne odświeżanie paneli), `os::last_error`, rozmiary w formacie użytkownika. `GroupDigits` jest przeniesione, ale jego testów nie da się jeszcze zlinkować.
- Nieprzeniesione: `drives_set` i wszystko, co go wymaga, np. wyszukiwanie na wszystkich dyskach.

Terminal (`console`, `platform.terminal`) w Linuksie:
- Działają wejście, wyświetlanie na ekranie, kursor, kolory, tryby, rozmiar, tytuł i integracja z powłoką oryginalnej klasy `console`. To, co nie działa, jest wymienione niżej.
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
- Testy używają prawdziwych pseudoterminali, ale nie prawdziwych emulatorów terminala: wyjście sprawdza minimalny emulator w `platform.terminal.cpp`. Działają też oryginalne testy `console.vt_*`. `ScreenBuf` jest testowany bez `Flush`, który wymaga makr i menedżera okien i nie da się go jeszcze zlinkować.
- Nieprzeniesione, błędy linkera: paleta, zmiana rozmiaru okna, przewijanie, `unstash_output`, aliasy, strony kodowe, układy klawiatury, `SetControlHandler`, wykrywanie klastrów grafemów. `wAttributes` w `get_console_screen_buffer_info` ma zawsze wartość 0, bo wymaga palety: należy używać `GetTextAttributes`.
- `encoding`: przeniesione są tylko surogaty i `swap_bytes`, reszta to błąd linkera.

Klawiatura (`keyboard`) w Linuksie:
- Obliczanie i konwersja klawiszy są oryginalne: `InputRecordToKey`, `KeyToInputRecord`, `TranslateKeyToVK`, `FarKeyToInputRecord`, `KeyNameToKey`, `KeyToText`, `KeyToKeyLayout`.
- `GetInputRecord` czeka jednocześnie na konsolę i na zdarzenie z `main_loop_process_messages`, bez aktywnego odpytywania. Zdarzenie można ustawić z dowolnego wątku, przed oczekiwaniem lub w jego trakcie, także w środku sekwencji. Kilka sygnałów przed oczekiwaniem to jeden. Jeśli jest też wejście, ma pierwszeństwo, a zdarzenie pozostaje. Wejście powinien czytać tylko jeden wątek.
- `GetInputRecord`, `PeekInputRecord` i `WaitKey` kompilują się, ale nie da się ich jeszcze zlinkować: wymagają makr, wtyczek i menedżera okien. Testy obejmują to, z czego korzystają: oczekiwanie i obliczenia.
- Jeśli terminal zniknął, a `SIGHUP` jest ignorowany (w przeciwnym razie kończy proces), Far dostaje polecenie zakończenia, tak jak po zamknięciu okna w Windows. Wszystko, co nadal czeka na klawisz, dostaje Esc, najwyżej 5 razy na sekundę. Ta część nie jest przetestowana.
- Znak powyżej U+FFFF, np. emoji, nie ma kodu klawisza: klawisz to `KEY_NONE`, a znak jest tylko w `INPUT_RECORD`. Nie da się go więc jeszcze wpisać.
- Układ to zawsze US: nie ma układów narodowych, martwych klawiszy ani wykrywania AltGr. Alt+ą to `KEY_ALT` + U+0105, a nie Alt+A. `KeyToKeyLayout` znajduje odpowiednik z układu US tylko wtedy, gdy jest on w tabelach XLat.
- Terminale nie udostępniają ustawień systemu, więc obowiązują wartości domyślne: kółko przewija 3 wiersze lub znaki, a powtarzanie to 500 ms i około 16 na sekundę.
- `interf` jest przeniesiony tylko na tyle, żeby się skompilował i żeby dało się zlinkować `UpdateScreenSize`, jego testy nie są linkowane. `InitConsole`, `CloseConsole`, ikony, tryb pełnoekranowy i Ctrl+Break to błędy linkera. Tak samo `SetFLockState` (klawisze Lock) i `xlat_initialize`. `Xlat` konwertuje tekst, ale nie przełącza układu.

Tekst, czas i oczekiwanie w Linuksie:
- Zmiana wielkości liter i klasy znaków używają locale `C.UTF-8`, niezależnie od ustawień użytkownika. Jeśli go nie ma, używane jest locale użytkownika, a w ostateczności tylko ASCII. Dla rzadkich znaków wyniki mogą się różnić od Windows.
- Przeniesione: nienazwane zdarzenia, `wait_any`, porównywanie binarne i funkcje czasu niezależne od locale użytkownika. Błędy zdarzeń to `std::system_error`.
- Nieprzeniesione, błędy linkera: wątki, muteksy, timery, `wait_all`, sortowanie językowe i niezmienne (invariant), wyszukiwanie rozmyte, locale użytkownika. Nazwane zdarzenia kończą się błędem `ENOTSUP`.

Interfejs użytkownika i ustawienia w Linuksie:
- Dialogi, menu, pola edycji, filtry, kolorowanie plików, historia, makra, menedżer wtyczek i bazy danych kompilują się, ale większość `interf` i potrzebnych im plików nie jest jeszcze przeniesiona, więc niczego z tego nie da się uruchomić.
- Testy obejmują pola edycji, `use_forward_slashes`, `open_stream`, `copy_file` i rezerwowanie skrótów w menu. `configdb`, `fnparse`, `hilight`, `map_file`, `plugins` i `sqlitedb` są tylko kompilowane: ich testów nie da się zlinkować, dopóki nie zostaną przeniesione `log` i inne.
- Czas podwójnego kliknięcia to 500 ms, czyli wartość domyślna w Windows: terminale go nie udostępniają.
- Kody klawiszy mają tylko 16 bitów na znak, więc znaki powyżej U+FFFF nie mogą być jeszcze klawiszami. W ustawieniach kolorowania plików są zapisywane w `Mark`, a dawne `MarkChar` ma wartość 0.
- Modyfikator `S` plików listy (`!@S!`) nie zmienia `\`: jest to część nazwy.
- Adaptery wtyczek to `Adapters/*.so`.

Wtyczki w Linuksie. Polecenia należy uruchamiać w katalogu `plugins`:

| Polecenie | Działanie |
| --- | --- |
| `make -f makefile_all_gcc_linux -j8 check` | Buduje już przeniesione wtyczki i sprawdza, czy każdy plik `.so` eksportuje te same funkcje co DLL, ładuje się z kompletem symboli i zwraca właściwe metadane z `GetGlobalInfoW`. Potem uruchamia `posix_test.cpp` wtyczki, jeśli istnieje. Musi się udać. |
| `make -f makefile_all_gcc_linux status` | Przebudowuje wszystkie wtyczki z `makefile_all_gcc` i wypisuje pierwszy błąd każdej nieudanej. Kończy się błędem, dopóki nie są przeniesione wszystkie. |
| `make -f makefile_all_gcc_linux clean` | Usuwa pliki utworzone przez tę kompilację. Wszystko inne w katalogach wynikowych pozostaje. |

- Nazwy, źródła, pliki `.def` i dokumentacja pochodzą z oryginalnego `makefile_gcc` każdej wtyczki. Jedna wtyczka: `make -C align -f ../makefile_gcc_linux`. Wyniki trafiają do `<wtyczka>/Release.64.linux.gcc`.
- Budują się, 8 z 16: `align`, `autowrap`, `brackets`, `drawline`, `editcase`, `filecase`, `hlfviewer`, `samefolder`. Nie ma jeszcze Fara dla Linuksa, w którym można je uruchomić. `filecase` i `hlfviewer` są testowane na prawdziwych plikach przez eksportowane funkcje, ale z hostem testowym (`common/posix/plugin_test_host.hpp`). W pozostałych poza ładowaniem i metadanymi nic nie było testowane.
- `filecase`: nic nigdy nie jest nadpisywane. Jeśli nowa nazwa już istnieje albo system plików nie obsługuje `RENAME_NOREPLACE`, element bez komunikatu zachowuje nazwę. Najprawdopodobniej dotyczy to każdej zmiany wielkości liter w systemach plików, które jej nie rozróżniają, np. FAT (nietestowane). Nazwy dowiązań są zmieniane, ale ich cele nie są odwiedzane. `\` i kropka na końcu są częścią nazwy.
- `hlfviewer`: w `%NAZWA%` w wierszu poleceń wielkość liter ma znaczenie. Plik tymczasowy na niezapisany tekst jest w UTF-8 i może go czytać tylko użytkownik.
- Katalog wynikowy jest stały. Dozwolone zmienne w wierszu poleceń: `CC`, `CXX`, `GCC_PREFIX`, `DEBUG`, `USERC`, `USERCPP`. Wszystkie inne są błędem, podobnie jak `-e`, `-i` i `-t`.
- Nieprzeniesione, 8 z 16: `arclite`, `compare`, `emenu`, `farcmds`, `luamacro`, `network`, `proclist`, `tmppanel`. `compare` odczytuje Esc bezpośrednio z konsoli. W Linuksie podbierałoby to wejście Farowi, a API wtyczek nie ma zamiennika.
- `plugins/common/posix/windows.h` zawiera tylko typy i funkcje tekstowe używane przez przeniesione wtyczki. Zakaz zaślepek obowiązuje także tam. Porównywanie jest binarne, nie językowe.
- Nazwy plików należy konwertować przez `plugins/common/posix/native_name.hpp`: zasady są takie same jak w `os::fs`, także dla nazw niebędących UTF-8.
- Linkowanie z `-z defs`: użycie nieprzeniesionego API jest błędem kompilacji lub linkowania.

Uruchamianie (`main.cpp`) w Linuksie:
- Kompiluje się, ale nie da się go jeszcze zlinkować ani uruchomić: duża część wywoływanego kodu jest w nieprzeniesionych plikach, np. `interf`, `treelist`, `exception_handler`.
- Argumenty są czytane z `/proc/self/cmdline`: mogą być potrzebne jeszcze przed `main()`.
- Tylko `-` rozpoczyna przełącznik: `/` rozpoczyna ścieżkę. Nazwy zaczynające się od `-` należy podawać jako `./-nazwa`.
- Domyślny profil: `$XDG_CONFIG_HOME/Far Manager/Profile` (`~/.config`), profil lokalny: `$XDG_STATE_HOME/Far Manager/Profile` (`~/.local/state`). Brakujące katalogi są tworzone z domyślnymi uprawnieniami (`umask`), a nie z zalecanymi przez specyfikację XDG 0700. Testy tworzą je tak samo jak `InitProfile`, ale samego `InitProfile` nie da się jeszcze uruchomić.
- `%NAZWA%` jest rozwijana tak samo jak w Windows, ale wielkość liter w nazwach ma znaczenie.
- Nie dotyczy, tylko Windows: SEH i vectored handlers, raporty CRT i obsługa jego nieprawidłowych parametrów, `SetErrorMode`, low-fragmentation heap, `RegisterApplicationRestart`, `SetConsoleKeyShortcuts`.
- Jeszcze nieprzeniesione: obsługa awarii, czyli krytyczne sygnały (`unhandled_exception_filter`), `abort()` (`signal_handler`), `new_handler`, `restore_system_exception_handler`. `main.cpp` nadal używa ich wszystkich, więc do czasu implementacji będą to błędy linkera.
