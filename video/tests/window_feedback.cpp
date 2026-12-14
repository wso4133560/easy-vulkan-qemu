#include "../guest/window_submit/evq_feedback_wait.h"
#include <cstdlib>

int main() {
    for (uint32_t n = 0; n < 65536; ++n) {
        const uint32_t original = 160u << (n % 8);
        if (evq_feedback_delay_us(false, n, original) != original) return EXIT_FAILURE;
        const auto d = evq_feedback_delay_us(true, n, original);
        if (d == 0 || d > original) return EXIT_FAILURE;
        if ((n < 16 || n >= 128) && d != original) return EXIT_FAILURE;
        if (n >= 16 && n < 64 && d != 64) return EXIT_FAILURE;
        if (n >= 64 && n < 128 && d != 160) return EXIT_FAILURE;
    }
    return evq_feedback_delay_us(true, 16, 32) == 32 ? EXIT_SUCCESS : EXIT_FAILURE;
}
