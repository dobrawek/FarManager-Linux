UPSTREAM ?= ..
FAR := $(UPSTREAM)/far
FLAGS := $(CPPFLAGS) $(CXXFLAGS) -std=c++23 -funsigned-char
NATIVE := $(FLAGS) -Icompat -Icompat/screen -Ibin/src -isystem "$(FAR)" -include compat/prelude.hpp
MODULES := eol namelist processname
SOURCES := $(MODULES:%=bin/src/%.cpp)
CATCH := $(FAR)/thirdparty/catch2/catch_amalgamated

UI := bin/scrobj.o bin/savescr.o console/terminal.cpp console/input.cpp console/snapshot.cpp
UI_LIBS := -lncursesw

.PHONY: all check prepare
all: bin/far-mask bin/far-preview

# Quoted includes search the source directory first. Use local symlinks
# so compat/ can supply platform.headers.hpp and testing.hpp.
prepare:
	mkdir -p bin/src
	@for name in $(MODULES) scrobj savescr; do \
		src="$(abspath $(FAR))/$$name.cpp"; \
		test -f "$$src" || { echo "Missing $$src" >&2; exit 1; }; \
		ln -sfnT "$$src" "bin/src/$$name.cpp" || exit 1; \
	done
	ln -sfnT "$(abspath $(FAR))/savescr.hpp" bin/src/savescr.hpp

bin/far-mask: prepare
	$(CXX) $(NATIVE) bin/src/processname.cpp platform/names.cpp platform/fs.cpp tools/mask.cpp \
		$(LDFLAGS) $(LDLIBS) -o $@

check: all
	$(CXX) $(FLAGS) -c "$(CATCH).cpp" -o bin/catch.o
	$(CXX) $(NATIVE) -DENABLE_TESTS $(SOURCES) platform/names.cpp platform/fs.cpp platform/filesystemwatcher.cpp tests/core.cpp \
		$(UI) tests/screen.cpp bin/catch.o $(LDFLAGS) $(LDLIBS) $(UI_LIBS) -o bin/core-test
	./bin/core-test
	sh tests/mask.sh
	python3 tests/terminal.py


bin/scrobj.o bin/savescr.o: bin/%.o: prepare
	$(CXX) $(NATIVE) -include compat/screen/ui.hpp -c bin/src/$*.cpp -o $@

bin/far-preview: bin/scrobj.o bin/savescr.o
	$(CXX) $(NATIVE) bin/src/processname.cpp platform/names.cpp platform/fs.cpp platform/filesystemwatcher.cpp \
		$(UI) tools/preview.cpp $(LDFLAGS) $(LDLIBS) $(UI_LIBS) -o $@
