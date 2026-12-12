#pragma once
#include "nvdec.hpp"
#include <memory>
#include <string>

namespace evq::video {

// Standalone headless interop experiment. The owning Nvdec must outlive the
// sink. The same CUDA context, stream extent and Vulkan GPU serve all frames.
class VulkanSink final : public Nv12Sink {
public:
    explicit VulkanSink(const std::string& spirv, bool verify);
    ~VulkanSink();
    VulkanSink(const VulkanSink&) = delete;
    VulkanSink& operator=(const VulkanSink&) = delete;
    void consume(const MappedNv12& source) override;

    struct Readback {
        const std::uint8_t* data;
        std::size_t size;
    };
    Readback readback() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace evq::video
