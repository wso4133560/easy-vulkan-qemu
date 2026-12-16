"""Build private diagnostic modules and optionally a VNC test binary from an already configured QEMU tree.
Run in the matching build environment, never in a user's installed module directory.
"""
import argparse
import json
from pathlib import Path
import shlex
import shutil
import subprocess

def replace(s, old, new):
    if s.count(old) != 1:
        raise ValueError('unsupported QEMU source at '+old[:50])
    return s.replace(old, new)

def observe_virgl(s):
    s = replace(s, 'struct virtio_gpu_virgl_resource {', '''#include "observe.h"
struct virtio_gpu_virgl_resource {
    const struct iovec *probe_iov;
    uint32_t probe_count;
    bool probe_2d;''')
    s = replace(s, 'res->base.width = c2d.width;', 'res->probe_2d = true;\n    res->base.width = c2d.width;')
    s = replace(s, '''    if (ret != 0)
        virtio_gpu_cleanup_mapping_iov(g, res_iovs, res_niov);''',
    '''    if (ret != 0) {
        virtio_gpu_cleanup_mapping_iov(g, res_iovs, res_niov);
    } else {
        struct virtio_gpu_virgl_resource *r =
            virtio_gpu_virgl_find_resource(g, att_rb.resource_id);
        if (r && r->probe_2d) {
            r->probe_iov = res_iovs;
            r->probe_count = res_niov;
        }
    }''')
    s = replace(s, '    virgl_renderer_resource_detach_iov(detach_rb.resource_id,',
    '''    struct virtio_gpu_virgl_resource *r =
        virtio_gpu_virgl_find_resource(g, detach_rb.resource_id);
    if (r) {
        r->probe_iov = NULL;
        r->probe_count = 0;
    }
    virgl_renderer_resource_detach_iov(detach_rb.resource_id,''')
    return replace(s, '    virgl_renderer_transfer_write_iov(t2d.resource_id,',
    '''    if (g->parent_obj.conf.max_outputs &&
        g->parent_obj.scanout[0].resource_id == t2d.resource_id) {
        struct virtio_gpu_virgl_resource *r =
            virtio_gpu_virgl_find_resource(g, t2d.resource_id);
        if (r && r->probe_2d && r->probe_iov &&
            (r->base.format == VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM ||
             r->base.format == VIRTIO_GPU_FORMAT_B8G8R8A8_UNORM)) {
            evq_sample("/work/desktop-in.bin", evq_us(), r->base.width,
                r->base.height, 4*r->base.width, r->probe_iov, r->probe_count,
                t2d.resource_id);
        }
    }
    virgl_renderer_transfer_write_iov(t2d.resource_id,''')

def observe_egl(s):
    s = replace(s, 'static void egl_scanout_flush(', '#include "observe.h"\nstatic void egl_scanout_flush(')
    s = replace(s, '    assert(surface_format(edpy->ds) == PIXMAN_x8r8g8b8);',
                   '    uint64_t evq_begin = evq_us();\n    assert(surface_format(edpy->ds) == PIXMAN_x8r8g8b8);')
    return replace(s, '    egl_fb_read(edpy->ds, &edpy->blit_fb);',
    '''    egl_fb_read(edpy->ds, &edpy->blit_fb);
    struct iovec evq_ds = { .iov_base = surface_data(edpy->ds),
        .iov_len = (size_t)surface_stride(edpy->ds)*surface_height(edpy->ds) };
    evq_sample("/work/desktop-out.bin", evq_begin, surface_width(edpy->ds),
        surface_height(edpy->ds), surface_stride(edpy->ds), &evq_ds, 1, 0);''')

