// A frame written into one lease must never become a reference in another.
// Use a small CPU surface so the lifecycle tests need no GPU or driver.
#include "evq/decoder_pool.hpp"
#include "evq/context_source.hpp"
#include <chrono>
#include <atomic>
#include <iostream>
#include <stdexcept>
#include <future>
#include <thread>
#include <vector>

using namespace evq::video;
using namespace std::chrono_literals;
#define CHECK(x) do { if (!(x)) throw std::runtime_error(#x); } while (false)
struct Shape {
    int w, h;
    bool operator==(Shape b) const { return w == b.w && h == b.h; }
};
struct CpuSurface {
    Shape shape{};
    std::vector<unsigned char> bytes;
    void prepare(Shape next) {
        if (next.w <= 0 || next.h <= 0) throw std::invalid_argument("bad shape");
        shape = next;
        bytes.assign(next.w * next.h, 0);
    }
    void clear() { shape = {}; bytes.clear(); }
};
using Pool = DecoderPool<Shape, CpuSurface>;
constexpr Shape a{8,4}, b{4,8};
template<class Predicate>
static void eventually(Predicate f) {
    const auto until = std::chrono::steady_clock::now() + 3s;
    while (!f()) {
        if (std::chrono::steady_clock::now() >= until)
            throw std::runtime_error("lifecycle timeout");
        std::this_thread::sleep_for(1ms);
    }
}
static void unique_history() {
    Pool pool({2000ms,3000ms,1000ms,0ms});
    pool.open(a);
    pool.open(a);
    CHECK(pool.state().prepared && pool.state().creations == 1);
    {
        auto first = pool.acquire(a);
        CHECK(first.prepared() && first->shape == a);
        first->bytes.at(13) = 71;
        pool.open(a);
        auto second = pool.acquire(a);
        CHECK(second->bytes.at(13) == 0 && first->bytes.at(13) == 71);
        second->bytes.at(13) = 85;
        CHECK(pool.state().active == 2);
    }
    eventually([&]{ return pool.state().retired == 2; });
    CHECK(pool.state().idle && !pool.state().prepared);
    pool.open(a);
    auto next = pool.acquire(a);
    CHECK(next->bytes.at(13) == 0);
}
static void switch_format() {
    Pool pool({1s,2s,500ms,0ms});
    pool.open(a);
    pool.open(b);
    auto other = pool.acquire(b);
    CHECK(other->shape == b && other->bytes.size()==32);
    auto recovered = pool.acquire(a);
    CHECK(recovered->shape == a);
    recovered.discard();
    bool rejected = false;
    try { pool.open({-1,31}); } catch (const std::invalid_argument&) { rejected = true; }
    CHECK(rejected);
    pool.open(a);
    auto ok = pool.acquire(a);
    CHECK(ok->shape == a && ok->bytes[0]==0);
}
static void budgets() {
    // A mapping alone should not retain a full decoder. A subsequent
    // mapping must not shorten an already-earned post-play grace period.
    Pool pool({120ms,600ms,45ms,0ms});
    pool.hint();
    eventually([&]{return pool.state().idle;});
    CHECK(!pool.state().prepared);
    pool.open(b);
    CHECK(pool.state().prepared);
    eventually([&]{return !pool.state().prepared;});
    eventually([&]{return !pool.state().idle;});
    pool.open(b);
    {
        auto stream = pool.acquire(b);
        CHECK(stream->shape==b);
    }
    eventually([&]{return pool.state().retired==1;});
    pool.hint();
    std::this_thread::sleep_for(225ms);
    CHECK(pool.state().idle);
    eventually([&]{return !pool.state().idle;});
}
static void coalesced_open() {
    Pool pool({5s,5s,2s,4s});
    pool.hint();
    std::vector<std::future<void>> requests;
    for (int i=0;i<12;i++) {
        requests.emplace_back(std::async(std::launch::async,[&]{ pool.open(a); }));
    }
    for (auto& req : requests) {
        CHECK(req.wait_for(1s)==std::future_status::ready);
        req.get();
    }
    CHECK(pool.state().creations==1);
    auto lease=pool.acquire(a);
    CHECK(lease.prepared() && lease->shape==a);
}
static void no_preflight_leak() {
    Pool pool({1s,2s,500ms,0ms});
    pool.preflight(b);
    CHECK(!pool.state().idle && !pool.state().prepared);
    pool.open(b);
    eventually([&]{return pool.state().prepared;});
    CHECK(pool.acquire(b)->shape==b);
}
struct ObservedSurface : CpuSurface {
    static inline std::atomic<bool> reject{false};
    static inline std::atomic<unsigned> failures{0};
    static inline std::thread::id direct;
    static inline std::atomic<unsigned> on_caller{0};
    void prepare(Shape key) {
        if (std::this_thread::get_id() == direct) ++on_caller;
        if (reject.load()) { ++failures; throw std::runtime_error("allocation denied"); }
        CpuSurface::prepare(key);
    }
};
static void approvals() {
    ObservedSurface::direct = std::this_thread::get_id();
    DecoderPool<Shape, ObservedSurface> pool({2s,3s,1s,0ms});
    pool.preflight(a);
    pool.preflight(b);
    CHECK(ObservedSurface::on_caller == 2 && !pool.state().idle);
    pool.open(a);
    eventually([&]{return pool.state().prepared;});
    CHECK(ObservedSurface::on_caller == 2); // changing size did not lose a successful check
    ObservedSurface::reject = true;
    pool.open(b);
    eventually([&]{return pool.state().errors == 1;});
    bool rejected = false;
    try { pool.open(b); } catch (const std::runtime_error&) { rejected = true; }
    CHECK(rejected && ObservedSurface::failures == 2 && pool.state().active == 0);
    ObservedSurface::reject = false;
    pool.open(b);
    CHECK(pool.acquire(b)->shape == b);
}
static void capability_probe() {
    using Streams = DecoderPool<Shape, ObservedSurface>;
    ObservedSurface::direct = std::this_thread::get_id();
    ObservedSurface::on_caller = 0;
    ObservedSurface::reject = false;
    Streams streams({2s,3s,1s,0ms}, [] { return std::make_unique<ObservedSurface>(); },
                    [](const ObservedSurface&, const Shape& shape) noexcept {
                        return shape.w == 8 && shape.h > 0 && shape.h <= 32;
                    });
    // Without an idle device, OPEN must still validate a new shape in-line.
    CHECK(streams.open(b) == Admission::created);
    CHECK(ObservedSurface::on_caller == 1);
    CHECK(streams.open(a) == Admission::hardware);
    streams.open(a);
    eventually([&] { return streams.state().creations == 2 && streams.state().prepared; });
    CHECK(ObservedSurface::on_caller == 1);
    CHECK(streams.open(a) == Admission::known);
    {
        auto result = streams.acquire(a);
        CHECK(result.prepared() && result->shape == a);
    }
    eventually([&] {return streams.state().retired == 1;});
    // Width alone is insufficient. An unadvertised size cannot get fast approval.
    CHECK(streams.open({8, 34}) == Admission::created);
    CHECK(ObservedSurface::on_caller == 2);
    ObservedSurface::reject = true;
    streams.open({8, 18});
    eventually([&] {return streams.state().errors == 1;});
    // A new idle device can report the same hardware support, but after
    // an actual failure this shape requires a successful, explicit retry.
    streams.hint();
    eventually([&] {return streams.state().idle;});
    bool failed = false;
    try { streams.open({8, 18}); } catch (const std::runtime_error&) { failed = true; }
    CHECK(failed && ObservedSurface::on_caller == 3);
    ObservedSurface::reject = false;
    streams.open({8, 18});
    CHECK(ObservedSurface::on_caller == 4);
}

