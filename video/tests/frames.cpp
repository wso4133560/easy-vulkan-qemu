// Incorrect stride, overflow, aliasing or publication after a failed transfer must fail.
#include "evq/frame.hpp"
#include "evq/page_budget.hpp"
#include "evq/decode_limits.hpp"
#include <future>
#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>

using namespace evq::video;
#define CHECK(x) do { if (!(x)) throw std::runtime_error(#x); } while (false)

static void hardware_limits() {
    const DecodeLimits caps{128,128,8192,8192,8160};
    CHECK(caps.permits(1280, 720));
    CHECK(caps.permits(1920, 1080) && caps.permits(1920, 1088));
    CHECK(!caps.permits(1920, 1090) && !caps.permits(1922, 1080));
    CHECK(!caps.permits(126, 720) && !caps.permits(1280, 126));
    CHECK(!caps.permits(8194, 128) && !caps.permits(128, 8194));
    CHECK(!caps.permits(0, 0) && !DecodeLimits{}.permits(1280, 720));
    const DecodeLimits huge{1, 1, UINT32_MAX, UINT32_MAX, UINT32_MAX};
    CHECK(!huge.permits(UINT32_MAX, UINT32_MAX));
}

static void formats() {
    auto hd = layout(PixelFormat::nv12, 1280, 720);
    CHECK(hd && hd->bytes == 1382400 && hd->uv_offset == 921600);
    auto full = layout(PixelFormat::nv12, 1920, 1080, 2048);
    CHECK(full && full->row_bytes == 1920 && full->pitch == 2048);
    CHECK(full->uv_offset == 2211840 && full->rows == 1620 && full->bytes == 3317760);
    auto ten = layout(PixelFormat::p010, 3840, 2160);
    CHECK(ten && ten->row_bytes == 7680 && ten->uv_offset == 16588800 && ten->bytes == 24883200);
    auto rgb = layout(PixelFormat::bgra8, 31, 17);
    CHECK(rgb && rgb->rows == 17 && rgb->bytes == 2108 && rgb->uv_offset == 0);
    CHECK(!layout(PixelFormat::nv12, 641, 360));
    CHECK(!layout(PixelFormat::p010, 640, 361));
    CHECK(!layout(PixelFormat::nv12, 0, 0));
    CHECK(!layout(PixelFormat::nv12, 1280, 720, 1279));
    CHECK(!layout(PixelFormat::p010, 16, 8, 33));
    CHECK(!layout(PixelFormat::nv12, 2, 2, std::numeric_limits<size_t>::max()));
    CHECK(!layout(static_cast<PixelFormat>(99), 16, 16));
    CHECK(!layout(PixelFormat::bgra8, 0xffffffffu, 0xffffffffu));
}

static void publish(OutputMode mode) {
    const auto frame = layout(PixelFormat::nv12, 4, 2).value();
    std::array<uint8_t, 16> a{}, b{};
    FrameWriter writer(mode);
    bool attempted = false;
    auto fill = [&](uint8_t* target, const FrameLayout& v) {
        attempted = true;
        CHECK((target == &a[2]) == (mode == OutputMode::direct));
        CHECK(v.bytes == 12);
        std::fill_n(target, v.bytes, 37);
    };
    bool rejected = false;
    try { writer.write(frame, {&a[2], 11}, fill); }
    catch (const std::invalid_argument&) { rejected = true; }
    CHECK(rejected && !attempted);
    rejected = false;
    try { writer.write(frame, {nullptr, 12}, fill); }
    catch (const std::invalid_argument&) { rejected = true; }
    CHECK(rejected && !attempted);
    auto malformed = frame;
    malformed.bytes = 1;
    rejected = false;
    try { writer.write(malformed, {&a[2], 12}, fill); }
    catch (const std::invalid_argument&) { rejected = true; }
    CHECK(rejected && !attempted);
    CHECK(writer.write(frame, {&a[2], 12}, fill) == 12 && attempted);
    CHECK(a[1] == 0 && a[14] == 0 && a[2] == 37 && a[13] == 37);
    const auto untouched = a;
    // A warmed instance must not remember the previous destination or slot.
    CHECK(writer.write(frame, {&b[2], 12}, [](uint8_t* dst, const FrameLayout& v) {
        std::fill_n(dst, v.bytes, 42);
    }) == 12);
    CHECK(a == untouched && b[2] == 42 && b[14] == 0);
    CHECK(mode == OutputMode::direct ? writer.staging_capacity() == 0 : writer.staging_capacity() >= 12);
    bool done = false;
    try {
        writer.write(frame, {&b[2], 12}, [](uint8_t*, const FrameLayout&) {
            throw std::runtime_error("transfer failed");
        });
        done = true;
    } catch (const std::runtime_error&) {}
    CHECK(!done);
}
static void page_budget() {
    // Charge whole OS pages. Each registration covers only its own output.
    alignas(4096) std::array<uint8_t, 16384> slot{};
    PageBudget limit(12288, 4096);
    const HostView dst{slot.data(), slot.size()};
    CHECK(!limit.take({dst.data + 1, 8000}, 10));
    CHECK(!limit.take({nullptr, 8000}, 10));
    CHECK(!limit.take({dst.data, 4095}, 1024));
    CHECK(!limit.take(dst, 0) && !limit.take(dst, 12289));
    CHECK(!limit.take({dst.data, SIZE_MAX}, SIZE_MAX));
    {
        auto first = limit.take(dst, 4300);
        CHECK(first && first->bytes() == 8192);
        auto held = std::move(*first);
        first.reset();
        CHECK(held.bytes() == 8192);
        std::vector<std::future<std::optional<PageBudget::Charge>>> calls;
        for (unsigned i = 0; i < 8; ++i) {
            calls.emplace_back(std::async(std::launch::async, [&] {
                return limit.take({dst.data + 8192, 4096}, 1000);
            }));
        }
        for (auto& c : calls) c.wait();
        CHECK(!limit.take(dst, 1));
        int n = 0;
        for (auto& c : calls) if (c.get()) ++n;
        CHECK(n == 1 && limit.take(dst, 1));
    }
    CHECK(limit.take(dst, 12288));
    CHECK(!PageBudget(0, 4096).take(dst, 1));
    auto pending = limit.take(dst, 1);
    CHECK(pending);
    pending->forfeit();
    pending.reset();
    CHECK(!limit.take(dst, 12288) && limit.take(dst, 8192));
}

int main() try {
    hardware_limits();
    page_budget();
    formats();
    publish(OutputMode::staged);
    publish(OutputMode::direct);
    std::cout << "PASS layout, capacity, publication and per-call ownership\n";
} catch (const std::exception& e) {
    std::cerr << "FAIL: " << e.what() << '\n';
    return 1;
}
