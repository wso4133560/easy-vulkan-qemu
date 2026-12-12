#include "worker.hpp"
#include <charconv>
#include <csignal>
#include <memory>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace evq::video;
namespace {
struct Options {
    WarmBudget budget;
    bool adopt = false, compact = true, shared = false;
    bool query = true;
    int device = 0;
    unsigned pin_mib = 0;
    OutputMode mode = OutputMode::direct;
    std::optional<Av1Stream> profile;
    std::vector<std::string> paths;
    std::string timing;
};

unsigned number(std::string_view s) {
    unsigned n{};
    const auto end = s.data() + s.size();
    const auto result = std::from_chars(s.data(), end, n);
    if (result.ec != std::errc{} || result.ptr != end)
        throw std::invalid_argument("expected unsigned integer");
    return n;
}

Options parse(int argc, char** argv) {
    Options options;
    std::set<std::string> seen;
    bool initialize = false;
    for (int k = 1; k < argc; ++k) {
        const std::string arg(argv[k]);
        if (arg != "--bar" && !seen.insert(arg).second)
            throw std::invalid_argument("duplicate argument: " + arg);
        if (arg == "--adopt-idle") options.adopt = true;
        else if (arg == "--initialize") initialize = true;
        else {
            if (++k >= argc || !*argv[k]) throw std::invalid_argument("missing option value");
            const std::string_view val(argv[k]);
            if (arg == "--bar") options.paths.emplace_back(val);
            else if (arg == "--timing") options.timing = val;
            else if (arg == "--output" && (val == "direct" || val == "staged"))
                options.mode = val == "direct" ? OutputMode::direct : OutputMode::staged;
            else if (arg == "--surfaces" && (val == "compact" || val == "identity"))
                options.compact = val == "compact";
            else if (arg == "--pin-mib") options.pin_mib = number(val);
            else if (arg == "--context" && (val == "private" || val == "shared"))
                options.shared = val == "shared";
            else if (arg == "--device") {
                const auto id = number(val);
                if (id > static_cast<unsigned>(std::numeric_limits<int>::max()))
                    throw std::invalid_argument("invalid CUDA device ordinal");
                options.device = int(id);
            } else if (arg == "--profile") {
                if (val == "auto") continue;
                options.query = false;
                if (val == "strict") continue;
                const auto x = val.find('x');
                if (x == std::string_view::npos) throw std::invalid_argument("invalid profile");
                options.profile = Av1Stream{number(val.substr(0, x)), number(val.substr(x+1)), false};
                if (!options.profile->output()) throw std::invalid_argument("invalid extent");
            } else if (arg == "--idle-ms") options.budget.idle = std::chrono::milliseconds(number(val));
            else if (arg == "--hint-ms") options.budget.hint = std::chrono::milliseconds(number(val));
            else if (arg == "--fresh-ms") options.budget.fresh = std::chrono::milliseconds(number(val));
            else if (arg == "--map-wait-ms") options.budget.delay = std::chrono::milliseconds(number(val));
            else throw std::invalid_argument("unknown option or invalid value: " + arg);
        }
    }
    if (initialize == options.adopt || options.paths.empty() || options.paths.size() > 12)
        throw std::invalid_argument("choose one activation mode and 1 to 12 BARs");
    if (options.pin_mib > 64 || (options.pin_mib && options.mode != OutputMode::direct))
        throw std::invalid_argument("host registration requires direct output and at most 64 MiB");
    if (options.profile) options.profile->compact = options.compact;
    return options;
}

int run(const Options& options) {
    NvdecPool pool(options.budget, Nvdec::factory(options.shared, options.device, options.query),
                   options.query ? Nvdec::supported : nullptr);
    std::optional<PageBudget> pages;
    if (options.pin_mib) {
        const auto size = sysconf(_SC_PAGESIZE);
        if (size <= 0) throw std::runtime_error("could not query system page size");
        pages.emplace(options.pin_mib * IV_UNIT, static_cast<std::size_t>(size));
    }
    std::vector<std::unique_ptr<Bar>> bars;
    for (const auto& path : options.paths)
        bars.emplace_back(std::make_unique<Bar>(path, options.adopt));
    for (const auto& bar : bars) bar->validate();
    if (options.profile) pool.preflight(*options.profile);
    using File = std::unique_ptr<std::FILE, decltype(&std::fclose)>;
    File timing(nullptr, std::fclose);
    if (!options.timing.empty()) {
        timing.reset(std::fopen(options.timing.c_str(), "wx"));
        if (!timing) throw std::invalid_argument("timing log must be a new writable file");
        write_timing_header(timing.get());
    }
    std::signal(SIGTERM, request_stop);
    std::signal(SIGINT, request_stop);
    if (options.adopt) for (const auto& bar : bars) bar->validate();
    std::vector<std::thread> threads;
    threads.reserve(bars.size() * IV_SLOTS);
    try {
        for (unsigned i = 0; i < bars.size(); ++i) {
            auto& bar = *bars[i];
            const auto maps = load(bar.header().maps);
            for (unsigned slot = 0; slot < IV_SLOTS; ++slot)
                threads.emplace_back(Worker{pool, bar, i, slot, options.mode,
                                            options.compact, timing.get(), maps,
                                            pages ? &*pages : nullptr});
        }
    } catch (...) {
        request_stop(0);
        for (auto& thread : threads) thread.join();
        throw;
    }
    for (const auto& bar : bars) bar->initialize();
    for (unsigned i = 0; i < bars.size(); ++i)
        std::fprintf(stderr, "READY pid=%u epoch=%u size=%u slots=%u host_maps=1 bar=%u\n",
                     unsigned(getpid()), bars[i]->epoch(), IV_BYTES, IV_SLOTS, i);
    for (auto& thread : threads) thread.join();
    if (timing && (std::ferror(timing.get()) || std::fclose(timing.release())))
        throw std::runtime_error("failed to write timing records");
    return 0;
}
} // namespace

int main(int argc, char** argv) try {
    return run(parse(argc, argv));
} catch (const std::invalid_argument& e) {
    std::fprintf(stderr, "%s\nusage: evq-video-host --bar FILE [--bar FILE ...] "
        "(--initialize | --adopt-idle) [--profile auto|strict|WxH] [--output direct|staged] "
        "[--context private|shared] [--device N] [--pin-mib N] [--surfaces compact|identity] "
        "[--idle-ms N] [--hint-ms N] [--fresh-ms N] "
        "[--map-wait-ms N] [--timing NEW.csv]\n", e.what());
    return 2;
} catch (const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
