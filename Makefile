# Phoenix - self-healing, context-aware Huffman compression
#
#   make            build ./phoenix
#   make test       unit tests + self-healing torture test + end-to-end tests
#   make clean      remove build output
#
# Windows: run build.bat, or use "mingw32-make" from MSYS2 / MinGW.

CC      ?= cc
CFLAGS  ?= -O2
WARN     = -std=c99 -Wall -Wextra -Wpedantic -Wshadow -Wstrict-prototypes -Wmissing-prototypes
LDLIBS   = -lm

LIB_SRC = src/util.c src/crc32.c src/huffman.c src/context.c src/block.c \
          src/heal.c src/container.c src/explain.c
HDRS    = $(wildcard src/*.h)

ifeq ($(OS),Windows_NT)
  EXE    = .exe
  CFLAGS += -D__USE_MINGW_ANSI_STDIO=1
  # MinGW has gcc but often no "cc"
  ifeq ($(origin CC),default)
    CC = gcc
  endif
endif

all: phoenix$(EXE)

phoenix$(EXE): $(LIB_SRC) src/main.c $(HDRS)
	$(CC) $(CFLAGS) $(WARN) -o $@ $(LIB_SRC) src/main.c $(LDLIBS)

tests/unit$(EXE): tests/unit.c $(LIB_SRC) $(HDRS)
	$(CC) $(CFLAGS) $(WARN) -o $@ tests/unit.c $(LIB_SRC) $(LDLIBS)

tests/selfheal$(EXE): tests/selfheal.c $(LIB_SRC) $(HDRS)
	$(CC) $(CFLAGS) $(WARN) -o $@ tests/selfheal.c $(LIB_SRC) $(LDLIBS)

tests/tools$(EXE): tests/tools.c
	$(CC) $(CFLAGS) -std=c99 -o $@ tests/tools.c

test: phoenix$(EXE) tests/unit$(EXE) tests/selfheal$(EXE) tests/tools$(EXE)
	./tests/unit$(EXE)
	mkdir -p tests/tmp
	./tests/selfheal$(EXE)
	sh tests/run_tests.sh ./phoenix$(EXE)

# quick check without the (slower) exhaustive self-healing test
check: phoenix$(EXE) tests/unit$(EXE) tests/tools$(EXE)
	./tests/unit$(EXE)
	sh tests/run_tests.sh ./phoenix$(EXE)

clean:
	rm -f phoenix phoenix.exe tests/unit tests/unit.exe tests/selfheal tests/selfheal.exe \
	      tests/tools tests/tools.exe
	rm -rf tests/tmp

.PHONY: all test check clean
