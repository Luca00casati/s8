CC      ?= cc
CFLAGS  ?= -std=c99 -O2 -Wall -Wextra -Wpedantic
AR      ?= ar
PREFIX  ?= /usr/local
DESTDIR ?=

VERSION = $(shell sed -n 's/^#define S8_VERSION "\(.*\)"/\1/p' gbtrack.h)

# The sound library: no dependencies, not even libm.
LIB_SRC = gbapu.c gbtrack.c gbtsong.c midi.c
LIB_HDR = gbapu.h gbtrack.h midi.h
LIB_OBJ = $(LIB_SRC:.c=.o)
LIB     = libs8.a

# Programs also share the demo song.
APP_OBJ = demo.o
APP_HDR = $(LIB_HDR) demo.h

all: $(LIB) song play editor

lib: $(LIB)

$(LIB): $(LIB_OBJ)
	$(AR) rcs $@ $(LIB_OBJ)

%.o: %.c $(APP_HDR)
	$(CC) $(CFLAGS) -c -o $@ $<

# Offline WAV renderer. No -lm: the sound library does not use libm.
song: song.c $(APP_OBJ) $(LIB) $(APP_HDR)
	$(CC) $(CFLAGS) -o $@ song.c $(APP_OBJ) $(LIB)

# Real-time player and tracker editor. libm/pthread/dl are for miniaudio.
play: play.c s8audio.o miniaudio_impl.o $(APP_OBJ) $(LIB) $(APP_HDR)
	$(CC) $(CFLAGS) -o $@ play.c s8audio.o miniaudio_impl.o $(APP_OBJ) $(LIB) -lpthread -lm -ldl

editor: editor.c s8audio.o miniaudio_impl.o $(APP_OBJ) $(LIB) $(APP_HDR)
	$(CC) $(CFLAGS) -o $@ editor.c s8audio.o miniaudio_impl.o $(APP_OBJ) $(LIB) -lpthread -lm -ldl

# s8audio.c uses C11 atomics for the lock-free audio bridge.
s8audio.o: s8audio.c s8audio.h $(APP_HDR) third_party/miniaudio.h
	$(CC) $(subst -std=c99,-std=c11,$(CFLAGS)) -c -o $@ s8audio.c

# miniaudio is third-party: build it once, without our strict warnings.
miniaudio_impl.o: miniaudio_impl.c third_party/miniaudio.h
	$(CC) -O2 -c -o $@ miniaudio_impl.c

song.wav: song
	./song

# Tests also link without -lm, which checks the library stays libm-free.
tests/run_tests: tests/test.c $(APP_OBJ) $(LIB) $(APP_HDR)
	$(CC) $(CFLAGS) -o $@ tests/test.c $(APP_OBJ) $(LIB)

# Hardware accuracy: ports of blargg's dmg_sound test cases (APU only).
tests/run_accuracy: tests/accuracy.c $(LIB) gbapu.h
	$(CC) $(CFLAGS) -o $@ tests/accuracy.c $(LIB)

# The public headers must also compile as C++.
tests/cxx_check: tests/cxx_check.cpp $(LIB) $(LIB_HDR)
	$(CXX) -std=c++11 -Wall -Wextra -o $@ tests/cxx_check.cpp $(LIB)

test: tests/run_tests tests/run_accuracy tests/cxx_check
	./tests/run_tests
	./tests/run_accuracy
	./tests/cxx_check

# Re-record the demo render hashes after an intentional sound change.
golden: tests/run_tests
	./tests/run_tests --write-golden

# make install [PREFIX=/usr/local] [DESTDIR=staging]
#   -> include/s8/*.h, lib/libs8.a, lib/pkgconfig/s8.pc
install: $(LIB)
	mkdir -p $(DESTDIR)$(PREFIX)/include/s8 $(DESTDIR)$(PREFIX)/lib/pkgconfig
	cp $(LIB_HDR) $(DESTDIR)$(PREFIX)/include/s8/
	cp $(LIB) $(DESTDIR)$(PREFIX)/lib/
	sed -e 's|@PREFIX@|$(PREFIX)|' -e 's|@VERSION@|$(VERSION)|' s8.pc.in > $(DESTDIR)$(PREFIX)/lib/pkgconfig/s8.pc

uninstall:
	rm -rf $(DESTDIR)$(PREFIX)/include/s8
	rm -f $(DESTDIR)$(PREFIX)/lib/$(LIB) $(DESTDIR)$(PREFIX)/lib/pkgconfig/s8.pc

clean:
	rm -f song play editor song.wav *.o $(LIB) tests/run_tests tests/run_accuracy tests/cxx_check

.PHONY: all lib clean test golden install uninstall
