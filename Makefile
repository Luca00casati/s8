CC     ?= cc
CFLAGS ?= -std=c99 -O2 -Wall -Wextra -Wpedantic

LIB_SRC = gbapu.c gbtrack.c demo.c
LIB_HDR = gbapu.h gbtrack.h demo.h

all: song play

# Offline WAV renderer. No -lm: the sound library does not use libm.
song: song.c $(LIB_SRC) $(LIB_HDR)
	$(CC) $(CFLAGS) -o $@ song.c $(LIB_SRC)

# Real-time player. libm/pthread/dl are for miniaudio only.
play: play.c miniaudio_impl.o $(LIB_SRC) $(LIB_HDR)
	$(CC) $(CFLAGS) -o $@ play.c miniaudio_impl.o $(LIB_SRC) -lpthread -lm -ldl

# miniaudio is third-party: build it once, without our strict warnings.
miniaudio_impl.o: miniaudio_impl.c third_party/miniaudio.h
	$(CC) -O2 -c -o $@ miniaudio_impl.c

song.wav: song
	./song

clean:
	rm -f song play song.wav *.o

.PHONY: all clean
