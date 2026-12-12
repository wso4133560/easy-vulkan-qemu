#pragma once
#include <memory>
#include <mutex>
#include <utility>

namespace evq::video {

// Give copies of this factory the same weak reference, local to one device
// in one service. A surviving factory must not keep GPU memory resident.
// Callers use the result only for device state, never for decoder history.
template<class Context, class Create>
auto context_source(bool shared, Create create) {
    struct State {
        std::mutex mutex;
        std::weak_ptr<Context> live;
    };
    return [state = shared ? std::make_shared<State>() : nullptr, create = std::move(create)] {
        if (!state) return create();
        std::lock_guard<std::mutex> lock(state->mutex);
        auto current = state->live.lock();
        if (!current) {
            current = create();
            state->live = current;
        }
        return current;
    };
}

} // namespace evq::video
