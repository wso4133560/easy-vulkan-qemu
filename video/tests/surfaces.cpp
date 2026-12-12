#include "evq/surfaces.hpp"
#include <algorithm>
#include <array>
#include <iostream>
#include <random>
#include <stdexcept>

using namespace evq::video;
#define CHECK(x) do { if (!(x)) throw std::runtime_error(#x); } while (false)

template<class Fn> void rejected(Fn f) {
    try { f(); } catch (const std::invalid_argument&) { return; }
    throw std::runtime_error("invalid reference accepted");
}

int main() try {
    Av1Surfaces table;
    Av1Surfaces::References refs;
    refs.fill(255);
    auto key = table.assign(210, refs);
    CHECK(key.current < 9 && key.refs == refs);
    refs.fill(210);
    auto inter = table.assign(9, refs);
    CHECK(inter.current != key.current);
    CHECK(std::all_of(inter.refs.begin(), inter.refs.end(),
                      [&](auto value) { return value == key.current; }));
    auto invalid = refs;
    invalid[2] = 13;
    rejected([&]{ table.assign(9, invalid); });
    rejected([&]{ table.assign(210, refs); });
    rejected([&]{ table.assign(255, refs); });
    refs[1] = 9;
    auto next = table.assign(151, refs);
    CHECK(next.refs[0] == key.current && next.refs[1] == inter.current);
    refs.fill(151);
    table.assign(0, refs);
    refs.fill(9);
    rejected([&]{ table.assign(1, refs); }); // retired, even though physical space exists
    Av1Surfaces fresh;
    refs.fill(151);
    rejected([&]{ fresh.assign(2, refs); });

    // Rotate more logical DXVA textures than physical NVDEC surfaces. Every
    // referenced surface must still contain the exact earlier picture.
    std::mt19937 rng(6507);
    std::array<int,9> gpu{};
    std::array<int,255> expected{};
    refs.fill(255);
    for (int i=1; i<=10000; ++i) {
        uint8_t dst;
        do { dst = static_cast<uint8_t>(rng()%255); }
        while (std::find(refs.begin(), refs.end(), dst) != refs.end());
        const auto map = fresh.assign(dst, refs);
        CHECK(map.current < 9);
        for (size_t j=0; j<refs.size(); ++j) {
            if (refs[j] == 255) { CHECK(map.refs[j] == 255); continue; }
            CHECK(map.refs[j] < 9 && map.refs[j] != map.current);
            CHECK(gpu.at(map.refs[j]) == expected.at(refs[j]));
        }
        gpu.at(map.current) = expected.at(dst) = i;
        refs[i % 8] = dst;
        std::shuffle(refs.begin(), refs.end(), rng);
    }
    std::cout << "PASS eight live AV1 references plus one write, 10000 rotations\n";
} catch (const std::exception& e) {
    std::cerr << "FAIL " << e.what() << '\n';
    return 1;
}
