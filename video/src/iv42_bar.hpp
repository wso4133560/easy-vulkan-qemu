#pragma once
#include "evq/iv42.h"
#include <cstdint>
#include <string>

namespace evq::video {

static_assert(sizeof(iv42_header) <= IV_CTL && sizeof(iv42_ctl) == 48);
static_assert(IV_SLOTS * IV_STRIDE == IV_BYTES && IV_CTL + sizeof(iv42_ctl) < IV_INPUT);
static_assert(IV_INPUT < IV_OUTPUT && IV_OUTPUT < IV_STRIDE);
static_assert(__atomic_always_lock_free(sizeof(std::uint32_t), nullptr));

inline std::uint32_t load(const std::uint32_t& word) {
    return __atomic_load_n(&word, __ATOMIC_ACQUIRE);
}
inline void publish(std::uint32_t& word, std::uint32_t value) {
    __atomic_store_n(&word, value, __ATOMIC_RELEASE);
}

// Open an existing, project-owned IV42 mapping. No resize or truncation.
// Validate every BAR before publishing any header to a guest.
class Bar {
public:
    Bar(const std::string& path, bool adopt);
    Bar(const Bar&) = delete;
    Bar& operator=(const Bar&) = delete;
    ~Bar();
    void validate() const;
    void initialize();
    std::uint8_t* base(unsigned slot) const { return mapping_ + slot * IV_STRIDE; }
    iv42_ctl& control(unsigned slot) const {
        return *reinterpret_cast<iv42_ctl*>(base(slot) + IV_CTL);
    }
    iv42_header& header() const { return *reinterpret_cast<iv42_header*>(mapping_); }
    std::uint32_t epoch() const { return epoch_; }
private:
    int fd_ = -1;
    std::uint8_t* mapping_{};
    std::uint32_t epoch_{};
    bool adopt_;
};
} // namespace evq::video
