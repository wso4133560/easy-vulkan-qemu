#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

// Change only the current session mode. The caller restores the prior dimensions.
int main(int argc, char **argv) {
    DEVMODEW mode = {0};
    mode.dmSize = sizeof(mode);
    if (!EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &mode)) return 1;
    printf("current %lu %lu %lu\n", mode.dmPelsWidth, mode.dmPelsHeight, mode.dmDisplayFrequency);
    if (argc == 2 && !strcmp(argv[1],"--list")) {
        DEVMODEW entry = {0};
        entry.dmSize = sizeof(entry);
        for (DWORD i=0; EnumDisplaySettingsW(NULL,i,&entry); ++i)
            if (entry.dmBitsPerPel == mode.dmBitsPerPel)
                printf("mode %lu %lu %lu\n",entry.dmPelsWidth,entry.dmPelsHeight,entry.dmDisplayFrequency);
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1],"--window")) {
        RECT rect;
        HWND wnd=(HWND)(uintptr_t)strtoull(argv[2],NULL,10);
        if (!GetClientRect(wnd,&rect)) return 2;
        printf("client %ld %ld\n",rect.right-rect.left,rect.bottom-rect.top);
        return 0;
    }
    if (argc == 1) return 0;
    if (argc != 3 && argc != 4) return 2;
    const DWORD width = strtoul(argv[1], NULL, 10), height = strtoul(argv[2], NULL, 10);
    const DWORD refresh = argc == 4 ? strtoul(argv[3], NULL, 10) : mode.dmDisplayFrequency;
    DEVMODEW candidate = {0};
    candidate.dmSize = sizeof(candidate);
    for (DWORD i = 0; EnumDisplaySettingsW(NULL, i, &candidate); ++i) {
        if (candidate.dmPelsWidth == width && candidate.dmPelsHeight == height &&
            candidate.dmBitsPerPel == mode.dmBitsPerPel && candidate.dmDisplayFrequency == refresh) {
            LONG result = ChangeDisplaySettingsW(&candidate, 0);
            printf("requested %lu %lu %lu result %ld\n", width, height, refresh, result);
            return result == DISP_CHANGE_SUCCESSFUL ? 0 : 3;
        }
    }
    printf("unavailable %lu %lu %lu\n", width, height, refresh);
    return 4;
}
