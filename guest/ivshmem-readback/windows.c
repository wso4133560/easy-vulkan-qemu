#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winioctl.h>
#include <setupapi.h>
#include <bcrypt.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const GUID ivshmem = {0xdf576976,0x569d,0x4672,{0x95,0xa0,0xf5,0x7e,0x4e,0xa0,0xb2,0x10}};
#define SHM_IOCTL(n) CTL_CODE(FILE_DEVICE_UNKNOWN, (n), METHOD_BUFFERED, FILE_ANY_ACCESS)
enum { bytes = 1 << 20, words = bytes / 4 };
struct mapping { uint16_t peer; uint64_t size; void *base; uint16_t vectors; };
struct request { char magic[4]; uint32_t sequence, bulk, seed; uint8_t token[16]; };
struct reply { char magic[4]; uint32_t sequence, status, seed; };
_Static_assert(sizeof(struct mapping) == 32 && sizeof(struct request) == 32 && sizeof(struct reply) == 16,
               "requires the x64 Windows driver ABI");

static void fail(const char *where, unsigned long code) {
    fprintf(stderr, "FAIL %s code=%lu\n", where, code);
    exit(1);
}

static HANDLE open_device(void) {
    HDEVINFO set = SetupDiGetClassDevsA(&ivshmem, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    SP_DEVICE_INTERFACE_DATA entry = { .cbSize = sizeof(entry) };
    if (set == INVALID_HANDLE_VALUE || !SetupDiEnumDeviceInterfaces(set, NULL, &ivshmem, 0, &entry))
        fail("IVSHMEM interface", GetLastError());
    DWORD size = 0;
    SetupDiGetDeviceInterfaceDetailA(set, &entry, NULL, 0, &size, NULL);
    SP_DEVICE_INTERFACE_DETAIL_DATA_A *detail = malloc(size);
    if (!detail || size < sizeof(*detail)) fail("interface detail size", size);
    detail->cbSize = sizeof(*detail);
    if (!SetupDiGetDeviceInterfaceDetailA(set, &entry, detail, size, NULL, NULL))
        fail("interface path", GetLastError());
    HANDLE device = CreateFileA(detail->DevicePath, GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (device == INVALID_HANDLE_VALUE) fail("open driver", GetLastError());
    free(detail);
    SetupDiDestroyDeviceInfoList(set);
    return device;
}

static void transfer(SOCKET sock, void *buffer, int size, int sending) {
    char *p = buffer;
    while (size) {
        int n = sending ? send(sock, p, size, 0) : recv(sock, p, size, 0);
        if (n <= 0) fail(sending ? "send" : "receive", n == 0 ? 0 : WSAGetLastError());
        size -= n;
        p += n;
    }
}

static uint32_t expected(uint32_t index, uint32_t seed) {
    uint32_t x = index ^ seed;
    for (uint32_t round = 0; round < 256; ++round) {
        x ^= x >> 13;
        x *= UINT32_C(0x85ebca6b);
        x = (x << 5) | (x >> 27);
        x ^= round + UINT32_C(0x9e3779b9);
    }
    return x;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    HANDLE device = open_device();
    struct mapping map = {0};
    DWORD got = 0;
    uint8_t cached = 1;
    if (!DeviceIoControl(device, SHM_IOCTL(0x802), &cached, sizeof(cached), &map, sizeof(map), &got, NULL))
        fail("map BAR", GetLastError());
    if (got != sizeof(map) || !map.base || map.size < 2u * bytes) fail("mapping shape", got);
    printf("BAR mapped size=%" PRIu64 " result_offset=%d\n", map.size, bytes);
    volatile uint32_t *shared = (volatile uint32_t *)((char *)map.base + bytes);
    uint32_t *bulk = malloc(bytes);
    if (!bulk) fail("baseline allocation", bytes);
    WSADATA wsa;
    int error = WSAStartup(MAKEWORD(2, 2), &wsa);
    if (error) fail("WSAStartup", error);
    struct sockaddr_in address = { .sin_family = AF_INET, .sin_port = htons(24686) };
    address.sin_addr.s_addr = htonl(0x0a000202); /* QEMU user-network host alias. */
    SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    DWORD timeout = 45000;
    if (sock == INVALID_SOCKET ||
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (char *)&timeout, sizeof(timeout)) ||
        setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, (char *)&timeout, sizeof(timeout)) ||
        connect(sock, (struct sockaddr *)&address, sizeof(address)))
        fail("control socket", WSAGetLastError());
    LARGE_INTEGER freq, begin, ack_time, end, scan_end;
    QueryPerformanceFrequency(&freq);
    struct request req = { .magic = {'E','V','Q','1'} };
    memcpy(req.token, map.base, sizeof(req.token));
    for (uint32_t seq = 1; seq <= 8; ++seq) {
        req.sequence = seq;
        req.bulk = seq % 4 == 2 || seq % 4 == 3;
        if (BCryptGenRandom(NULL, (PUCHAR)&req.seed, sizeof(req.seed), BCRYPT_USE_SYSTEM_PREFERRED_RNG))
            fail("random seed", seq);
        for (uint32_t i = 0; i < words; ++i) shared[i] = ~req.seed;
        MemoryBarrier();
        QueryPerformanceCounter(&begin);
        transfer(sock, &req, sizeof(req), 1);
        struct reply ack;
        transfer(sock, &ack, sizeof(ack), 0);
        if (memcmp(ack.magic, req.magic, 4) || ack.sequence != seq || ack.seed != req.seed || ack.status)
            fail("worker response", ack.status);
        QueryPerformanceCounter(&ack_time);
        if (req.bulk) transfer(sock, bulk, bytes, 0);
        QueryPerformanceCounter(&end);
        MemoryBarrier();
        const volatile uint32_t *result = req.bulk ? bulk : shared;
        uint64_t sum = 0;
        for (uint32_t i = 0; i < words; ++i) sum += result[i];
        QueryPerformanceCounter(&scan_end);
        for (uint32_t i = 0; i < words; ++i) {
            uint32_t actual = result[i];
            if (actual != expected(i, req.seed)) fail("wrong GPU result at word", i);
        }
        printf("PASS seq=%u mode=%s seed=%08x words=%d checksum=%016" PRIx64 " ready_ms=%.3f reply_to_scan_ms=%.3f\n",
               seq, req.bulk ? "tcp" : "bar", req.seed, words, sum,
               (end.QuadPart - begin.QuadPart) * 1000.0 / freq.QuadPart,
               (scan_end.QuadPart - ack_time.QuadPart) * 1000.0 / freq.QuadPart);
    }
    char done[] = "DONE";
    transfer(sock, done, 4, 1);
    closesocket(sock);
    WSACleanup();
    free(bulk);
    if (!DeviceIoControl(device, SHM_IOCTL(0x803), NULL, 0, NULL, 0, &got, NULL))
        fail("release BAR", GetLastError());
    CloseHandle(device);
    return 0;
}
