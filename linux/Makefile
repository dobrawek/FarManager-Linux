UPSTREAM ?= ..
FAR := $(UPSTREAM)/far
FLAGS := $(CPPFLAGS) $(CXXFLAGS) -std=c++23 -funsigned-char
NATIVE := $(FLAGS) -Icompat -isystem "$(FAR)" -include compat/prelude.hpp
MODULES := eol namelist processname
SOURCES := $(MODULES:%=bin/src/%.cpp)
CATCH := $(FAR)/thirdparty/catch2/catch_amalgamated

UI := bin/scrobj.o console/input.cpp console/snapshot.cpp
UI_LIBS := -Wl,--gc-sections -lncursesw

.PHONY: all check prepare
all: bin/far-mask bin/far-preview

# Quoted includes search the source directory first. Use local symlinks
# so compat/ can supply platform.headers.hpp and testing.hpp.
prepare:
	mkdir -p bin/src
	@for name in $(MODULES) scrobj; do \
		src="$(abspath $(FAR))/$$name.cpp"; \
		test -f "$$src" || { echo "Missing $$src" >&2; exit 1; }; \
		ln -sfnT "$$src" "bin/src/$$name.cpp" || exit 1; \
	done

bin/far-mask: prepare
	$(CXX) $(NATIVE) bin/src/processname.cpp platform/names.cpp platform/fs.cpp tools/mask.cpp \
		$(LDFLAGS) $(LDLIBS) -o $@

check: all
	$(CXX) $(FLAGS) -c "$(CATCH).cpp" -o bin/catch.o
	$(CXX) $(NATIVE) -DENABLE_TESTS $(SOURCES) platform/names.cpp platform/fs.cpp tests/core.cpp \
		$(UI) tests/screen.cpp bin/catch.o $(LDFLAGS) $(LDLIBS) $(UI_LIBS) -o bin/core-test
	./bin/core-test
	sh tests/mask.sh
	python3 tests/terminal.py

# Only ScreenObject and SimpleScreenObject are linked, not the shadow subclass.
bin/scrobj.o: prepare
	$(CXX) $(NATIVE) -Icompat/screen -include compat/screen/ui.hpp -ffunction-sections \
		-fdata-sections -c bin/src/scrobj.cpp -o $@

bin/far-preview: bin/scrobj.o
	$(CXX) $(NATIVE) bin/src/processname.cpp platform/names.cpp platform/fs.cpp \
		$(UI) console/terminal.cpp tools/preview.cpp $(LDFLAGS) $(LDLIBS) $(UI_LIBS) -o $@
