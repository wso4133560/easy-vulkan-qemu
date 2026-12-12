#include "iv42_bar.hpp"
#include <algorithm>
#include <cstring>
#include <fcntl.h>
#include <stdexcept>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

namespace evq::video {

Bar::Bar(const std::string& path, bool adopt) : adopt_(adopt) {
    if (!adopt && (getrandom(&epoch_, sizeof(epoch_), 0) != sizeof(epoch_) || !epoch_))
        throw std::runtime_error("cannot initialize epoch");
    fd_ = open(path.c_str(), O_RDWR | O_CLOEXEC | O_NOFOLLOW);
    if (fd_ < 0) throw std::invalid_argument("cannot open BAR: " + path);
    struct stat st{};
    if (flock(fd_, LOCK_EX | LOCK_NB) || fstat(fd_, &st) ||
        !S_ISREG(st.st_mode) || st.st_size != IV_BYTES) {
        close(fd_);
        throw std::invalid_argument("BAR must be an exclusively owned 32 MiB file: " + path);
    }
    void* p = mmap(nullptr, IV_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
    if (p == MAP_FAILED) {
        close(fd_);
        throw std::runtime_error("BAR mmap failed");
    }
    mapping_ = static_cast<std::uint8_t*>(p);
    if (adopt) epoch_ = load(header().epoch);
}

Bar::~Bar() {
    munmap(mapping_, IV_BYTES);
    close(fd_);
}

void Bar::validate() const {
    if (!adopt_) {
        if (std::any_of(mapping_, mapping_ + IV_BYTES, [](auto v) { return v != 0; }))
            throw std::invalid_argument("initialization requires a zero-filled BAR");
        return;
    }
    const auto& h = header();
    if (std::memcmp(h.magic, IV_MAGIC, 8) || h.version != 42 || h.size != IV_BYTES ||
        !epoch_ || load(h.epoch) != epoch_)
        throw std::invalid_argument("incompatible IV42 BAR");
    for (unsigned s = 0; s < IV_SLOTS; ++s) {
        const auto& ctl = control(s);
        if (load(ctl.owner) || load(ctl.request) != load(ctl.completed))
            throw std::invalid_argument("BAR not idle");
    }
}

void Bar::initialize() {
    if (adopt_) return;
    auto& h = header();
    h.version = 42;
    h.size = IV_BYTES;
    publish(h.epoch, epoch_);
    std::memcpy(h.magic, IV_MAGIC, 8);
}
} // namespace evq::video
