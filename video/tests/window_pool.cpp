#include "../guest/triton/window_pool.h"
#include <cstdlib>
static void check(bool ok){ if(!ok)std::abort(); }
int main() {
    evq_pool_table p{};
    evq_blt_key k{960,540,87},k2{960,536,87},k3{960,540,28};
    const auto n=evq_pool_bytes(k);
    check(n && evq_pool_place(&p,n)==0);
    check(evq_pool_start(&p,0,k,false,1,12,0,77));
    check(evq_pool_find(&p,k,false,1)==EVQ_POOL_NONE && !evq_pool_evict(&p,0));
    check(!evq_pool_finish(&p,0,12,0,77,true) && !evq_pool_finish(&p,0,12,1,78,true));
    check(!evq_pool_finish(&p,0,13,1,77,true) && p.entries[0].busy);
    check(evq_pool_finish(&p,0,12,1,77,true) && evq_pool_find(&p,k,false,1)==0);
    check(!evq_pool_finish(&p,0,12,1,77,true));
    check(evq_pool_find(&p,k,false,0)==EVQ_POOL_NONE && evq_pool_find(&p,k,true,1)==EVQ_POOL_NONE);
    check(evq_pool_find(&p,k2,false,1)==EVQ_POOL_NONE && evq_pool_find(&p,k3,false,1)==EVQ_POOL_NONE);
    check(!evq_pool_start(&p,0,k3,false,1,12,1,78));
    check(evq_pool_start(&p,0,k,false,1,12,1,78) && p.bytes==n);
    check(!evq_pool_finish(&p,0,12,1,77,true));
    check(evq_pool_finish(&p,0,12,2,78,false));
    check(!evq_pool_evict(&p,0) && evq_pool_find(&p,k,false,1)==EVQ_POOL_NONE);
    for(unsigned i=1;i<EVQ_POOL_SLOTS;i++){
        check(evq_pool_start(&p,i,k,false,i%3,i+12,0,89));
        if (i!=1)check(evq_pool_finish(&p,i,i+12,1,89,true));
    }
    check(evq_pool_place(&p,n)==2 && evq_pool_evict(&p,2));
    check(evq_pool_place(&p,n)==2 && p.bytes==n*(EVQ_POOL_SLOTS-1));
    check(!evq_pool_bytes({4096,4096,87}) && !evq_pool_bytes({0,16,87}));
    evq_pool_table other{};
    check(evq_pool_find(&other,k,false,1)==EVQ_POOL_NONE);
    evq_blt_key big{2048,1024,87};
    for(unsigned i=0;i<3;i++)check(evq_pool_start(&other,i,big,false,i,5+i,0,99));
    check(evq_pool_place(&other,evq_pool_bytes(big))==EVQ_POOL_NONE);
    check(!evq_pool_start(&other,4,big,false,1,55,0,99));
    check(evq_pool_finish(&other,2,7,1,99,true));
    check(evq_pool_place(&other,evq_pool_bytes(big))==2 && evq_pool_evict(&other,2));
    check(evq_pool_start(&other,2,big,false,1,55,0,99));
}
