# FLACOUT - decompiled from flacout.exe (Ken Silverman, Jul  3 2014 build)
#
# builds the Linux port: ./flacout

CC      ?= cc
CFLAGS  ?= -O2 -Wall -Wextra -Wno-unused-parameter
LDFLAGS ?= -lm

SRCS = src/main.c src/util.c src/wav.c src/flacdec.c src/flacenc.c \
       src/scheduler.c src/md5.c
HDRS = src/flacout.h

all: flacout

flacout: $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) -o $@ $(SRCS) $(LDFLAGS)

clean:
	rm -f flacout

.PHONY: all clean
