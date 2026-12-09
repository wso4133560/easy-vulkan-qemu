#define _WIN32_WINNT 0x0601
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
int main(int argc, char **argv) {
    SetProcessDPIAware();
    DEVMODEW current = {.dmSize = sizeof(DEVMODEW)};
    if (!EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &current))
        return 1;
    if (argc == 1) {
        printf("%lu %lu\n", current.dmPelsWidth, current.dmPelsHeight);
        return 0;
    }
    if (argc != 3)
        return 2;
    const DWORD width = atoi(argv[1]), height = atoi(argv[2]);
    if (current.dmPelsWidth == width && current.dmPelsHeight == height)
        return 0;
    DEVMODEW mode = {.dmSize = sizeof(DEVMODEW),
                     .dmFields = DM_PELSWIDTH | DM_PELSHEIGHT,
                     .dmPelsWidth = width,
                     .dmPelsHeight = height};
    const LONG result = ChangeDisplaySettingsW(&mode, 0);
    if (result != DISP_CHANGE_SUCCESSFUL) {
        fprintf(stderr, "display mode %lux%lu returned %ld; driver modes:", width, height, result);
        for (DWORD i = 0; EnumDisplaySettingsW(NULL, i, &mode); ++i) {
            if (mode.dmBitsPerPel == 32)
                fprintf(stderr, " %lux%lu", mode.dmPelsWidth, mode.dmPelsHeight);
        }
        fputs("\n", stderr);
        return 1;
    }
    return 0;
}
