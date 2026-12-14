/* Replay the same little-endian capture records as tests/replay.py. */
#include "av1.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#ifdef EVQ_TEST_GPU_OUTPUT
#include "venus_gpu_replay.h"
#define replay_open gpu_open
#define replay_submit gpu_submit
#else
#define replay_open evq_av1_open
#define replay_submit evq_av1_submit
#endif

int main(int argc, char **argv)
{
    char *end = NULL;
    unsigned long loops = argc == 5 ? strtoul(argv[4], &end, 10) : 1;
    const char *mode = argc > 1 ? argv[1] : "";
    unsigned flags = 0;
    if (!strncmp(mode, "deferred-", 9)) {
        flags = EVQ_AV1_DEFER_RESOURCES;
        mode += 9;
    }
    if (!strcmp(mode, "venus")) flags |= EVQ_AV1_VENUS_ONLY;
    if ((argc != 4 && argc != 5) || (strcmp(mode, "venus") && strcmp(mode, "native")) ||
        !loops || loops > 1000 || (end && *end) || !strcmp(argv[2], argv[3])) {
        fprintf(stderr, "usage: replay [deferred-]venus|native capture.bin out.nv12 [loops]\n");
        return 2;
    }
    FILE *in = fopen(argv[2], "rb"), *out = NULL;
    uint8_t *frames[32] = {0}, *data = malloc(4194304);
    uint8_t pic[912], tiles[4096];
    evq_av1_error err = {0};
    evq_av1 *d = NULL;
    unsigned submit = 0, shown = 0;
    int result = 1;
    uint32_t first[6];
    if (!in || !data || fread(first, sizeof(first), 1, in) != 1 ||
        first[0] != 1 || first[1] != sizeof(pic)) goto done;
    const uint32_t w = first[4], h = first[5];
    if (!replay_open(&d, w, h, flags, &err)) goto done;
    if ((flags & EVQ_AV1_DEFER_RESOURCES) && evq_av1_restart(d, w, h)) goto done;
    fprintf(stderr, "adapter=%s size=%ux%u\n", evq_av1_device(d), w, h);
    const size_t bytes = w * h * 3u / 2u;
    out = fopen(argv[3], "wb");
    if (!out) goto done;
    for (unsigned long iteration = 0; iteration < loops; ++iteration) {
        uint8_t ready[32] = {0};
        if (iteration && !evq_av1_restart(d, w, h)) goto done;
#ifdef EVQ_TEST_GPU_OUTPUT
        /* Exercise private -> declared shared -> private on the same decoder.
         * This tests selection/lifetime, not a platform-specific export. */
        if (test.rebind) test.t.shared = iteration % 2;
#endif
        if (fseek(in, 0, SEEK_SET)) goto done;
        for (;;) {
            uint32_t r[4];
            size_t n = fread(r, 1, sizeof(r), in);
            if (!n && feof(in)) break;
            if (n != sizeof(r)) goto done;
            if (r[0] == 2) {
                if (r[1] >= 32 || !ready[r[1]] || fwrite(frames[r[1]], bytes, 1, out) != 1) goto done;
                ++shown;
                continue;
            }
            if (r[0] != 1 || r[1] != sizeof(pic) || !r[2] || r[2] > 256 || !r[3] || r[3] > 4194304 ||
                fread(pic, sizeof(pic), 1, in) != 1 || fread(tiles, 16, r[2], in) != r[2] ||
                fread(data, 1, r[3], in) != r[3]) goto done;
            const uint8_t *nv12 = NULL;
            if (!replay_submit(d, pic, r[1], tiles, r[2] * 16, data, r[3], &nv12, &err)) goto done;
            unsigned index = pic[16];
            if (index >= 32) goto done;
            if (!frames[index]) frames[index] = malloc(bytes);
            if (!frames[index]) goto done;
            memcpy(frames[index], nv12, bytes);
            ready[index] = 1;
            ++submit;
        }
    }
    result = !shown || !submit || fflush(out);
done:
    if (err.where) fprintf(stderr, "failure=%s code=%d\n", err.where, (int)err.result);
    evq_av1_close(d);
#ifdef EVQ_TEST_GPU_OUTPUT
    if (!gpu_close()) result = 1;
#endif
    free(data);
    for (unsigned i = 0; i < 32; i++) free(frames[i]);
    if (in) fclose(in);
    if (out && fclose(out)) result = 1;
    fprintf(stderr, "loops=%lu submitted=%u displayed=%u result=%d\n", loops, submit, shown, result);
    return result;
}
