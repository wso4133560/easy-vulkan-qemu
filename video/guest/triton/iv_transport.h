#include <setupapi.h>
#include <winioctl.h>

#include "evq/iv42.h"
#define IV_IO(function) CTL_CODE(FILE_DEVICE_UNKNOWN, (function), METHOD_BUFFERED, FILE_ANY_ACCESS)
static const GUID iv_interface = {0xdf576976,0x569d,0x4672,{0x95,0xa0,0xf5,0x7e,0x4e,0xa0,0xb2,0x10}};
struct iv_map { UINT16 peer; UINT64 size; void *base; UINT16 vectors; };
_Static_assert(sizeof(struct iv_map) == 32, "IVSHMEM x64 ABI");
static SRWLOCK iv_lock = SRWLOCK_INIT;
static HANDLE iv_handle;
static BYTE *iv_base;



/* Every PCI function has its own BAR and its own single-mapping KMD instance.
 * A process holds one successful mapping for the life of this UMD. */
static BOOL iv_try_interface(HDEVINFO devices, SP_DEVICE_INTERFACE_DATA *entry, UINT origin)
{
    DWORD length = 0;
    SetupDiGetDeviceInterfaceDetailW(devices,entry,NULL,0,&length,NULL);
    if (length < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) return FALSE;
    SP_DEVICE_INTERFACE_DETAIL_DATA_W *detail = HeapAlloc(GetProcessHeap(),0,length);
    if (!detail) return FALSE;
    detail->cbSize = sizeof(*detail);
    HANDLE device = INVALID_HANDLE_VALUE;
    if (SetupDiGetDeviceInterfaceDetailW(devices,entry,detail,length,NULL,NULL))
        device = CreateFileW(detail->DevicePath,GENERIC_READ|GENERIC_WRITE,
                             FILE_SHARE_READ|FILE_SHARE_WRITE,NULL,OPEN_EXISTING,0,NULL);
    HeapFree(GetProcessHeap(),0,detail);
    if (device == INVALID_HANDLE_VALUE) return FALSE;

    DWORD got = 0;
    UINT64 size = 0;
    BYTE cached = 1;
    struct iv_map map = {0};
    if (DeviceIoControl(device,IV_IO(0x801),NULL,0,&size,sizeof(size),&got,NULL) &&
        got == sizeof(size) && size == IV_BYTES &&
        DeviceIoControl(device,IV_IO(0x802),&cached,sizeof(cached),&map,sizeof(map),&got,NULL)) {
        struct iv42_header *h = map.base;
        if (got == sizeof(map) && h && map.size == IV_BYTES && memcmp(h->magic,IV_MAGIC,8) == 0 &&
            h->size == IV_BYTES && h->version == 42) {
            UINT i = __atomic_fetch_add(&h->maps,1,__ATOMIC_RELAXED) % 128;
            h->events[i].tick_ms = GetTickCount64();
            h->events[i].origin = origin; /* 2 = browser GPU bootstrap, 3 = decoder creation */
            __atomic_store_n(&h->events[i].pid,GetCurrentProcessId(),__ATOMIC_RELEASE);
            iv_handle = device;
            __atomic_store_n(&iv_base,(BYTE *)map.base,__ATOMIC_RELEASE);
            return TRUE;
        }
        DeviceIoControl(device,IV_IO(0x803),NULL,0,NULL,0,&got,NULL);
    }
    CloseHandle(device);
    return FALSE;
}

static void iv42_acquire(UINT origin)
{
    if (__atomic_load_n(&iv_base,__ATOMIC_ACQUIRE)) return;
    AcquireSRWLockExclusive(&iv_lock);
    if (!iv_base) {
        HDEVINFO devices = SetupDiGetClassDevsW(&iv_interface,NULL,NULL,DIGCF_PRESENT|DIGCF_DEVICEINTERFACE);
        if (devices != INVALID_HANDLE_VALUE) {
            for (DWORD i=0;;++i) {
                SP_DEVICE_INTERFACE_DATA entry = {.cbSize=sizeof(entry)};
                if (!SetupDiEnumDeviceInterfaces(devices,NULL,&iv_interface,i,&entry)) break;
                if (iv_try_interface(devices,&entry,origin)) break;
            }
            SetupDiDestroyDeviceInfoList(devices);
        }
    }
    ReleaseSRWLockExclusive(&iv_lock);
}

/* Keep the existing early transport initialization for browser GPU processes.
 * Ordinary graphics clients do not consume a video mapping. Other applications
 * acquire one on the first supported video decoder request. */
void iv42_prepare_device(void)
{
    if (backend_mode() == EVQ_VENUS && !__atomic_load_n(&trace_enabled, __ATOMIC_ACQUIRE)) return;
    const WCHAR *arg = wcsstr(GetCommandLineW(), L"--type=gpu-process");
    if (arg && (arg[18] == 0 || arg[18] == L' ' || arg[18] == L'"' || arg[18] == L'\t'))
        iv42_acquire(2);
}

void iv42_detach(void)
{
    /* File cleanup is implemented by the signed kernel driver and releases the mapping. */
    if (iv_handle) CloseHandle(iv_handle);
}

static uint32_t iv_load(uint32_t *p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
static void iv_store(uint32_t *p, uint32_t v) { __atomic_store_n(p, v, __ATOMIC_RELEASE); }
static BOOL iv_try(uint32_t *p, uint32_t was, uint32_t now)
{
    return __atomic_compare_exchange_n(p,&was,now,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE);
}

/* Reclaim only when Windows positively identifies the previous process as gone. */
static void iv_check_owner(struct iv42_ctl *c, DWORD pid)
{
    if (!pid || pid == IV_ORPHAN || pid == GetCurrentProcessId()) return;
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
    BOOL dead = process ? WaitForSingleObject(process,0) == WAIT_OBJECT_0
                        : GetLastError() == ERROR_INVALID_PARAMETER;
    if (process) CloseHandle(process);
    if (dead) iv_try(&c->owner,pid,IV_ORPHAN);
}