def observe_vnc(s):
    """One client only. Snapshot the actual job source before async encoding."""
    s=replace(s, 'static int vnc_update_client(VncState *vs, int has_dirty)\n{',
              '#include "observe.h"\nstatic int vnc_update_client(VncState *vs, int has_dirty)\n{')
    s=replace(s, '    vs->job_update = vs->update;\n    vs->update = VNC_STATE_UPDATE_NONE;\n    vnc_job_push(job);',
        '''    vs->job_update = vs->update;
    vs->update = VNC_STATE_UPDATE_NONE;
    if (n && pixman_image_get_format(vd->server) == PIXMAN_x8r8g8b8) {
        int pitch = pixman_image_get_stride(vd->server);
        struct iovec image = {
            .iov_base = pixman_image_get_data(vd->server),
            .iov_len = (size_t)pitch * height
        };
        evq_sample("/work/desktop-vnc.bin", evq_us(), width, height,
                   pitch, &image, 1, n);
    }
    vnc_job_push(job);''')
    # Separate explicit A/B switch. Never affect an ordinary or idle display.
    return replace(s, '    if (has_dirty && rects) {\n        vd->dcl.update_interval /= 2;',
        '''    const char *evq_observe = getenv("EVQ_DESKTOP_OBSERVE");
    if (evq_observe && !strcmp(evq_observe, "1") &&
        !access("/work/desktop.on", F_OK) && !access("/work/desktop.fast", F_OK)) {
        vd->dcl.update_interval = 12;
    } else if (has_dirty && rects) {
        vd->dcl.update_interval /= 2;''')



def pace_controls(s):
    """Lab-only, private -vnc socket. Order-reversed runs without a reboot."""
    return replace(s, '    int has_dirty, rects = 0;\n\n    if (QTAILQ_EMPTY(&vd->clients)) {',
        '''    int has_dirty, rects = 0;
    const char *lab = getenv("EVQ_VNC_MATRIX");
    if (lab && !strcmp(lab, "1")) {
        bool enabled = !access("/work/desktop.event", F_OK);
        bool bands = !access("/work/desktop.pack", F_OK);
        if (vd->pace.enabled != enabled || vd->pace.bands != bands) {
            vd->pace = (EvqVncPace){ .enabled = enabled, .bands = bands };
        }
    }

    if (QTAILQ_EMPTY(&vd->clients)) {''')


