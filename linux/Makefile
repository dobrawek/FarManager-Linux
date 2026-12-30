UPSTREAM ?= ..
FAR := $(UPSTREAM)/far
FLAGS := $(CPPFLAGS) $(CXXFLAGS) -std=c++23 -funsigned-char
NATIVE := $(FLAGS) -Icompat -I"$(FAR)" -include compat/prelude.hpp
MODULES := eol namelist processname
SOURCES := $(MODULES:%=bin/src/%.cpp)
CATCH := $(FAR)/thirdparty/catch2/catch_amalgamated

.PHONY: all check prepare
all: bin/far-mask bin/far-preview

# Quoted includes search the source directory first. Use local symlinks
# so compat/ can supply platform.headers.hpp and testing.hpp.
prepare:
	mkdir -p bin/src
	@for name in $(MODULES); do \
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
		bin/catch.o $(LDFLAGS) $(LDLIBS) -o bin/core-test
	./bin/core-test
	sh tests/mask.sh
	python3 tests/terminal.py

bin/far-preview: prepare
	$(CXX) $(NATIVE) bin/src/processname.cpp platform/names.cpp platform/fs.cpp \
		console/terminal.cpp tools/preview.cpp $(LDFLAGS) $(LDLIBS) -lncursesw -o $@
