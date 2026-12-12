#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>

namespace evq::video {

enum class Admission { created, known, hardware };

struct WarmBudget {
    std::chrono::milliseconds hint{22000}, idle{60000}, fresh{1200}, delay{0};
};

// An idle slot holds either a context or a context plus one *unused* decoder.
// Device::prepare(key) constructs a new decoder. Device::clear() drops its
// references but keeps the underlying context. Neither requires a bound slot.
// The pool must outlive its leases. Never wait for a playing stream to end.
template<class Key, class Device>
class DecoderPool {
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    using Ptr = std::unique_ptr<Device>;

public:
    struct State {
        bool idle, prepared;
        std::uint64_t creations, active, retired, errors;
    };
    class Lease {
        friend class DecoderPool;
        DecoderPool* pool_;
        Ptr value_;
        bool prepared_, damaged_ = false;
        Lease(DecoderPool* pool, Ptr value, bool prepared) noexcept
            : pool_(pool), value_(std::move(value)), prepared_(prepared) {}
    public:
        Lease(Lease&&) noexcept = default;
        Lease& operator=(Lease&&) = delete;
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        ~Lease() { if (value_) pool_->retire(std::move(value_), damaged_); }
        Device* operator->() const noexcept { return value_.get(); }
        bool prepared() const noexcept { return prepared_; }
        void discard() noexcept { damaged_ = true; }
    };

    // The factory can run on a request or maintenance thread. Its instances
    // are independent, even if they use a common device context.
    using Factory = std::function<Ptr()>;
    // Optional read-only lookup in an idle device's cached capabilities.
    // This runs under the pool lock, so never wait or call a driver here.
    using Supports = bool (*)(const Device&, const Key&) noexcept;
    explicit DecoderPool(WarmBudget limits, Factory factory = [] { return std::make_unique<Device>(); },
                         Supports supports = nullptr)
        : limits_(limits), factory_(std::move(factory)), supports_(supports) {
        if (!factory_) throw std::invalid_argument("missing decoder factory");
        if (limits.hint.count() <= 0 || limits.idle < limits.hint ||
            limits.fresh.count() <= 0 || limits.delay.count() < 0 ||
            limits.delay >= limits.hint || limits.idle > std::chrono::hours(24) ||
            limits.fresh > limits.idle)
            throw std::invalid_argument("invalid decoder retention times");
        worker_ = std::thread([this] { service(); });
    }
    DecoderPool(const DecoderPool&) = delete;
    DecoderPool& operator=(const DecoderPool&) = delete;
    ~DecoderPool() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        changed_.notify_all();
        worker_.join();
    }

    void hint() {
        std::lock_guard<std::mutex> guard(mutex_);
        extend(false);
        if (!idle_ && !active_ && !wake_ && !request_)
            wake_ = Clock::now() + limits_.delay;
        changed_.notify_all();
    }

    // Optional startup capability check. The device is released on return.
    void preflight(const Key& key) {
        std::lock_guard<std::mutex> gate(probe_mutex_);
        auto test = create();
        test->prepare(key);
        std::lock_guard<std::mutex> guard(mutex_);
        remember(key);
    }

    // A proven key or a device-confirmed configuration can receive an
    // early OPEN reply. Otherwise create synchronously. An accepted OPEN
    // never publishes pixels; PICTURE always requires a live decoder.
    Admission open(const Key& key) {
        std::lock_guard<std::mutex> gate(probe_mutex_);
        {
            std::lock_guard<std::mutex> guard(mutex_);
            const bool known = approved(key);
            if (!known && supports_ && idle_ && supports_(*idle_, key)) advertised_ = key;
            if (known || (advertised_ && *advertised_ == key)) {
                extend(false);
                fresh_until_ = Clock::now() + limits_.fresh;
                wake_.reset();
                if (!ready_ || !(*ready_ == key)) request_ = key;
                else request_.reset();
                changed_.notify_all();
                return known ? Admission::known : Admission::hardware;
            }
        }
        auto first = acquire(key);
        Ptr displaced;
        {
            std::lock_guard<std::mutex> guard(mutex_);
            --active_;
            remember(key);
            request_.reset();
            displaced = std::move(idle_);
            idle_ = std::move(first.value_);
            ready_ = key;
            fresh_until_ = Clock::now() + limits_.fresh;
            extend(false);
        }
        changed_.notify_all();
        return Admission::created;
    }

    Lease acquire(const Key& key) {
        Ptr value;
        bool available = false, matched = false;
        {
            std::unique_lock<std::mutex> guard(mutex_);
            wake_.reset();
            // Join a background creation or handoff, never an active stream.
            changed_.wait_for(guard, std::chrono::milliseconds(1600), [this] {
                return idle_ || (!busy_ && returned_.empty());
            });
            request_.reset();
            wake_.reset();
            ++active_;
            available = ready_.has_value();
            matched = available && *ready_ == key && Clock::now() < fresh_until_;
            ready_.reset();
            value = std::move(idle_);
        }
        try {
            if (!value) value = create();
            if (!matched) {
                if (available) value->clear();
                value->prepare(key);
                std::lock_guard<std::mutex> guard(mutex_);
                ++creations_;
                remember(key);
            }
        } catch (...) {
            std::lock_guard<std::mutex> guard(mutex_);
            --active_;
            ++errors_;
            forget(key);
            changed_.notify_all();
            throw;
        }
        return Lease(this, std::move(value), matched);
    }