struct BoundSurface : CpuSurface {
    const std::shared_ptr<unsigned> context;
    explicit BoundSurface(std::shared_ptr<unsigned> ctx) : context(std::move(ctx)) {}
};

static void share_only_context() {
    using Sessions = DecoderPool<Shape, BoundSurface>;
    std::atomic<unsigned> count{0};
    auto create = [&] { return std::make_shared<unsigned>(++count); };
    auto source = context_source<unsigned>(true, create);
    auto independent = context_source<unsigned>(true, create);
    auto separate = context_source<unsigned>(false, create);
    CHECK(separate() != separate());
    count = 0;
    std::weak_ptr<unsigned> observed;
    {
        // A burst of leases may share the device handle, but not frame contents.
        std::vector<std::future<std::shared_ptr<unsigned>>> jobs;
        for (unsigned i = 0; i < 12; ++i) jobs.push_back(std::async(std::launch::async, source));
        const auto handle = jobs.front().get();
        for (std::size_t i = 1; i < jobs.size(); ++i) CHECK(jobs[i].get() == handle);
        CHECK(count == 1 && independent() != handle);
        observed = handle;
    }
    CHECK(observed.expired());
    {
        Sessions pool({150ms, 300ms, 70ms, 0ms},
                      [source] { return std::make_unique<BoundSurface>(source()); });
        pool.preflight(a);
        CHECK(count == 3);
        pool.hint();
        eventually([&] {return pool.state().idle;});
        CHECK(count == 4);
        {
            auto one = pool.acquire(a);
            observed = one->context;
            one->bytes[0] = 71;
            auto two = pool.acquire(b);
            CHECK(one->context == two->context && two->bytes[0] == 0);
            two.discard();
            CHECK(one->bytes[0] == 71 && count == 4);
        }
        eventually([&] {return pool.state().retired == 2;});
        eventually([&] {return observed.expired();});
        auto again = pool.acquire(b);
        CHECK(*again->context == 5 && again->bytes[0] == 0);
    }
    auto again = source();
    CHECK(*again == 6);
    // A transient creation failure must not poison subsequent allocations.
    int attempts = 0;
    auto retry = context_source<unsigned>(true, [&] {
        if (!attempts++) throw std::runtime_error("temporary failure");
        return std::make_shared<unsigned>(42);
    });
    bool rejected = false;
    try { (void)retry(); } catch (const std::runtime_error&) { rejected = true; }
    CHECK(rejected && *retry() == 42);
    Sessions broken({1s, 2s, 500ms, 0ms}, [] { return std::unique_ptr<BoundSurface>(); });
    rejected = false;
    try { broken.open(a); } catch (const std::runtime_error&) { rejected = true; }
    CHECK(rejected && broken.state().active == 0 && broken.state().errors == 1);
}

int main() try {
    share_only_context();
    approvals();
    capability_probe();
    unique_history();
    switch_format();
    budgets();
    coalesced_open();
    no_preflight_leak();
    std::cout << "PASS independent leases, exact matching, expiry, demand wake, coalescing\n";
} catch (const std::exception& e) {
    std::cerr << "FAIL: " << e.what() << '\n';
    return 1;
}
