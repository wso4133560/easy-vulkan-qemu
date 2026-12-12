#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace evq::video {

enum class PixelFormat { nv12, p010, bgra8 };

// Contiguous planes. Pitch is in bytes. The chroma plane starts after
// height rows, including any end-of-row padding in the luma plane.
struct FrameLayout {
    PixelFormat format;
    uint32_t width, height;
    size_t row_bytes, pitch, rows, uv_offset, bytes;
};

inline std::optional<FrameLayout> layout(PixelFormat format, uint32_t width,
                                         uint32_t height, size_t pitch = 0) {
    constexpr auto limit = std::numeric_limits<size_t>::max();
    if (!width || !height) return std::nullopt;
    size_t component;
    switch (format) {
        case PixelFormat::nv12: component = 1; break;
        case PixelFormat::p010: component = 2; break;
        case PixelFormat::bgra8: component = 4; break;
        default: return std::nullopt;
    }
    const bool planar = format != PixelFormat::bgra8;
    if (planar && ((width | height) & 1u)) return std::nullopt;
    if (width > limit / component) return std::nullopt;
    const size_t row = size_t(width) * component;
    if (!pitch) pitch = row;
    if (pitch < row || pitch % component) return std::nullopt;
    const size_t chroma = planar ? height / 2 : 0;
    if (height > limit - chroma) return std::nullopt;
    const size_t rows = height + chroma;
    if (pitch > limit / rows) return std::nullopt;
    return FrameLayout{format, width, height, row, pitch, rows,
                       planar ? pitch * height : 0, pitch * rows};
}

struct HostView {
    uint8_t* data;
    size_t capacity;
};
enum class OutputMode { staged, direct };

// Per-decoder staging, but a destination is always supplied by the current
// request. A prebuilt decoder can be checked out on any compatible IV42 slot.
// Copy must complete synchronously and throw on failure. Only the transport
// publishes completion, and only after a successful return.
class FrameWriter {
public:
    explicit FrameWriter(OutputMode mode) : mode_(mode) {}
    size_t staging_capacity() const noexcept { return staging_.capacity(); }

    template<typename Copy>
    size_t write(const FrameLayout& frame, HostView out, Copy&& transfer) {
        const auto v = layout(frame.format, frame.width, frame.height, frame.pitch);
        if (!v || !out.data || out.capacity < v->bytes || v->bytes != frame.bytes ||
            v->rows != frame.rows || v->row_bytes != frame.row_bytes ||
            v->uv_offset != frame.uv_offset || v->pitch != frame.pitch)
            throw std::invalid_argument("invalid frame layout or insufficient destination");
        if (mode_ == OutputMode::direct) {
            std::forward<Copy>(transfer)(out.data, *v);
        } else {
            staging_.resize(v->bytes);
            std::forward<Copy>(transfer)(staging_.data(), *v);
            std::memcpy(out.data, staging_.data(), v->bytes);
        }
        return v->bytes;
    }
private:
    OutputMode mode_;
    std::vector<uint8_t> staging_;
};
} // namespace evq::video