    State state() const {
        std::lock_guard<std::mutex> guard(mutex_);
        return {bool(idle_), bool(ready_), creations_, active_, retired_, errors_};
    }

private:
    // Cache capability checks, never additional contexts. A bounded set
    // avoids blocking OPEN when adaptive streams revisit a previous size.
    // All accesses are under mutex_. A failed prepare revokes just its key.
    bool approved(const Key& key) const {
        for (const auto& seen : verified_) if (seen && *seen == key) return true;
        return false;
    }
    void remember(const Key& key) {
        if (approved(key)) return;
        verified_[next_] = key;
        next_ = (next_ + 1) % verified_.size();
    }
    void forget(const Key& key) {
        // A failed create invalidates optimistic hardware checks for future
        // unknown keys. Previously proven keys can still use the fast path.
        supports_ = nullptr;
        advertised_.reset();
        for (auto& seen : verified_) if (seen && *seen == key) seen.reset();
    }
    void extend(bool used) {
        idle_until_ = std::max(idle_until_, Clock::now() + (used ? limits_.idle : limits_.hint));
    }
    struct Returned {
        Ptr value;
        bool damaged;
    };

    void retire(Ptr value, bool damaged) noexcept {
        std::unique_lock<std::mutex> guard(mutex_);
        --active_;
        try {
            returned_.emplace_back();
            returned_.back().value = std::move(value);
            returned_.back().damaged = damaged;
        } catch (...) {
            // An out-of-memory handoff drops this context synchronously.
            ++errors_;
        }
        guard.unlock();
        changed_.notify_all();
    }

    // Drivers may block in create or destroy. All driver calls and displaced
    // object destructors execute outside mutex_, including during shutdown.
    void service() {
        std::unique_lock<std::mutex> guard(mutex_);
        for (;;) {
            const auto now = Clock::now();
            Ptr item;
            bool retiring = false, clear = false, drop = false;
            std::optional<Key> build;
            if (!returned_.empty()) {
                retiring = true;
                auto& job = returned_.front();
                item = std::move(job.value);
                drop = job.damaged || stopping_ || bool(idle_);
                clear = !drop;
                returned_.pop_front();
            } else if (stopping_) {
                return;
            } else if (idle_ && now >= idle_until_) {
                item = std::move(idle_);
                ready_.reset();
                drop = true;
            } else if (ready_ && now >= fresh_until_) {
                item = std::move(idle_);
                ready_.reset();
                clear = true;
            } else if (request_ && now >= fresh_until_) {
                request_.reset();
                continue;
            } else if (request_ && (idle_ || !active_)) {
                if (ready_ && *ready_ == *request_) {
                    request_.reset();
                    continue;
                }
                item = std::move(idle_);
                clear = ready_.has_value();
                ready_.reset();
                build = request_;
                request_.reset();
                wake_.reset();
            } else if (wake_ && now >= *wake_) {
                wake_.reset();
                if (idle_ || active_) continue;
            } else {
                auto next = Time::max();
                if (idle_) next = std::min(next, idle_until_);
                if (ready_ || request_) next = std::min(next, fresh_until_);
                if (wake_) next = std::min(next, *wake_);
                if (next == Time::max()) changed_.wait(guard);
                else changed_.wait_until(guard, next);
                continue;
            }

            busy_ = true;
            guard.unlock();
            bool failed = false;
            try {
                if (drop) item.reset();
                else {
                    if (!item) item = create();
                    if (clear) item->clear();
                    if (build) item->prepare(*build);
                }
            } catch (...) {
                failed = true;
                item.reset();
            }
            guard.lock();
            if (failed) {
                ++errors_;
                if (build) {
                    forget(*build);
                    if (request_ && *request_ == *build) request_.reset();
                }
            }
            if (retiring) {
                ++retired_;
                extend(true);
            }
            if (item && !idle_ && !stopping_) {
                if (build) {
                    ready_ = *build;
                    remember(*build);
                    ++creations_;
                }
                if (!clear || build) extend(false);
                idle_ = std::move(item);
            }
            busy_ = false;
            changed_.notify_all();
            if (item) {
                guard.unlock();
                item.reset();
                guard.lock();
            }
        }
    }

    Ptr create() const {
        auto value = factory_();
        if (!value) throw std::runtime_error("decoder factory returned an empty device");
        return value;
    }

    const WarmBudget limits_;
    const Factory factory_;
    Supports supports_;
    mutable std::mutex mutex_;
    std::mutex probe_mutex_;
    std::condition_variable changed_;
    std::thread worker_;
    bool stopping_ = false, busy_ = false;
    Ptr idle_;
    std::array<std::optional<Key>, 8> verified_{};
    std::size_t next_ = 0;
    std::optional<Key> ready_, request_, advertised_;
    std::optional<Time> wake_;
    Time idle_until_{}, fresh_until_{};
    std::deque<Returned> returned_;
    std::uint64_t creations_ = 0, active_ = 0, retired_ = 0, errors_ = 0;
};
} // namespace evq::video
