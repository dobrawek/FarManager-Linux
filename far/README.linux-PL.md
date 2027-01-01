# Natywna kompilacja dla Linuksa (w trakcie prac)

[English](README.linux.md)

**Nie ma jeszcze działającego Far Managera dla Linuksa.** Ta kompilacja buduje oryginalne źródła
z listy `SRCS` w `makefile_gcc` natywnym GCC, plik po pliku, i służy do prowadzenia portu.
Nie linkuje Fara. Kompilacja dla Windows pozostaje bez zmian.

Wymagania: Linux x86_64, GCC 14+, GNU make 4+, m4, gawk, python3, binutils.

Polecenia należy uruchamiać w katalogu `far`:

| Polecenie | Działanie |
| --- | --- |
| `make -f makefile_gcc_linux -j8 check` | Kompiluje już przeniesione pliki i sprawdza, czy powstały niepuste obiekty ELF, a potem uruchamia `test`. Musi się udać. |
| `make -f makefile_gcc_linux -j8 test` | Linkuje oryginalne pliki z `TEST_SRCS` z programem uruchamiającym Catch2 (`testing_native.cpp`) i wykonuje ich testy jednostkowe. Musi się udać. |
| `make -f makefile_gcc_linux -j8 status` | Próbuje skompilować wszystkie pliki, wypisuje podsumowanie i pierwszy błąd każdego nieudanego. |
| `make -f makefile_gcc_linux main` | Kompiluje oryginalny `main.cpp` i pokazuje wszystkie jego błędy. |
| `make -f makefile_gcc_linux -j8 -k` | Kompiluje wszystko. |
| `make -f makefile_gcc_linux clean` | Czyści. |

Wszystko poza `check`, `test` i `clean` obecnie **kończy się błędem i jest to oczekiwane**: kod wyjścia jest niezerowy,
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
- Ścieżki używają `/`. `path::separator` i reszta `pathmix` nadal są tylko dla Windows.
- Bajty nazw niebędące poprawnym UTF-8 są zamieniane na U+DC80 - U+DCFF i z powrotem.
- `FILE_ATTRIBUTE_READONLY` oznacza brak praw do zapisu, `FILE_ATTRIBUTE_HIDDEN` - kropkę na początku nazwy, `FILE_ATTRIBUTE_REPARSE_POINT` - dowiązanie symboliczne.
- Czas utworzenia można odczytać, ale nie ustawić.