def compile_unit(db, build, source, name, dest):
    """Use the unit's original include path and compile flags, with private outputs."""
    entry, = (e for e in db if e['file'].endswith('/' + name))
    cc = shlex.split(entry['command'])
    cc[1:1] = ['-iquote', str(source.parent)]
    obj = Path(cc[cc.index('-o') + 1])
    target = dest.parent / obj.name
    for flag, path in [('-MQ', target), ('-MF', str(target) + '.d'),
                       ('-o', target), ('-c', dest)]:
        cc[cc.index(flag) + 1] = str(path)
    subprocess.run(cc, cwd=build, check=True)
    return obj, cc[0]


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    for name in ('src','build','out'):
        parser.add_argument(name,type=Path)
    parser.add_argument("--vnc",action="store_true",
                        help="also relink a lab-only x86_64 binary with a VNC job tap")
    parser.add_argument("--vnc-overlay",type=Path,
                        help="prepared ui directory with vnc.c, vnc.h and evq_vnc.h")
    parser.add_argument("--vnc-release",action="store_true",
                        help="relink VNC without test switches or probes")
    parser.add_argument("--nvcodec-include",type=Path,
                        help="directory containing ffnvcodec headers for an H.264 overlay")
    args=parser.parse_args()
    if args.vnc_release and (args.vnc or not args.vnc_overlay):
        parser.error("--vnc-release needs --vnc-overlay and excludes --vnc")
    if args.vnc_overlay and not (args.vnc or args.vnc_release):
        parser.error("--vnc-overlay needs --vnc or --vnc-release")
    h264 = bool(args.vnc_overlay and (args.vnc_overlay/"evq_h264.h").is_file())
    if h264 != bool(args.nvcodec_include):
        parser.error("--nvcodec-include and a prepared --h264 overlay must be used together")
    if h264 and not (args.nvcodec_include/"ffnvcodec/dynlink_loader.h").is_file():
        parser.error("missing ffnvcodec/dynlink_loader.h under --nvcodec-include")
    out=args.out.resolve()
    out.mkdir(exist_ok=False)
    if not args.vnc_release:
        shutil.copyfile(Path(__file__).with_name('observe.h'),out/'observe.h')
    db=json.loads((args.build/'compile_commands.json').read_text())
    units=[('hw/display/virtio-gpu-virgl.c','hw-display-virtio-gpu-gl.so',observe_virgl),
                        ('ui/egl-headless.c','ui-egl-headless.so',observe_egl)]
    if args.vnc_overlay:
        for header in ("vnc.h","evq_vnc.h"):
            shutil.copyfile(args.vnc_overlay/header, out/header)
    if h264:
        for name in ("evq_h264.h","evq_nvenc.c"):
            shutil.copyfile(args.vnc_overlay/name, out/name)
    flow = bool(args.vnc_overlay and (args.vnc_overlay/"evq_flow.h").is_file())
    if flow:
        for name in ("evq_flow.h", "evq_flow_rfb.inc", "vnc-jobs.c"):
            shutil.copyfile(args.vnc_overlay/name, out/name)
    if args.vnc_release:
        units=[('ui/vnc.c','qemu-system-x86_64',None)]
    gpu = bool(args.vnc_overlay and (args.vnc_overlay/"evq_gl.h").is_file())
    if gpu:
        if not (args.vnc_release and h264 and flow):
            parser.error("GL texture delivery requires H.264, flow and --vnc-release")
        for name in ("evq_gl.h", "evq_egl.inc", "evq_vnc_gl.inc", "evq_async.inc"):
            shutil.copyfile(args.vnc_overlay/name, out/name)
        units.append(('ui/egl-headless.c','ui-egl-headless.so',None))
    upload = gpu and (args.vnc_overlay / 'virtio-gpu-virgl.c').is_file()
    if upload and (args.vnc_overlay / "evq_scanout.h").is_file():
        shutil.copyfile(args.vnc_overlay / "evq_scanout.h", out / "evq_scanout.h")
    if upload:
        for name in ('evq_upload.h', 'evq_upload_gl.h'):
            shutil.copyfile(args.vnc_overlay / name, out / name)
        units.append(('hw/display/virtio-gpu-virgl.c', 'hw-display-virtio-gpu-gl.so', None))
    if args.vnc:
        units.append(('ui/vnc.c','qemu-system-x86_64',observe_vnc))
    for name,lib,fn in units:
        source=(args.src/name).resolve()
        dest=out/source.name
        original = source.read_text()
        if name == 'hw/display/virtio-gpu-virgl.c' and upload:
            original = (args.vnc_overlay / source.name).read_text()
        if name == 'ui/egl-headless.c' and gpu:
            original = (args.vnc_overlay/'egl-headless.c').read_text()
        if name == 'ui/vnc.c' and args.vnc_overlay:
            original = (args.vnc_overlay/'vnc.c').read_text()
            if not args.vnc_release:
                original = pace_controls(original)
        dest.write_text(fn(original) if fn else original)
        obj, compiler = compile_unit(db, args.build, source, name, dest)
        if name == 'ui/vnc.c':
            links=json.loads(subprocess.check_output(
                ['ninja','-t','compdb','-x','c_LINKER_RSP'],cwd=args.build,text=True))
            command,=[r['command'] for r in links if r['output']==lib]
        else:
            command=subprocess.check_output(['ninja','-t','commands',lib],
                                            cwd=args.build,text=True).strip().splitlines()[-1]
        link=shlex.split(command)
        link[link.index('-o')+1]=str(out/lib)
        link[link.index(str(obj))]=str(out/obj.name)
        if flow and name == 'ui/vnc.c':
            # Stamp the fence at the point a completed worker buffer is
            # merged. Reuse this unit's own flags, not those of vnc.c.
            jobs = 'ui/vnc-jobs.c'
            jo, _ = compile_unit(db, args.build, (args.src/jobs).resolve(),
                                 jobs, out/'vnc-jobs.c')
            link[link.index(str(jo))] = str(out/jo.name)
        if h264 and name == 'ui/vnc.c':
            # This standalone unit loads CUDA/NVENC on demand. It does not rely
            # on QEMU private structures or on a system-wide CUDA installation.
            codec=out/'evq_nvenc.o'
            subprocess.run([compiler,'-m64','-std=c11','-O2','-fPIC','-fvisibility=hidden',
                            '-Wall','-Wextra','-Werror','-isystem',str(args.nvcodec_include.resolve()),
                            '-c',str(out/'evq_nvenc.c'),'-o',str(codec)],cwd=args.build,check=True)
            link.extend([str(codec),'-ldl'])
        subprocess.run(link,cwd=args.build,check=True)
if __name__=='__main__':
    main()

