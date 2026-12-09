#define _WIN32_WINNT 0x0602
#include <windows.h>
#include <dwmapi.h>
#include <stdio.h>
#include <string.h>

static const GUID displayState = {0x6fe69556,0x704a,0x47a0,{0x8f,0x24,0xc2,0x8d,0x93,0x6f,0xda,0x47}};
static int state = -1;

static LRESULT CALLBACK proc(HWND w, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_POWERBROADCAST && wp == PBT_POWERSETTINGCHANGE) {
        const POWERBROADCAST_SETTING *p = (const POWERBROADCAST_SETTING *)lp;
        if (!memcmp(&p->PowerSetting, &displayState, sizeof(GUID)) && p->DataLength == sizeof(DWORD)) {
            DWORD value;
            memcpy(&value, p->Data, sizeof(value));
            state = (int)value;
            printf("[INFO] console display state %u\n", (unsigned)value);
        }
    }
    return DefWindowProc(w, msg, wp, lp);
}

static void pump(DWORD ms)
{
    DWORD start = GetTickCount();
    while (GetTickCount() - start < ms) {
        MSG msg;
        while (PeekMessage(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }
        Sleep(10);
    }
}

int main(int argc, char **argv)
{
    HINSTANCE app = GetModuleHandle(NULL);
    WNDCLASS wc = {0};
    wc.lpfnWndProc = proc;
    wc.hInstance = app;
    wc.lpszClassName = TEXT("Vgpu3dDesktopProbe");
    if (!RegisterClass(&wc)) return 1;
    HWND w = CreateWindowEx(WS_EX_TOPMOST, wc.lpszClassName, TEXT("vgpu3d DWM test"),
                            WS_POPUP | WS_VISIBLE, 32, 32, 160, 120, NULL, NULL, app, NULL);
    if (!w) return 1;
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc > 1 && strcmp(argv[1], "wake") == 0) {
        HPOWERNOTIFY reg = RegisterPowerSettingNotification(w, &displayState, DEVICE_NOTIFY_WINDOW_HANDLE);
        if (!reg) return 1;
        pump(500);
        PostMessage(w, WM_SYSCOMMAND, SC_MONITORPOWER, 2);
        pump(3500);
        int off = state == 0;
        PostMessage(w, WM_SYSCOMMAND, SC_MONITORPOWER, (LPARAM)-1);
        INPUT in = {0};
        in.type = INPUT_MOUSE;
        in.mi.dx = 1;
        in.mi.dwFlags = MOUSEEVENTF_MOVE;
        SendInput(1, &in, sizeof(in));
        pump(3500);
        int on = state == 1;
        UnregisterPowerSettingNotification(reg);
        printf("[%s] observed display off=%d and on=%d\n", off && on ? "PASS" : "FAIL", off, on);
        if (!off || !on) return 1;
    }
    BOOL enabled = FALSE;
    if (FAILED(DwmIsCompositionEnabled(&enabled)) || !enabled) return 1;
    DWM_TIMING_INFO first = {0}, last = {0};
    first.cbSize = sizeof(first);
    last.cbSize = sizeof(last);
    if (FAILED(DwmGetCompositionTimingInfo(NULL, &first))) return 1;
    HDC dc = GetDC(w);
    const COLORREF colors[] = {RGB(21,173,91), RGB(230,40,128)};
    RECT area;
    GetClientRect(w, &area);
    int matches = 0;
    for (int i = 0; i < 12; ++i) {
        COLORREF expected = colors[i % 2];
        HBRUSH brush = CreateSolidBrush(expected);
        FillRect(dc, &area, brush);
        DeleteObject(brush);
        GdiFlush();
        if (FAILED(DwmFlush())) return 1;
        pump(100);
        HDC screen = GetDC(NULL);
        COLORREF actual = GetPixel(screen, 64, 64);
        ReleaseDC(NULL, screen);
        if (actual == expected) ++matches;
    }
    ReleaseDC(w, dc);
    if (FAILED(DwmGetCompositionTimingInfo(NULL, &last))) return 1;
    int ok = matches == 12 && last.cFrame > first.cFrame;
    printf("[%s] DWM composition %d/12 desktop pixels, frames %llu -> %llu\n",
           ok ? "PASS" : "FAIL", matches, (unsigned long long)first.cFrame, (unsigned long long)last.cFrame);
    DestroyWindow(w);
    return ok ? 0 : 1;
}
