CC = x86_64-w64-mingw32-gcc
CFLAGS ?= -O2 -Wall -Wextra -Werror
OUT ?= draw.exe

$(OUT): draw.c
	$(CC) $(CFLAGS) -o $@ $< -ld3d11 -ldxgi -ldxguid -ld3dcompiler_47
