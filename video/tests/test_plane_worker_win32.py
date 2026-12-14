"""Compile the three real thread-pool functions with a controllable fake D3D allocator on Windows."""
import sys,subprocess,tempfile
from pathlib import Path
source = Path(__file__).resolve().parents[1] / 'guest' / 'triton' / 'av1_planes.h'
src = source.read_text(encoding='utf-8')
compiler = sys.argv[1] if len(sys.argv) > 1 else 'gcc'
# Exercise production synchronization with the native Windows thread pool.
# Substitute the D3D allocation boundary to suspend or fail it deterministically.
worker=src[src.index('static void CALLBACK prepare_plane_array'):src.index('void *vgpuAv1ReaderCreate')]
prefix=r'''
#define _WIN32_WINNT 0x0a00
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr,"check failed at %d\n",__LINE__); exit(2); } } while (0)
typedef struct fake { LONG released; } ID3D11Device;
typedef int ID3D11Texture2D;
typedef struct av1_reader {
    SRWLOCK prepare_lock;
    PTP_WORK prepare_work;
    ID3D11Device *prepare_device;
    BOOL prepare_enabled,prepare_submitted;
    ID3D11Texture2D *array;
} av1_reader;
static LONG allocations;
static BOOL fail;
static int resource;
static HANDLE called,allow,done;
static HRESULT plane_allocate(ID3D11Device *device, av1_reader *r,BOOL multi, ID3D11Texture2D **out,UINT first,UINT early){
    CHECK(device && !device->released && multi && !first && early==2 && !r->array);
    CHECK(InterlockedIncrement(&allocations)==1);
    SetEvent(called);
    CHECK(WaitForSingleObject(allow,5000)==WAIT_OBJECT_0);
    CHECK(!device->released);
    if (fail) return E_FAIL;
    *out=&resource;
    return S_OK;
}
static void ID3D11Device_Release(ID3D11Device *device) { CHECK(InterlockedIncrement(&device->released)==1); }
'''
test=r'''
static DWORD WINAPI create_views(void *arg) {
    for (int i=0;i<100;i++) plane_schedule(arg);
    return 0;
}
static DWORD WINAPI finish(void *arg) {
    plane_finish(arg);
    SetEvent(done);
    return 0;
}
static void CALLBACK blocker(PTP_CALLBACK_INSTANCE i,PVOID p,PTP_WORK w) {
    (void)i;(void)p;(void)w;
    SetEvent(called);
    CHECK(WaitForSingleObject(allow,5000)==WAIT_OBJECT_0);
}
static void reset(av1_reader *r,ID3D11Device *dev,TP_CALLBACK_ENVIRON *env) {
    ResetEvent(called); ResetEvent(allow); ResetEvent(done);
    allocations=0;
    dev->released=0;
    *r=(av1_reader){.prepare_device=dev,.prepare_enabled=TRUE};
    InitializeSRWLock(&r->prepare_lock);
    r->prepare_work=CreateThreadpoolWork(prepare_plane_array,r,env);
    CHECK(r->prepare_work);
}
int main(void){
    called=CreateEventW(NULL,TRUE,FALSE,NULL);
    allow=CreateEventW(NULL,TRUE,FALSE,NULL);
    done=CreateEventW(NULL,TRUE,FALSE,NULL);
    CHECK(called && allow && done);
    ID3D11Device dev;
    av1_reader r;
    reset(&r,&dev,NULL);
    plane_finish(&r);
    CHECK(!allocations && !r.array && dev.released==1);
    for(int round=0;round<64;round++){
        reset(&r,&dev,NULL);
        fail=round%2;
        HANDLE calls[8];
        for(int i=0;i<8;i++){
            calls[i]=CreateThread(NULL,0,create_views,&r,0,NULL);
            CHECK(calls[i]);
        }
        CHECK(WaitForSingleObject(called,5000)==WAIT_OBJECT_0);
        HANDLE join=CreateThread(NULL,0,finish,&r,0,NULL);
        CHECK(join);
        CHECK(WaitForMultipleObjects(8,calls,TRUE,5000)==WAIT_OBJECT_0);
        CHECK(WaitForSingleObject(done,5)==WAIT_TIMEOUT && !dev.released);
        SetEvent(allow);
        CHECK(WaitForSingleObject(join,5000)==WAIT_OBJECT_0);
        CHECK(dev.released==1 && allocations==1 && !r.prepare_device && !r.prepare_work);
        CHECK(r.array==(fail?NULL:&resource));
        plane_schedule(&r);plane_finish(&r);CHECK(dev.released==1 && allocations==1);
        for(int i=0;i<8;i++) CloseHandle(calls[i]);
        CloseHandle(join);
    }
    TP_CALLBACK_ENVIRON env;
    InitializeThreadpoolEnvironment(&env);
    PTP_POOL pool=CreateThreadpool(NULL);CHECK(pool);
    SetThreadpoolThreadMaximum(pool,1);
    CHECK(SetThreadpoolThreadMinimum(pool,1));
    SetThreadpoolCallbackPool(&env,pool);
    reset(&r,&dev,&env);
    PTP_WORK front=CreateThreadpoolWork(blocker,NULL,&env);CHECK(front);
    SubmitThreadpoolWork(front);
    CHECK(WaitForSingleObject(called,5000)==WAIT_OBJECT_0);
    plane_schedule(&r);
    plane_finish(&r);
    CHECK(dev.released==1 && !allocations && !r.array);
    SetEvent(allow);
    WaitForThreadpoolWorkCallbacks(front,FALSE);
    CloseThreadpoolWork(front);DestroyThreadpoolEnvironment(&env);CloseThreadpool(pool);
    CloseHandle(called); CloseHandle(allow); CloseHandle(done);
    puts("PASS 64 rounds x 8 threads x 100 schedules, 32 injected failures, in-flight joins, unused and pending cancellation");
    return 0;
}
'''
with tempfile.TemporaryDirectory(dir='.') as d:
    base=Path(d).resolve()
    (base/'probe.c').write_text(prefix+worker+test)
    subprocess.run([compiler,'-O2','-std=gnu11','-Wall','-Wextra','-Werror','probe.c','-o','probe.exe'],cwd=base,check=True)
    subprocess.run([base/'probe.exe'],cwd=base,check=True,timeout=35)
