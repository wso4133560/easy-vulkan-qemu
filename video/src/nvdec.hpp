#pragma once
#include "evq/frame.hpp"
#include "evq/page_budget.hpp"
#include <ffnvcodec/dynlink_cuda.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

namespace evq::video {

// Codec, device and pixel format are implicit in this backend. Keys belong
// to one pool per backend. The wire protocol never chooses CUDA resources.
struct Av1Stream {
    std::uint32_t width, height;
    bool compact;
    bool operator==(const Av1Stream& other) const noexcept {
        return width == other.width && height == other.height && compact == other.compact;
    }
    std::optional<FrameLayout> output() const {
        if (width < 128 || height < 128 || width > 1920 || height > 1088) return std::nullopt;
        return layout(PixelFormat::nv12, width, height);
    }
};

struct Packet {
    const std::uint8_t* data;
    std::size_t capacity;
    std::uint32_t picture_bytes, tile_count, bit_bytes;
    // Check transport lengths before acquiring or allocating a decoder.
    void validate() const;
};

// Borrowed for the duration of consume(), with the owner CUDA context current.
// A sink must finish reading synchronously, also along exceptional paths.
struct MappedNv12 {
    CUdeviceptr pointer;
    unsigned pitch;
    FrameLayout frame;
    tcuMemcpy2D_v2* copy;
};

class Nv12Sink {
public:
    virtual void consume(const MappedNv12&) = 0;
    virtual ~Nv12Sink() = default;
};

class Download final : public Nv12Sink {
public:
    Download(FrameWriter& writer, HostView target) : writer_(writer), target_(target) {}
    void consume(const MappedNv12&) override;
private:
    FrameWriter& writer_;
    HostView target_;
};

// All state is detached between calls. No guest mapping, consumer or GPU
// pointer is retained by a device handed off to the pool.
class Nvdec {
    struct Context;
public:
    Nvdec();
    // Each factory belongs to a single service and one device ordinal.
    static std::function<std::unique_ptr<Nvdec>()> factory(bool shared, int ordinal, bool query);
    static bool supported(const Nvdec&, const Av1Stream&) noexcept;
    ~Nvdec();
    Nvdec(const Nvdec&) = delete;
    Nvdec& operator=(const Nvdec&) = delete;
    void prepare(Av1Stream);
    void clear();
    void decode(Packet, Nv12Sink&);

    // Kept by the stream, not the device. Drop before releasing the slot.
    class Registration {
        friend class Nvdec;
        std::shared_ptr<Context> gpu_;
        PageBudget::Charge charge_;
        void* base_ = nullptr;
        Registration(std::shared_ptr<Context> ctx, PageBudget::Charge charge)
            : gpu_(std::move(ctx)), charge_(std::move(charge)) {}
    public:
        ~Registration();
        std::size_t bytes() const noexcept { return charge_.bytes(); }
    };

    std::unique_ptr<Registration> try_register(HostView, PageBudget&);
private:
    explicit Nvdec(std::shared_ptr<Context>);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace evq::video
