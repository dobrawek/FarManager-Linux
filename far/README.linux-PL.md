# Natywna kompilacja dla Linuksa (w trakcie prac)

[English](README.linux.md)

**Nie ma jeszcze działającego Far Managera dla Linuksa.** Ta kompilacja buduje oryginalne źródła
z listy `SRCS` w `makefile_gcc` natywnym GCC, plik po pliku, i służy do prowadzenia portu.
Niczego nie linkuje. Kompilacja dla Windows pozostaje bez zmian.

Wymagania: Linux x86_64, GCC 14+, GNU make 4+, m4, gawk, python3, binutils.

Polecenia należy uruchamiać w katalogu `far`:

| Polecenie | Działanie |
| --- | --- |
| `make -f makefile_gcc_linux -j8 check` | Kompiluje już przeniesione pliki i sprawdza, czy powstały niepuste obiekty ELF. Musi się udać. |
| `make -f makefile_gcc_linux -j8 status` | Próbuje skompilować wszystkie pliki, wypisuje podsumowanie i pierwszy błąd każdego nieudanego. |
| `make -f makefile_gcc_linux main` | Kompiluje oryginalny `main.cpp` i pokazuje wszystkie jego błędy. |
| `make -f makefile_gcc_linux -j8 -k` | Kompiluje wszystko. |
| `make -f makefile_gcc_linux clean` | Czyści. |

Wszystko poza `check` i `clean` obecnie **kończy się błędem i jest to oczekiwane**: kod wyjścia jest niezerowy,
dopóki nie skompilują się wszystkie pliki. Wyniki trafiają do `Release.64.linux.gcc`.

Zasady:
- Nie dodawać zaślepek tylko po to, żeby plik się skompilował. Brak implementacji ma pozostać błędem.
- `platform.sdk/sdk_posix.h` jest wyłącznie na typy danych i stałe, które Far sam przechowuje lub udostępnia wtyczkom, nie na funkcje API.
- `wchar_t` ma 32 bity. `-fshort-wchar` nie wchodzi w grę: jest niezgodne z libstdc++ i glibc.
- Gdy kolejny plik zacznie się kompilować, należy dopisać go do `READY_SRCS` w `makefile_gcc_linux`.
