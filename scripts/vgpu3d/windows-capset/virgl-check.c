/* Probe the installed renderer via its public API, independently of QEMU. */
#include <stdint.h>
#include <stdio.h>
#include <virgl/virglrenderer.h>
#include <virgl/virgl-version.h>

static void fence(void *cookie, uint32_t value)
{
    (void)cookie;
    (void)value;
}

int main(int argc, char **argv)
{
    struct virgl_renderer_callbacks cb = {
        .version = VIRGL_RENDERER_CALLBACKS_VERSION,
        .write_fence = fence,
    };
    int flags = VIRGL_RENDERER_NO_VIRGL | VIRGL_RENDERER_VENUS;
    if (argc == 2 && argv[1][0] == 's') flags |= VIRGL_RENDERER_RENDER_SERVER;
    printf("headers=%d.%d.%d flags=0x%x\n", VIRGL_MAJOR_VERSION, VIRGL_MINOR_VERSION,
           VIRGL_MICRO_VERSION, flags);
    fflush(stdout);
    int rc = virgl_renderer_init(&cb, flags, &cb);
    printf("init=%d\n", rc);
    if (rc) return 2;
    uint32_t version = 0, size = 0;
    virgl_renderer_get_cap_set(4, &version, &size);
    printf("capset=4 version=%u size=%u\n", version, size);
    virgl_renderer_cleanup(&cb);
    return size ? 0 : 3;
}
