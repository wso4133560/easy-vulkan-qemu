#include "evq_flow.h"
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

static void negotiate(EvqFlow& f)
{
    auto probe = evq_flow_offer(&f, true);
    CHECK(probe && !f.ready && !f.active);
    CHECK(!evq_flow_offer(&f, true));
    CHECK(evq_flow_ack(&f, 0) == EVQ_IGNORED);
    CHECK(evq_flow_ack(&f, probe + 1) == EVQ_IGNORED);
    CHECK(evq_flow_ack(&f, probe) == EVQ_INVITE);
    CHECK(evq_flow_ack(&f, probe) == EVQ_IGNORED);
    CHECK(!evq_flow_offer(&f, true) && f.ready && !f.active);
}

int main()
{
    EvqFlow a{}, b{};
    CHECK(!evq_flow_offer(&a, false));
    CHECK(!evq_flow_subscribe(&a, true, 0, 0, 800, 600));
    CHECK(!evq_flow_publish(&a) && !a.active);
    auto dropped = evq_flow_offer(&a, true);
    CHECK(!evq_flow_offer(&a, false));
    CHECK(evq_flow_ack(&a, dropped) == EVQ_IGNORED);
    negotiate(a);
    negotiate(b);
    CHECK(evq_flow_subscribe(&a, true, 0, 0, 800, 600));
    CHECK(evq_flow_subscribe(&b, true, 0, 0, 800, 600));
    CHECK(!evq_flow_full(&a));
    auto first = evq_flow_publish(&a);
    auto second = evq_flow_publish(&a);
    CHECK(first && second && first != second);
    CHECK(evq_flow_full(&a) && !evq_flow_publish(&a));
    CHECK(!evq_flow_full(&b) && !b.live);
    CHECK(!evq_flow_offer(&a, true) && evq_flow_full(&a));
    CHECK(evq_flow_subscribe(&a, true, 701, 501, 65535, 65535));
    CHECK(evq_flow_full(&a)); // a resize doesn't discard outstanding requests
    auto r = evq_flow_clip(&a, 800, 600);
    CHECK(r.x == 701 && r.y == 501 && r.w == 99 && r.h == 99);
    r = evq_flow_clip(&a, 700, 501);
    CHECK(!r.w && !r.h);
    CHECK(evq_flow_ack(&a, second) == EVQ_RELEASED);
    CHECK(evq_flow_ack(&a, second) == EVQ_IGNORED && a.live == 1);
    auto third = evq_flow_publish(&a);
    CHECK(third && evq_flow_full(&a));
    CHECK(evq_flow_ack(&a, first) == EVQ_RELEASED);
    CHECK(evq_flow_subscribe(&a, false, 0, 0, 0, 0));
    CHECK(!a.live && !a.active && a.ready);
    CHECK(evq_flow_subscribe(&a, false, 0, 0, 0, 0));
    CHECK(evq_flow_subscribe(&a, true, 0, 0, 0, 10));
    CHECK(!evq_flow_clip(&a, 800, 600).w);
    auto fourth = evq_flow_publish(&a);
    CHECK(fourth && fourth != third);
    CHECK(evq_flow_ack(&a, third) == EVQ_IGNORED && a.live == 1);
    CHECK(!evq_flow_offer(&a, false) && !a.active && !a.ready);
    CHECK(evq_flow_ack(&a, fourth) == EVQ_IGNORED);
    CHECK(a.sent == 4 && a.acked == 2 && a.peak == 2);
    // A delayed, duplicate or unexpected reply never pays for another frame.
    std::mt19937 rng(125);
    std::vector<uint64_t> pending;
    b.serial = UINT64_MAX - 1;
    for (int i = 0; i < 100000; ++i) {
        if (pending.empty() || rng() % 2) {
            auto id = evq_flow_publish(&b);
            if (pending.size() == EVQ_FLOW_LIMIT) {
                CHECK(!id);
            } else {
                CHECK(id);
                pending.push_back(id);
            }
        } else {
            unsigned index = rng() % pending.size();
            auto id = pending[index];
            CHECK(evq_flow_ack(&b, id) == EVQ_RELEASED);
            CHECK(evq_flow_ack(&b, id) == EVQ_IGNORED);
            pending.erase(pending.begin() + index);
        }
        CHECK(b.live == pending.size() && b.live <= EVQ_FLOW_LIMIT);
    }
    CHECK(b.sent == b.acked + b.live);
}
