CC ?= cc
CFLAGS ?= -O2 -Wall -Wextra
LDLIBS = -lvulkan
.PHONY: all check
all: libevq-export.so

libevq-export.so: vulkan-export.c
	$(CC) $(CFLAGS) -fPIC -shared $< $(LDLIBS) -o $@

import-check: import-check.c
	$(CC) $(CFLAGS) $< $(LDLIBS) -o $@

guest.o: guest.S
	as --32 $< -o $@

guest.elf: guest.o
	ld -m elf_i386 -Ttext 0x100000 -e _start $< -o $@

check: libevq-export.so import-check guest.elf
	python3 smoke.py
