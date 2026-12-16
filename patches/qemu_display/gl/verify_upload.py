#!/usr/bin/env python3
"""Test the upload delta logic and actual GL/NVENC data path with two threads."""
import argparse
from pathlib import Path
import subprocess
import tempfile
import verify_pool

HERE = Path(__file__).resolve().parent
EXTRA = r'''
#include <sys/uio.h>
#include <stdlib.h>
#define g_free free
#include "evq_upload.h"
#include "evq_upload_gl.h"
static EvqUpload state;
static unsigned char source[W * H * 4], sample[W * H * 4];
static struct iovec vec[] = {{source, 15}, {source+15, 2162},
                             {source+2177, sizeof(source)-2177}};
static void update(int i)
{
    for (int j = 0; j < 8; j++) {
        if (i && !(((i-1) ^ i) & (1<<j))) {
            continue;
        }
        for (int k = 0; k < 2; k++) {
            int c = ((i >> j) & 1) ^ k;
            uint32_t x = j * W/8, y = k * H/2;
            for (unsigned row = y; row < y + H/2; row++) {
                for (unsigned col = x; col < x + W/8; col++) {
                    unsigned char *p = source + 4*(row*W+col);
                    p[0]=k*255; p[1]=(!c)*255; p[2]=c*255; p[3]=255;
                }
            }
            assert(evq_gather(&state, vec, 3, 4*(y*W+x), x, y, W/8, H/2));
        }
    }
}
'''
DRAW = r'''
        update(i);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 31);
        glPixelStorei(GL_UNPACK_SKIP_ROWS, 2);
        glPixelStorei(GL_UNPACK_SKIP_PIXELS, 4);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 8);
        assert(evq_upload_paint(&state, d.blit_fb.texture));
        GLint a;
        glGetIntegerv(GL_UNPACK_ROW_LENGTH, &a); assert(a==31);
        glGetIntegerv(GL_UNPACK_SKIP_ROWS, &a); assert(a==2);
        glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &a); assert(a==4);
        glGetIntegerv(GL_UNPACK_ALIGNMENT, &a); assert(a==8);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
        glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
        glReadPixels(0,0,W,H,GL_BGRA,GL_UNSIGNED_BYTE,sample);
        assert(!memcmp(source,sample,sizeof(source)));
'''
RETIRE = r'''
    egl_fb restored = {0};
    egl_fb_setup_new_tex(&restored,W,H);
    state.source=restored.texture;
    assert(state.uploads==181);
    evq_upload_release(&state);
    assert(!state.pixels && state.restores==1 && !state.errors);
    glReadPixels(0,0,W,H,GL_BGRA,GL_UNSIGNED_BYTE,sample);
    for (int y=0;y<H;y++) {
        assert(!memcmp(sample+y*W*4,source+(H-1-y)*W*4,W*4));
    }
    egl_fb_destroy(&restored);
'''

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('overlay', type=Path)
    parser.add_argument('--nvcodec-include', required=True, type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)
        executable = path/'transfer'
        subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror',
                        '-I', args.overlay, HERE/'upload-test.c', '-o', executable], check=True)
        subprocess.run([executable], check=True)
        s = verify_pool.HARNESS.replace('@TYPES@', EXTRA+'\n@TYPES@')
        s = s.replace('    pthread_t thread;', '''    state.w=W;
    state.h=H;
    state.pixels=malloc(sizeof(source));
    assert(state.pixels);
    pthread_t thread;''')
        s = s[:s.index('        glEnable(GL_SCISSOR_TEST);')] + DRAW + s[s.index('        if (DIRECT) {\n            d.direct.name'):]
        # The ordinary pool test overwrites the spare with black unconditionally.
        # Here the unmodified pixels of each texture must survive reuse.
        s = s.replace('        glClear(GL_COLOR_BUFFER_BIT);', '        /* keep previous pixels */')
        s = s.replace('    egl_fb_destroy(&d.blit_fb);', RETIRE+'\n    egl_fb_destroy(&d.blit_fb);')
        verify_pool.HARNESS = s
        for w, h in [(320, 192), (1024, 768)]:
            verify_pool.run(args.overlay, args.nvcodec_include, path, w, h, True)

if __name__ == '__main__':
    main()
