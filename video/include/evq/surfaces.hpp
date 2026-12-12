#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <stdexcept>

namespace evq::video {

// IV42 returns each decoded picture to the guest before the next PICTURE.
// Show-existing uses the guest texture. Only the AV1 reference map survives
// on the host, so a guest texture index need not be an NVDEC surface index.
class Av1Surfaces {
public:
    static constexpr std::uint8_t invalid = 0xff;
    static constexpr unsigned count = 9;
    using References = std::array<std::uint8_t, 8>;
    struct Assignment {
        std::uint8_t current;
        References refs;
    };

    Av1Surfaces() noexcept { logical_.fill(invalid); }

    Assignment assign(std::uint8_t dst, const References& refs) {
        if (dst == invalid) throw std::invalid_argument("invalid destination");
        decltype(logical_) next;
        next.fill(invalid);
        Assignment result{invalid, refs};
        for (auto& ref : result.refs) {
            if (ref == invalid) continue;
            const auto previous = std::find(logical_.begin(), logical_.end(), ref);
            if (previous == logical_.end() || dst == ref)
                throw std::invalid_argument("missing or aliased AV1 reference");
            const auto index = previous - logical_.begin();
            next[index] = ref;
            ref = static_cast<std::uint8_t>(index);
        }
        // At most eight distinct physical slots remain referenced.
        const auto free = std::find(next.begin(), next.end(), invalid);
        result.current = static_cast<std::uint8_t>(free - next.begin());
        *free = dst;
        logical_ = next;
        return result;
    }
private:
    std::array<std::uint8_t, count> logical_;
};
} // namespace evq::video
