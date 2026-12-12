#pragma once
#include "evq/decoder_pool.hpp"
#include "iv42_bar.hpp"
#include "nvdec.hpp"
#include <cstdio>

namespace evq::video {
using NvdecPool = DecoderPool<Av1Stream, Nvdec>;

struct Worker {
    NvdecPool& pool;
    Bar& bar;
    unsigned number, slot;
    OutputMode mode;
    bool compact;
    std::FILE* timing;
    std::uint32_t initial_maps;
    PageBudget* pages;
    void operator()() const;
};

void request_stop(int);
void write_timing_header(std::FILE* file);
} // namespace evq::video
