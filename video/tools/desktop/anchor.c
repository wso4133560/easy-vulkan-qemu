#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
int main(int argc,char**argv) {
    LARGE_INTEGER q,f;
    if(argc!=2) return 1;
    QueryPerformanceFrequency(&f);
    FILE *out=fopen("COM1","wb");
    if(!out) return 2;
    QueryPerformanceCounter(&q);
    long long t=q.QuadPart/f.QuadPart*1000000+q.QuadPart%f.QuadPart*1000000/f.QuadPart;
    fprintf(out,"EVQ_SYNC %s %lld\r\n",argv[1],t);
    return fclose(out);
}
