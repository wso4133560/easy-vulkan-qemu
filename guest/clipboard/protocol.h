#pragma once
#include <cstdint>
#include <string>
#include <string_view>

// Frames are LF-delimited. Hex length and CRC cover the unescaped UTF-8 payload.
// Escape backslashes and line breaks so a partial line cannot join a new frame.
namespace evqclip {
constexpr size_t limit = 16 * 1024;
inline uint32_t checksum(std::string_view data)
{
    uint32_t c = ~0u;
    for (unsigned char b : data) {
        c ^= b;
        for (int n = 0; n < 8; ++n) c = (c >> 1) ^ ((c & 1) ? 0xedb88320u : 0);
    }
    return ~c;
}

inline std::string packet(std::string_view value)
{
    if (value.empty() || value.size() > limit || value.find('\0') != value.npos) return {};
    std::string s = "EVQT";
    auto put = [&s](uint32_t v) {
        for (int n = 28; n >= 0; n -= 4) s += "0123456789abcdef"[(v >> n) & 15];
    };
    put(uint32_t(value.size()));
    put(checksum(value));
    for (char c : value) {
        if (c == '\\') s += "\\\\";
        else if (c == '\n') s += "\\n";
        else if (c == '\r') s += "\\r";
        else s += c;
    }
    return s + '\n';
}

inline std::string unpack(std::string_view line)
{
    if (line.size() < 21 || line.size() > 20 + 2*limit || line.substr(0, 4) != "EVQT") return {};
    std::string text;
    for (size_t i = 20; i < line.size(); ++i) {
        char c = line[i];
        if (c == '\\') {
            if (++i == line.size()) return {};
            c = line[i];
            if (c == 'r') c = '\r';
            else if (c == 'n') c = '\n';
            else if (c != '\\') return {};
        }
        text += c;
    }
    // Canonical re-encoding checks length, CRC and escaping at once.
    return packet(text) == std::string(line) + '\n' ? text : std::string();
}

class Lines {
    std::string line;
    bool oversized = false;
public:
    template<class Fn> void feed(std::string_view chunk, Fn receive)
    {
        for (char c : chunk) {
            if (c == '\n') {
                if (!oversized && !line.empty()) receive(line);
                line.clear();
                oversized = false;
            } else if (line.size() < 2 * limit + 20) line += c;
            else oversized = true;
        }
    }
};
}
