// No service, installation, admin rights or internet access required.
#include <winsock2.h>
#include <windows.h>
#include <cstdio>
#include "protocol.h"

static SOCKET port;
static DWORD lastSequence;
static ULONGLONG enabledUntil;
static HWND owner;

static bool sendBytes(const std::string &s)
{
    size_t offset = 0;
    while (offset < s.size()) {
        int n = send(port, s.data()+offset, int(s.size()-offset), 0);
        if (n <= 0) return false;
        offset += size_t(n);
    }
    return true;
}

static std::string readText()
{
    std::string s;
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT) || !OpenClipboard(owner)) return {};
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (h) {
        const auto *p = static_cast<const wchar_t *>(GlobalLock(h));
        if (p) {
            size_t count = GlobalSize(h) / sizeof(wchar_t);
            size_t n = wcsnlen(p, (count < evqclip::limit+1) ? count : evqclip::limit+1);
            if (n && n < count && n <= evqclip::limit) {
                s.resize(evqclip::limit);
                s.resize(WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, p, int(n),
                                             s.data(), int(s.size()), nullptr, nullptr));
            }
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return s;
}

static bool writeText(const std::string &s)
{
    if (s.empty()) return false;
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), int(s.size()), nullptr, 0);
    if (!n) return false;
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, (n + 1) * sizeof(wchar_t));
    if (!h) return false;
    auto *p = static_cast<wchar_t *>(GlobalLock(h));
    if (!p) { GlobalFree(h); return false; }
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), int(s.size()), p, n);
    GlobalUnlock(h);
    bool ok = false;
    if (OpenClipboard(owner)) {
        ok = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, h);
        CloseClipboard();
    }
    if (!ok) GlobalFree(h);
    else lastSequence = GetClipboardSequenceNumber();
    return ok;
}

int main()
{
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleTitleW(L"Workbench · 双向文本剪贴板");
    // A clipboard owner in this process is required by EmptyClipboard.
    owner = CreateWindowW(L"STATIC", L"Workbench Clipboard", 0, 0,0,0,0, HWND_MESSAGE,
                          nullptr, GetModuleHandleW(nullptr), nullptr);
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return 1;
    port = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = inet_addr("10.0.2.100");
    address.sin_port = htons(48621);
    if (port == INVALID_SOCKET || connect(port, reinterpret_cast<sockaddr *>(&address),
                                         sizeof(address)) == SOCKET_ERROR) {
        puts("无法连接工作台，请确认 NAT 已启动且已启用剪贴板工具盘。按回车退出。");
        getchar();
        return 1;
    }
    DWORD timeout = 2000;
    setsockopt(port, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&timeout), sizeof(timeout));
    puts("请在工作台控制台勾选「双向剪贴板」。仅同步新复制的纯文本，最多 16 KiB。");
    puts("保持本窗口运行，可最小化。关闭窗口即可停止。");
    evqclip::Lines lines;
    ULONGLONG nextHello = 0;
    bool previous = false;
    while (true) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        const auto now = GetTickCount64();
        if (now >= nextHello) {
            if (!sendBytes("EVQHELLO1\n")) break;
            nextHello = now + 1000;
        }
        char buf[4096];
        fd_set readers;
        FD_ZERO(&readers);
        FD_SET(port, &readers);
        timeval tv{0, 25000};
        int ready = select(0, &readers, nullptr, nullptr, &tv);
        if (ready < 0) break;
        int n = ready ? recv(port, buf, sizeof(buf), 0) : 0;
        if (ready && n <= 0) break;
        lines.feed({buf, size_t(n)}, [now](const std::string &line) {
            if (line == "EVQON1") {
                if (now >= enabledUntil) lastSequence = GetClipboardSequenceNumber();
                enabledUntil = now + 6000;
            } else if (line == "EVQOFF1") enabledUntil = 0;
            else if (now < enabledUntil) {
                const auto value = evqclip::unpack(line);
                if (!value.empty() && writeText(value)) sendBytes("EVQACK1\n");
            }
        });
        const bool active = now < enabledUntil;
        if (previous != active) puts(active ? "文本同步已开启。" : "文本同步已暂停。");
        previous = active;
        const auto sequence = GetClipboardSequenceNumber();
        if (active && sequence != lastSequence) {
            const auto text = readText();
            if (!text.empty()) sendBytes(evqclip::packet(text));
        }
        lastSequence = sequence;

    }
    closesocket(port);
    WSACleanup();
    return 0;
}
