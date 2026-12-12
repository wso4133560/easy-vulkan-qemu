#include "worker.hpp"
#include <array>
#include <atomic>
#include <chrono>
#include <optional>
#include <stdexcept>
#include <thread>

namespace evq::video {
namespace {
using namespace std::chrono;
static_assert(std::atomic<bool>::is_always_lock_free);
std::atomic<bool> running{true};

long long tick() {
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

struct Event {
    unsigned bar, slot, pid, session, seq, op, frames, status;
    long long pickup, bind_begin, bind_end, before, after;
};

class Trace {
    std::FILE* file_;
    std::array<Event, 256> events_;
    unsigned count_ = 0;
public:
    explicit Trace(std::FILE* file) : file_(file) {}
    ~Trace() { flush(); }
    void append(const Event& record) {
        events_[count_++] = record;
        if (count_ == events_.size()) flush();
    }
    void flush() {
        if (!file_ || !count_) return;
        flockfile(file_);
        for (unsigned i = 0; i < count_; ++i) {
            const auto& e = events_[i];
            std::fprintf(file_, "%u,%u,%u,%u,%u,%u,%u,%u,%lld,%lld,%lld,%lld,%lld\n",
                         e.bar, e.slot, e.pid, e.session, e.seq, e.op, e.frames, e.status,
                         e.pickup, e.bind_begin, e.bind_end, e.before, e.after);
        }
        std::fflush(file_);
        funlockfile(file_);
        count_ = 0;
    }
};

struct Stream {
    const Av1Stream key;
    const unsigned pid, id;
    const std::uint32_t bytes;
    bool closed = false;
    bool failed = false;
    unsigned frames = 0;
    std::optional<NvdecPool::Lease> lease;
    FrameWriter writer;
    std::unique_ptr<Nvdec::Registration> registration;

    Stream(Av1Stream format, unsigned owner, unsigned session, OutputMode mode)
        : key(format), pid(owner), id(session), bytes(size(format)), writer(mode) {}

    static std::uint32_t size(Av1Stream key) {
        const auto frame = key.output();
        if (!frame || frame->bytes > IV_STRIDE - IV_OUTPUT)
            throw std::invalid_argument("unsupported output layout");
        return static_cast<std::uint32_t>(frame->bytes);
    }
};

void record(const Event& e, unsigned bytes) {
    const auto wall = duration_cast<microseconds>(system_clock::now().time_since_epoch());
    std::fprintf(stderr, "done wall_us=%lld slot=%u pid=%u session=%u seq=%u op=%u "
                 "frames=%u host_us=%lld status=%u bytes=%u bar=%u\n",
                 static_cast<long long>(wall.count()), e.slot, e.pid, e.session, e.seq,
                 e.op, e.frames, (e.after - e.pickup) / 1000, e.status, bytes, e.bar);
}

template<bool Measure>
void serve(const Worker& worker) {
    auto& c = worker.bar.control(worker.slot);
    auto* base = worker.bar.base(worker.slot);
    auto maps = worker.initial_maps;
    std::optional<Stream> stream;
    Trace trace(worker.timing);
    while (running.load(std::memory_order_relaxed)) {
        if (worker.slot == 0) {
            const auto now = load(worker.bar.header().maps);
            if (now != maps) {
                maps = now;
                worker.pool.hint();
            }
        }
        const auto owner = load(c.owner);
        if (owner == IV_ORPHAN) {
            if (stream) {
                const auto id = stream->id, frames = stream->frames;
                const auto staging = stream->writer.staging_capacity();
                if (!stream->closed && stream->lease) stream->lease->discard();
                stream.reset();
                std::fprintf(stderr, "release session=%u slot=%u frames=%u bar=%u staging=%zu\n",
                             id, worker.slot, frames, worker.number, staging);
            }
            publish(c.completed, load(c.request));
            publish(c.owner, 0);
            if constexpr (Measure) trace.flush();
            continue;
        }
        const auto seq = load(c.request);
        // IV42 has one outstanding operation per slot. Ignore stale or
        // partially published values, but accept a legitimate uint32 wrap.
        if (!owner || seq != load(c.completed) + 1u) {
            std::this_thread::sleep_for(microseconds(owner ? 40 : 1000));
            continue;
        }

        // Snapshot the control fields after acquiring the published sequence.
        Event event{worker.number, worker.slot, owner, c.session, seq, c.op, 0, 0, 0, 0, 0, 0, 0};
        if (Measure || event.op != IV_PICTURE) event.pickup = tick();
        unsigned bytes = 0;
        try {
            if (event.op == IV_OPEN) {
                if (stream) throw std::invalid_argument("duplicate OPEN");
                const Av1Stream key{c.width, c.height, worker.compact};
                stream.emplace(key, owner, event.session, worker.mode);
                const auto result = worker.pool.open(key);
                if constexpr (Measure) {
                    const auto* path = result == Admission::hardware ? "hardware" :
                                       result == Admission::known ? "known" : "created";
                    std::fprintf(stderr, "open session=%u bar=%u slot=%u approval=%s\n",
                                 stream->id, worker.number, worker.slot, path);
                }
                bytes = stream->bytes;
            } else {
                if (!stream || stream->closed || stream->id != event.session || stream->pid != owner)
                    throw std::invalid_argument("inactive or mismatched session");
                if (event.op == IV_CLOSE) {
                    stream->registration.reset();
                    stream->closed = true;
                } else {
                    if (event.op != IV_PICTURE || stream->failed)
                        throw std::invalid_argument("invalid operation or failed stream");
                    const Packet packet{base + IV_INPUT, IV_OUTPUT - IV_INPUT,
                                        c.picture_bytes, c.tile_count, c.bit_bytes};
                    packet.validate();
                    if (!stream->lease) {
                        event.bind_begin = tick();
                        stream->lease.emplace(worker.pool.acquire(stream->key));
                        if (worker.pages) {
                            stream->registration = (*stream->lease)->try_register(
                                {base + IV_OUTPUT, IV_STRIDE - IV_OUTPUT}, *worker.pages);
                            std::fprintf(stderr, "registration session=%u bar=%u slot=%u bytes=%zu\n",
                                stream->id, worker.number, worker.slot,
                                stream->registration ? stream->registration->bytes() : 0);
                        }
                        event.bind_end = tick();
                        std::fprintf(stderr, "bind session=%u bar=%u prepared=%d bind_us=%lld\n",
                                     stream->id, worker.number, int(stream->lease->prepared()),
                                     (event.bind_end - event.bind_begin) / 1000);
                    }
                    Download sink(stream->writer, {base + IV_OUTPUT, IV_STRIDE - IV_OUTPUT});
                    (*stream->lease)->decode(packet, sink);
                    ++stream->frames;
                    bytes = stream->bytes;
                }
            }
        } catch (const std::exception& err) {
            if (stream) {
                stream->failed = true;
                if (stream->lease) stream->lease->discard();
            }
            event.status = 1;
            std::fprintf(stderr, "error slot=%u session=%u seq=%u reason=%s bar=%u\n",
                         worker.slot, event.session, seq, err.what(), worker.number);
        }
        event.frames = stream ? stream->frames : 0;
        c.status = event.status;
        c.result_bytes = bytes;
        if constexpr (Measure) event.before = tick();
        publish(c.completed, seq);
        if constexpr (Measure) {
            event.after = tick();
            trace.append(event);
        } else {
            if (event.op == IV_PICTURE && !event.status) continue;
            event.after = tick();
            if (!event.pickup) event.pickup = event.after;
        }
        record(event, bytes);
    }
}
} // namespace

void request_stop(int) { running.store(false, std::memory_order_relaxed); }

void write_timing_header(std::FILE* file) {
    std::fputs("bar,slot,pid,session,seq,op,frames,status,pickup_ns,bind_begin_ns,"
               "bind_end_ns,publish_lo_ns,publish_hi_ns\n", file);
    std::fflush(file);
}

void Worker::operator()() const {
    if (timing) serve<true>(*this);
    else serve<false>(*this);
}
} // namespace evq::video
