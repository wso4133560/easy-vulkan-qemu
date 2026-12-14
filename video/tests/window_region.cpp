#include "../guest/triton/window_region.h"
#include <cstdlib>
#include <array>
static void check(bool ok) { if (!ok) std::abort(); }
int main() {
    evq_owner o{};
    evq_region area{};
    check(!evq_region_add(&area,-1,0,30,30,64,64));
    check(!evq_region_add(&area,0,20,30,20,64,64));
    check(!evq_region_add(&area,0,0,65,30,64,64));
    check(evq_region_add(&area,4,8,12,20,64,64));
    check(evq_region_add(&area,20,6,40,16,64,64));
    check(area.l==4 && area.t==6 && area.r==40 && area.b==20);
    check(!evq_claim(&o,0,8,area) && !evq_claim(&o,1,0,area));
    check(evq_claim(&o,111,8,area));
    check(!evq_region_conflict(&o,111,8,{40,6,45,16}));
    check(!evq_region_conflict(&o,111,8,{4,20,40,24}));
    check(evq_region_conflict(&o,111,9,{39,6,45,12}));
    check(evq_region_conflict(&o,222,8,{4,6,8,7}));
    check(!evq_region_conflict(&o,222,9,area));
    check(!evq_retire(&o,1,true) && !evq_returned(&o,2));
    check(evq_returned(&o,1) && !evq_returned(&o,1));
    check(!evq_retire(&o,1,false) && !evq_retire(&o,0,true));
    check(!evq_claim(&o,111,8,area) && evq_retire(&o,1,true));
    check(evq_claim(&o,222,8,area) && o.generation==2);
    check(!evq_returned(&o,1) && evq_returned(&o,2));
    check(!evq_retire(&o,1,true) && evq_retire(&o,2,true));
    std::array<evq_owner,EVQ_PUBLISH_SLOTS> slots{};
    for (unsigned round=0;round<1024;round++) {
        for (unsigned j=0;j<slots.size();j++) {
            auto &s=slots[j];
            check(evq_claim(&s,333,7,{j*8,0,j*8+8,8}));
            for (unsigned x=0;x<j;x++) check(!evq_region_conflict(&slots[x],333,7,s.area));
            check(evq_region_conflict(&s,333,7,{0,0,64,64}));
        }
        for (auto &s: slots) check(evq_returned(&s,round+1));
        for (auto it=slots.rbegin();it!=slots.rend();it++) check(evq_retire(&*it,round+1,true));
    }
    o.generation=0xfffffffeu;
    check(!evq_claim(&o,111,8,area));
}
