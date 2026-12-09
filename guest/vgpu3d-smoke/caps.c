#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_2.h>
#include <stdio.h>
#include <string.h>

static int cl_version(void)
{
    HMODULE cl = LoadLibraryA("OpenCL.dll");
    if (!cl) return 1;
    typedef int (WINAPI *Platforms)(UINT, void **, UINT *);
    typedef int (WINAPI *Devices)(void *, unsigned long long, UINT, void **, UINT *);
    typedef int (WINAPI *Info)(void *, UINT, SIZE_T, void *, SIZE_T *);
    Platforms platforms = (Platforms)GetProcAddress(cl, "clGetPlatformIDs");
    Devices devices = (Devices)GetProcAddress(cl, "clGetDeviceIDs");
    Info info = (Info)GetProcAddress(cl, "clGetDeviceInfo");
    void *platform[16], *gpu = NULL;
    UINT count = 0;
    if (!platforms || !devices || !info || platforms(16, platform, &count)) return 1;
    for (UINT i=0; i<count && i<16; ++i) {
        if (devices(platform[i], 1ULL << 2, 1, &gpu, NULL) == 0) break;
        gpu = NULL;
    }
    char name[512] = {0}, version[512] = {0};
    if (!gpu || info(gpu, 0x102b, sizeof(name), name, NULL)
             || info(gpu, 0x102f, sizeof(version), version, NULL)) return 1;
    printf("device: %s\nCL_DEVICE_VERSION=%s\n", name, version);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc>1 && !strcmp(argv[1],"cl")) return cl_version();
    IDXGIFactory1 *factory = NULL;
    IDXGIAdapter1 *adapter = NULL;
    DXGI_ADAPTER_DESC1 desc;
    ID3D12Device *device = NULL;
    if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&factory)) ||
        FAILED(IDXGIFactory1_EnumAdapters1(factory, 0, &adapter)) ||
        FAILED(IDXGIAdapter1_GetDesc1(adapter, &desc)) ||
        (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) ||
        FAILED(D3D12CreateDevice((IUnknown *)adapter, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&device)))
        return 1;
    printf("adapter: %ls (vendor 0x%04x device 0x%04x)\n",desc.Description,desc.VendorId,desc.DeviceId);
    D3D_FEATURE_LEVEL requested[] = {(D3D_FEATURE_LEVEL)0xc200, D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    D3D12_FEATURE_DATA_FEATURE_LEVELS fl = {5, requested, D3D_FEATURE_LEVEL_11_0};
    if (FAILED(ID3D12Device_CheckFeatureSupport(device, D3D12_FEATURE_FEATURE_LEVELS, &fl, sizeof(fl)))) return 1;
    /* D3D12_FEATURE_SHADER_MODEL and D3D12_FEATURE_D3D12_OPTIONS5 have stable ABI values.
       Their payloads are one enum and {BOOL, enum, enum}. Support older MinGW headers. */
    UINT model = 0;
    for (UINT requestedModel = 0x69; requestedModel >= 0x60; --requestedModel) {
        UINT candidate = requestedModel;
        if (SUCCEEDED(ID3D12Device_CheckFeatureSupport(device, (D3D12_FEATURE)7, &candidate, sizeof(candidate)))) {
            model = candidate;
            break;
        }
    }
    struct { BOOL srvOnly; UINT renderPassesTier; UINT raytracingTier; } opts = {0};
    if (model < 0x60 || FAILED(ID3D12Device_CheckFeatureSupport(device, (D3D12_FEATURE)27, &opts, sizeof(opts)))) return 1;
    printf("featureLevel=0x%x shaderModel=0x%x raytracingTier=0x%x\n", fl.MaxSupportedFeatureLevel, model, opts.raytracingTier);
    ID3D12Device_Release(device);
    IDXGIAdapter1_Release(adapter);
    IDXGIFactory1_Release(factory);
    return 0;
}
