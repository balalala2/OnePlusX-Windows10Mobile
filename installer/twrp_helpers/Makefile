CROSS_COMPILE ?= arm-linux-gnueabi-
CC            := $(CROSS_COMPILE)gcc
CFLAGS        := -static -O2 -Wall -Wextra -D_FILE_OFFSET_BITS=64
TARGETS := rawio block_patch rdmem

all: $(TARGETS)

rawio: rawio.c
	$(CC) $(CFLAGS) -o $@ $<

block_patch: block_patch.c
	$(CC) $(CFLAGS) -o $@ $<

rdmem: rdmem.c
	$(CC) $(CFLAGS) -o $@ $<

clean:
	rm -f $(TARGETS)

.PHONY: all clean
