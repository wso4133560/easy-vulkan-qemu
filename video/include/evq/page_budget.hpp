#pragma once
#include "frame.hpp"
#include <mutex>

namespace evq::video {

// Account page-aligned, non-overlapping regions furnished by a transport.
// The budget outlives its charges. It does not retain any frame addresses.
class PageBudget {
    std::size_t available_;
    const std::size_t page_;
    std::mutex mutex_;

public:
    class Charge {
        friend class PageBudget;
        PageBudget* owner_;
        const std::size_t bytes_;
        Charge(PageBudget& pool, std::size_t n) : owner_(&pool), bytes_(n) {}
    public:
        Charge(Charge&& rhs) noexcept
            : owner_(std::exchange(rhs.owner_, nullptr)), bytes_(rhs.bytes_) {}
        Charge(const Charge&) = delete;
        Charge& operator=(const Charge&) = delete;
        ~Charge() {
            if (owner_) {
                std::lock_guard<std::mutex> lock(owner_->mutex_);
                owner_->available_ += bytes_;
            }
        }
        std::size_t bytes() const noexcept { return bytes_; }
        // A failed unregister may leave pages locked. Don't spend those bytes again.
        void forfeit() noexcept { owner_ = nullptr; }
    };

    PageBudget(std::size_t bytes, std::size_t page) : available_(bytes), page_(page) {
        if (!page_) throw std::invalid_argument("missing page size");
    }

    std::optional<Charge> take(HostView out, std::size_t payload) {
        if (!out.data || !payload || reinterpret_cast<std::uintptr_t>(out.data) % page_ ||
            payload > std::numeric_limits<std::size_t>::max() - (page_ - 1))
            return std::nullopt;
        const auto total = ((payload + page_ - 1) / page_) * page_;
        std::lock_guard<std::mutex> lock(mutex_);
        if (total > out.capacity || total > available_) return std::nullopt;
        available_ -= total;
        return Charge(*this, total);
    }
};

} // namespace evq::video
