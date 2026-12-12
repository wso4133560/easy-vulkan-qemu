#pragma once
#include <cstdint>

namespace evq::video {

// Bounds for a specific codec, bit depth, chroma and output format.
// Hardware reports the area limit in 16x16 macroblocks, including partial ones.
struct DecodeLimits {
    std::uint32_t min_width, min_height, max_width, max_height, max_blocks;

    bool permits(std::uint32_t width, std::uint32_t height) const noexcept {
        const auto blocks = [](std::uint64_t n) { return (n + 15) / 16; };
        return width && height && width >= min_width && height >= min_height &&
               width <= max_width && height <= max_height &&
               blocks(width) * blocks(height) <= max_blocks;
    }
};

} // namespace evq::video
