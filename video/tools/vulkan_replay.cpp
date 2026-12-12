#include "vulkan_sink.hpp"
#include <openssl/sha.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace {
using namespace evq::video;

std::string verify_pixels(const Av1Stream& key, VulkanSink::Readback view) {
    const auto f = *key.output();
    const auto bytes = std::size_t(f.width) * f.height * 4;
    if (!view.data || view.size != f.bytes + bytes) throw std::runtime_error("invalid readback");
    const auto* bgra = view.data + f.bytes;
    const auto* uv = view.data + f.uv_offset;
    for (unsigned j = 0; j < f.height; ++j) {
        for (unsigned i = 0; i < f.width; ++i) {
            const auto offset = j * f.pitch + i;
            const auto chroma = (j / 2) * f.pitch + (i & ~1u);
            const int l = 298 * (int(view.data[offset]) - 16);
            const int u = int(uv[chroma]) - 128, v = int(uv[chroma + 1]) - 128;
            const auto sat = [](int value) { return std::clamp((value + 128) / 256, 0, 255); };
            const auto rgb = bgra + 4 * offset;
            if (rgb[0] != sat(l + 541 * u) || rgb[1] != sat(l - 55 * u - 136 * v) ||
                rgb[2] != sat(l + 459 * v) || rgb[3] != 255)
                throw std::runtime_error("BGRA mismatch at pixel " + std::to_string(offset));
        }
    }
    std::array<unsigned char, SHA256_DIGEST_LENGTH> digest{};
    if (!SHA256(view.data, f.bytes, digest.data())) throw std::runtime_error("SHA256 failed");
    std::ostringstream hex;
    hex << std::hex << std::setfill('0');
    for (auto b : digest) hex << std::setw(2) << unsigned(b);
    return hex.str();
}

void replay(const std::string& path, const std::string& shader, bool verify) {
    std::ifstream capture(path, std::ios::binary);
    if (!capture) throw std::runtime_error("cannot open capture");
    Nvdec decoder;
    VulkanSink sink(shader, verify);
    Av1Stream key{};
    unsigned count = 0;
    std::vector<std::uint8_t> payload;
    std::puts("mode,index,texture,width,height,total_us,readback,bgra_match,sha256");
    while (capture.peek() != std::char_traits<char>::eof()) {
        std::array<std::uint32_t, 4> row{};
        if (!capture.read(reinterpret_cast<char*>(row.data()), sizeof(row)))
            throw std::runtime_error("truncated record");
        if (row[0] == 2) continue; // The verifier checks presentation order separately.
        if (row[0] != 1) throw std::runtime_error("unrecognized record");
        const std::size_t size = row[1] + std::size_t(row[2]) * 16 + row[3];
        if (size > (7u << 20)) throw std::runtime_error("oversized record");
        payload.resize(size);
        if (!capture.read(reinterpret_cast<char*>(payload.data()), size))
            throw std::runtime_error("truncated picture");
        Packet packet{payload.data(), payload.size(), row[1], row[2], row[3]};
        packet.validate();
        if (!count) {
            std::memcpy(&key.width, payload.data(), sizeof(key.width));
            std::memcpy(&key.height, payload.data() + 4, sizeof(key.height));
            key.compact = true;
            decoder.prepare(key);
        }
        using namespace std::chrono;
        const auto start = steady_clock::now();
        decoder.decode(packet, sink);
        const auto elapsed = duration<double, std::micro>(steady_clock::now() - start);
        const auto check = sink.readback();
        const auto digest = verify ? verify_pixels(key, check) : std::string{};
        std::printf("%s,%u,%u,%u,%u,%.3f,%zu,%s,%s\n", verify ? "verify" : "render",
                    ++count, unsigned(payload[16]), key.width, key.height, elapsed.count(),
                    check.size, verify ? "1" : "", digest.c_str());
    }
    if (!count || capture.bad()) throw std::runtime_error("empty or invalid capture");
}
} // namespace

int main(int argc, char** argv) try {
    if (argc != 4 || (std::strcmp(argv[1], "verify") && std::strcmp(argv[1], "render")))
        throw std::invalid_argument("usage: evq-vk-replay verify|render color.spv decode.bin");
    replay(argv[3], argv[2], !std::strcmp(argv[1], "verify"));
    return 0;
} catch (const std::exception& e) {
    std::fprintf(stderr, "%s\n", e.what());
    return 1;
}
