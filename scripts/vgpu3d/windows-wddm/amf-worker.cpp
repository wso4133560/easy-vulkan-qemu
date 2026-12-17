// Private recorder process. stdin lifetime controls recording, stdout carries
// Annex B packets only. The UI never waits for AMF or for a free encoder slot.
#include "media.cpp"

static bool record(Capture &c, const std::wstring &name)
{
    if (!start(c,nullptr,{})) return false;
    D3D11_TEXTURE2D_DESC desc{};
    c.surface[0]->GetDesc(&desc);
    desc.MiscFlags=D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
    ComPtr<ID3D11Texture2D> inbox;
    ComPtr<IDXGIKeyedMutex> lock;
    ComPtr<IDXGIResource1> resource;
    OK(c.dev->CreateTexture2D(&desc,nullptr,&inbox));
    OK(inbox.As(&lock));
    OK(inbox.As(&resource));
    OK(resource->CreateSharedHandle(nullptr,DXGI_SHARED_RESOURCE_READ|DXGI_SHARED_RESOURCE_WRITE,
                                   name.c_str(),&c.texture));
    const auto deadline=GetTickCount64()+5000;
    ULONGLONG origin=0;
    unsigned updates=0;
    while (PeekNamedPipe(GetStdHandle(STD_INPUT_HANDLE),nullptr,0,nullptr,nullptr,nullptr)) {
        const auto now=GetTickCount64();
        if (origin && now<origin+c.frames*1000ULL/c.fps) {
            Sleep(2);
            continue;
        }
        const HRESULT hr=lock->AcquireSync(1,0);
        if (hr==S_OK) {
            c.dc->CopyResource(c.surface[0].Get(),inbox.Get());
            c.dc->Flush();
            OK(lock->ReleaseSync(0));
            ++updates;
        } else if (hr!=WAIT_TIMEOUT) return false;
        if (!updates) {
            if (now>=deadline) {
                fprintf(stderr,"No compatible D3D11 texture received\n");
                return false;
            }
            Sleep(2);
            continue;
        }
        if (!origin) origin=now;
        if (!media_frame(0)) return false;
    }
    fprintf(stderr,"AMF DX11 %ux%u updates=%u packets=%u\n",c.width,c.height,updates,c.frames);
    return c.frames>0;
}

int main(int argc, char **argv)
{
    if (argc!=4 || strlen(argv[1])!=32 || strspn(argv[1],"0123456789abcdef")!=32) return 2;
    const std::string key(argv[1]);
    Capture capture;
    cap=&capture;
    capture.width=strtoul(argv[2],nullptr,10);
    capture.height=strtoul(argv[3],nullptr,10);
    if (capture.width<256 || capture.height<256 || capture.width>3840 || capture.height>2160 ||
        (capture.width|capture.height)&1 || _setmode(_fileno(stdout),_O_BINARY)==-1) return 2;
    return record(capture,L"Local\\EVQRecord-"+std::wstring(key.begin(),key.end())) ? 0 : 1;
}
