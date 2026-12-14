#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dwmapi.h>
#include <stdio.h>
#include <stdlib.h>

/* A passive desktop timing observer. No DwmFlush, priority or timer changes. */
int main(int argc, char **argv)
{
    LARGE_INTEGER frequency, start, before, after;
    DEVMODEW mode = {0};
    int seconds = argc == 3 ? atoi(argv[1]) : 0;
    if (seconds < 1 || seconds > 300) {
        fprintf(stderr, "Usage: dwm-timing seconds output.csv\n");
        return 2;
    }
    FILE *out = fopen(argv[2], "wb");
    if (!out) return 3;
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&start);
    mode.dmSize = sizeof(mode);
    if (!EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &mode)) {
        fclose(out);
        return 4;
    }
    fprintf(out, "qpc_frequency,call_start,call_end,width,height,mode_hz,hresult,refresh_num,refresh_den,"
                 "compose_num,compose_den,refresh_period_qpc,vblank_qpc,refresh,dx_refresh,compose_qpc,"
                 "frame,displayed_qpc,pending_qpc,displayed,late,missed,dropped,outstanding\n");
    unsigned successes = 0;
    do {
        DWM_TIMING_INFO t = {0};
        t.cbSize = sizeof(t);
        QueryPerformanceCounter(&before);
        HRESULT hr = DwmGetCompositionTimingInfo(NULL, &t);
        QueryPerformanceCounter(&after);
        fprintf(out, "%lld,%lld,%lld,%lu,%lu,%lu,0x%08lx,%u,%u,%u,%u,%lld,%lld,%llu,%u,"
                     "%lld,%llu,%lld,%lld,%llu,%llu,%llu,%llu,%u\n",
                frequency.QuadPart, before.QuadPart, after.QuadPart,
                mode.dmPelsWidth, mode.dmPelsHeight, mode.dmDisplayFrequency, (unsigned long)hr,
                t.rateRefresh.uiNumerator, t.rateRefresh.uiDenominator,
                t.rateCompose.uiNumerator, t.rateCompose.uiDenominator,
                (long long)t.qpcRefreshPeriod, (long long)t.qpcVBlank, t.cRefresh, t.cDXRefresh,
                (long long)t.qpcCompose, t.cFrame, (long long)t.qpcFrameDisplayed,
                (long long)t.qpcFramePending, t.cFramesDisplayed, t.cFramesLate,
                t.cFramesMissed, t.cFramesDropped, t.cFramesOutstanding);
        if (SUCCEEDED(hr)) ++successes;
        Sleep(10);
    } while (after.QuadPart - start.QuadPart < frequency.QuadPart * seconds);
    return fclose(out) == 0 && successes ? 0 : 5;
}
