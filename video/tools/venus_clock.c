/* Cross-clock brackets for opt-in EVQAVT01 captures. Read only the event
 * area, never alter the recording or expose frame data. Run before arming.
 * The writer increments count, reads end QPC, and publishes kind (release).
 * A sample before the previous count load and a sample after the acquire
 * of kind therefore bound the corresponding QPC read. */
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <inttypes.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum { offset = 8192, end = 1 << 20, limit = (end-offset-16)/48 };
struct event { uint64_t start, stop; uint32_t kind, extra[7]; };
struct trace { char magic[8]; uint32_t count, lost; struct event raw[]; };
_Static_assert(sizeof(struct event) == 48, "unexpected trace ABI");

static uint64_t now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

int main(int argc, char **argv)
{
    if (argc != 5) return 2;
    const struct trace *log[4];
    for (int i=0; i<4; i++) {
        int fd = open(argv[i+1], O_RDONLY);
        struct stat st;
        if (fd < 0 || fstat(fd, &st) || st.st_size < end) return 3;
        const char *p = mmap(NULL, end, PROT_READ, MAP_SHARED, fd, 0);
        close(fd);
        if (p == MAP_FAILED) return 4;
        log[i] = (const struct trace *)(p + offset);
    }
    unsigned seen[4] = {0};
    uint64_t last[4] = {0};
    const uint64_t timeout = now() + UINT64_C(150000000000);
    int armed = 0;
    puts("bar,index,qpc_us,before_ns,after_ns");
    fflush(stdout);
    while (now() < timeout) {
        int live = 0;
        for (int i=0; i<4; i++) {
            const struct trace *l = log[i];
            if (memcmp(l->magic,"EVQAVT01",8)) continue;
            live++;
            uint64_t next = now();
            unsigned n = __atomic_load_n(&l->count, __ATOMIC_ACQUIRE);
            if (n > limit || n < seen[i] || l->lost) return 5;
            unsigned k=seen[i];
            while (k<n && __atomic_load_n(&l->raw[k].kind,__ATOMIC_ACQUIRE)) k++;
            uint64_t stop = now();
            for (unsigned j=seen[i]; j<k; j++) {
                if (last[i]) printf("%d,%u,%"PRIu64",%"PRIu64",%"PRIu64"\n",
                    i,j,l->raw[j].stop,last[i],stop);
            }
            seen[i]=k;
            if (k==n) last[i]=next;
        }
        if (armed && !live) return 0;
        armed |= live;
        struct timespec delay = {0, live ? 60000 : 1000000};
        nanosleep(&delay, NULL);
    }
    return 6;
}
