CC     ?= cc
CFLAGS ?= -std=c99 -O2 -Wall -Wextra -Wpedantic

LIB_SRC = gbapu.c gbtrack.c gbtsong.c midi.c demo.c
LIB_HDR = gbapu.h gbtrack.h midi.h demo.h

all: song play editor

# Offline WAV renderer. No -lm: the sound library does not use libm.
song: song.c $(LIB_SRC) $(LIB_HDR)
	$(CC) $(CFLAGS) -o $@ song.c $(LIB_SRC)

# Real-time player. libm/pthread/dl are for miniaudio only.
play: play.c s8audio.o miniaudio_impl.o $(LIB_SRC) $(LIB_HDR)
	$(CC) $(CFLAGS) -o $@ play.c s8audio.o miniaudio_impl.o $(LIB_SRC) -lpthread -lm -ldl

# Tracker editor. s8audio.c uses C11 atomics for the lock-free audio bridge.
editor: editor.c s8audio.o miniaudio_impl.o $(LIB_SRC) $(LIB_HDR)
	$(CC) $(CFLAGS) -o $@ editor.c s8audio.o miniaudio_impl.o $(LIB_SRC) -lpthread -lm -ldl

s8audio.o: s8audio.c s8audio.h $(LIB_HDR) third_party/miniaudio.h
	$(CC) $(subst -std=c99,-std=c11,$(CFLAGS)) -c -o $@ s8audio.c

# miniaudio is third-party: build it once, without our strict warnings.
miniaudio_impl.o: miniaudio_impl.c third_party/miniaudio.h
	$(CC) -O2 -c -o $@ miniaudio_impl.c

song.wav: song
	./song

# Tests also link without -lm, which checks the library stays libm-free.
tests/run_tests: tests/test.c $(LIB_SRC) $(LIB_HDR)
	$(CC) $(CFLAGS) -o $@ tests/test.c $(LIB_SRC)

# Hardware accuracy: ports of blargg's dmg_sound test cases (APU only).
tests/run_accuracy: tests/accuracy.c gbapu.c gbapu.h
	$(CC) $(CFLAGS) -o $@ tests/accuracy.c gbapu.c

test: tests/run_tests tests/run_accuracy
	./tests/run_tests
	./tests/run_accuracy

# Re-record the demo render hashes after an intentional sound change.
golden: tests/run_tests
	./tests/run_tests --write-golden

clean:
	rm -f song play editor song.wav *.o tests/run_tests tests/run_accuracy

.PHONY: all clean test golden
