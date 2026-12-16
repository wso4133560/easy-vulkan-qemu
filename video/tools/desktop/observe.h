/* Opt-in, single-head, isolated QEMU diagnostics. The guest owns the 2D
 * backing until its flush completes. Only read the currently bound display.
 * No KMD, browser or scanout parameters are changed by this observer. */
#include <sys/uio.h>
#define EVQ_COLS 128
#define EVQ_ROWS 96

typedef struct {
    uint64_t begin, sample, end;
    uint32_t width, height, seq, detail;
    uint8_t rgb[EVQ_ROWS][EVQ_COLS][3];
} EvqImage;

static uint64_t evq_us(void)
{
    return g_get_monotonic_time();
}

/* One FD and one sequence per module. A gap or error invalidates a trace.
 * Only the lab command opts in, and a separate file gates individual runs. */
static void evq_sample(const char *name, uint64_t begin, unsigned w, unsigned h,
                       unsigned pitch, const struct iovec *vec, int count,
                       unsigned detail)
{
    static int fd = -1;
    static uint32_t serial;
    static bool failed;
    const char *allow = getenv("EVQ_DESKTOP_OBSERVE");
    if (failed || !allow || strcmp(allow, "1") || !vec || count <= 0 ||
        w < EVQ_COLS || h < EVQ_ROWS || w > 16384 || h > 16384 || pitch < w*4 ||
        pitch > 65536 || access("/work/desktop.on", F_OK)) {
        return;
    }
    if (fd < 0) {
        fd = open(name, O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC, 0600);
        if (fd < 0) {
            failed = true;
            perror("EVQ cannot open desktop samples");
            return;
        }
    }
    EvqImage img;
    img.begin = begin;
    img.sample = evq_us();
    img.width = w;
    img.height = h;
    img.seq = ++serial;
    img.detail = detail;
    int segment = 0;
    size_t base = 0;
    for (unsigned j = 0; j < EVQ_ROWS; j++) {
        unsigned y = (2*j+1)*h/(2*EVQ_ROWS);
        for (unsigned i = 0; i < EVQ_COLS; i++) {
            unsigned x = (2*i+1)*w/(2*EVQ_COLS);
            size_t off = (size_t)y*pitch + 4*x;
            while (segment < count && off-base >= vec[segment].iov_len) {
                base += vec[segment++].iov_len;
            }
            if (segment >= count || !vec[segment].iov_base ||
                vec[segment].iov_len - (off-base) < 4) {
                fprintf(stderr, "EVQ incomplete desktop sample %u\n", img.seq);
                return;
            }
            const uint8_t *b = (const uint8_t *)vec[segment].iov_base + (off-base);
            img.rgb[j][i][0] = b[2];
            img.rgb[j][i][1] = b[1];
            img.rgb[j][i][2] = b[0];
        }
    }
    img.end = evq_us();
    if (write(fd, &img, sizeof(img)) != sizeof(img)) {
        failed = true;
        fprintf(stderr, "EVQ desktop write failed %u\n", img.seq);
    }
}

