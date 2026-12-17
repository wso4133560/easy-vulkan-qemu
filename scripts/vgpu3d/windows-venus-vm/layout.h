#pragma once
/* One control blob, one imported output blob. All offsets are in bytes. */
enum {
    CTRL_SIZE = 128 * 1024, OUTPUT_OFFSET = 2 * 1024 * 1024,
    OUTPUT_SIZE = 8 * 1024 * 1024, RING_ID = 7,
    HEAD = 0, TAIL = 64, STATUS = 128, RING_START = 4096,
    RING_SIZE = 16384, REPLY_START = 65536, REPLY_SIZE = 65536
};
