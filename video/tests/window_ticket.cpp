#include "../guest/triton/window_ticket.h"
#include <cstdlib>
#include <algorithm>
#include <array>
#include <cstdint>

static void require(bool ok) { if (!ok) std::abort(); }

int main() {
    // Three independent in-flight destinations. A late receipt must never
    // release another slot, even when generation values happen to coincide.
    std::array<unsigned,3> order{0,1,2};
    do {
        evq_window_stream streams[3]{};
        evq_window_ticket t[3]{};
        for (unsigned k : order) {
            t[k]=evq_window_begin(&streams[k], 100+k, k);
            require(t[k].generation == 1);
            require(!evq_window_begin(&streams[k], 100+k, k).generation);
        }
        for (unsigned k : order) {
            require(!evq_window_match(t[k], t[(k+1)%3]));
            require(!evq_window_finish(&streams[k], t[(k+1)%3], t[(k+1)%3], true));
            require(evq_window_finish(&streams[k], t[k], t[k], true));
            require(!evq_window_finish(&streams[k], t[k], t[k], true));
            auto next=evq_window_begin(&streams[k], 100+k, k);
            require(!evq_window_finish(&streams[k], t[k], t[k], true));
            require(streams[k].pending);
            require(!evq_window_finish(&streams[k], next, t[k], true));
            require(streams[k].published==1);
            auto third=evq_window_begin(&streams[k], 100+k, k);
            require(!evq_window_finish(&streams[k], third, third, false));
            auto fourth=evq_window_begin(&streams[k], 100+k, k);
            require(!evq_window_finish(&streams[k], fourth, {}, true));
            auto fifth=evq_window_begin(&streams[k], 100+k, k);
            require(evq_window_finish(&streams[k], fifth, fifth, true));
            require(streams[k].published==5);
            evq_window_stream resized{};
            auto fresh=evq_window_begin(&resized, 200+k, k);
            require(!evq_window_finish(&resized, fresh, t[k], true));
        }
    } while (std::next_permutation(order.begin(),order.end()));
    evq_window_stream s{UINT64_MAX-2,0,false,0,0};
    auto last=evq_window_begin(&s,42,0);
    require(last.generation==UINT64_MAX-1 && evq_window_finish(&s,last,last,true));
    require(!evq_window_begin(&s,42,0).generation);
    evq_window_stream empty{};
    require(!evq_window_begin(&empty,0,0).generation);
    require(!evq_window_match({},{}));
    return EXIT_SUCCESS;
}
