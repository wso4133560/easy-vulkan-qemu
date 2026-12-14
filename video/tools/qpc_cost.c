#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
static int cmp(const void *a, const void *b) {
  LONGLONG x=*(const LONGLONG*)a,y=*(const LONGLONG*)b;
  return (x>y)-(x<y);
}
int main(void){
  static LONGLONG t[10001];
  LARGE_INTEGER f,z;
  QueryPerformanceFrequency(&f);
  for(int i=0;i<=10000;i++){QueryPerformanceCounter(&z);t[i]=z.QuadPart;}
  for(int i=0;i<10000;i++)t[i]=t[i+1]-t[i];
  qsort(t,10000,sizeof(*t),cmp);
  printf("EVQ_CLOCK freq=%lld p50_ns=%.1f p95_ns=%.1f\n",f.QuadPart,1e9*t[5000]/f.QuadPart,1e9*t[9500]/f.QuadPart);
}
