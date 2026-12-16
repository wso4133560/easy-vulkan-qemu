"""Apply lab-only instrumentation after pinned Triton source verification.

Instrument only the staged copy. Abort on even a one-site drift. Preserve
the before/after hashes for verification by the outer build.
"""
import hashlib
import json
from pathlib import Path
import sys


def sha(data):
    return hashlib.sha256(data).hexdigest()


def instrument(root):
    tr = root / "src/virtio/neptune/triton"
    manifest = {}
    def rewrite(name, replacements):
        path = tr / name
        original = path.read_bytes()
        text = original.decode()
        for anchor, new, count in replacements:
            if text.count(anchor) != count:
                raise ValueError(f"unexpected {name}: {anchor!r}")
            text = text.replace(anchor, new)
        path.write_bytes(text.encode())
        manifest[str(path.relative_to(root))] = [sha(original), sha(path.read_bytes())]
    rewrite("triton.h", [
        ("#include <d3d11_4.h>", '#include <d3d11_4.h>\n#include "evq_window_chain.h"', 1),
        ("    void *Av1Bindings;", """    void *Av1Bindings;
    volatile LONG evqOuterCount;
    EvqBoundImage evqPS[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT];""", 1),
        ("    UINT Av1Id;", "    UINT Av1Id;\n    ULONGLONG evqKey;", 1),
    ])
    rewrite("tritonResource.c", [
        ("    r->Av1Id = 0;", "    r->Av1Id = 0;\n    r->evqKey = 0;", 1),
        ('    TR_LOG_HOT("shared: exporter', '''    if (!primary && windowId) {
        r->evqKey = evq_chain_key(ax.OptionsShared.create_ctx_id, ax.OptionsShared.blob_id);
        EVQ_IMAGE_EVENT(EVQ_EXPORT, r, windowId, 0);
    }
    TR_LOG_HOT("shared: exporter''', 1),
        ("    r->IsOpened = FALSE;\n    r->Av1Bytes = NULL;", "    LONGLONG evqOpened = evq_tick();\n    r->IsOpened = FALSE;\n    r->Av1Bytes = NULL;", 1),
        ("    r->IsOpened  = TRUE;", """    r->IsOpened  = TRUE;
    r->evqKey = evq_chain_key(so->create_ctx_id, so->blob_id);
    EVQ_IMAGE_EVENT(EVQ_OPEN, r, 0, evqOpened);""", 1),
        ("    BOOL readback = evqCpuRead(d);", """    if (s->IsOpened) EVQ_IMAGE_EVENT(EVQ_COPY,s,0,0);
    BOOL readback = evqCpuRead(d);""", 3),
        ("                nextDesc = d;", """                if (spare->extent.width && InterlockedCompareExchange(&spare->submitted,0,0))
                    evq_chain_hold(&pD->evqOuterCount,d.Width,d.Height,windowId);
                nextDesc = d;""", 1),
        ("    /* Consumer: drop the transport-context", """    if (r->IsOpened) EVQ_IMAGE_EVENT(EVQ_CLOSE,r,0,0);
    /* Consumer: drop the transport-context""", 1),
    ])
    rewrite("tritonDxgi.c", [
        ('#include "evq_present_clock.h"', '#include "evq_present_clock.h"\n#include "evq_window_chain.inc"', 1),
        ('   HRESULT hr = tritonPresentSubmitCb(pD, &cb, evqStamp,producer);',
         '''   const LONGLONG evqBefore = src->evqKey ? evq_tick() : 0;
   HRESULT hr = tritonPresentSubmitCb(pD, &cb, evqStamp,producer);
   if (SUCCEEDED(hr))
      EVQ_IMAGE_EVENT(vgpuSrc ? EVQ_OTHER_BLT : EVQ_SUBMIT,src,0,evqBefore);''', 2),
        ("      D3DKMT_HANDLE   tmpAlloc  =", "      ULONGLONG evqOld = r0->evqKey;\n      D3DKMT_HANDLE   tmpAlloc  =", 1),
        ("         a->hKMAllocation = b->hKMAllocation;", "         a->evqKey = b->evqKey;\n         a->hKMAllocation = b->hKMAllocation;", 1),
        ("         last->hKMAllocation = tmpAlloc;", "         last->evqKey = evqOld;\n         last->hKMAllocation = tmpAlloc;", 1),
    ])
    bind = """        if ((k)==1) {
            EvqBoundImage image = {0};
            if (v && v->pSRV && v->pResource && v->pResource->IsOpened) {
                PTRITON_RESOURCE r = v->pResource;
                image = (EvqBoundImage){r->evqKey, r->Width, r->Height};
                EVQ_IMAGE_EVENT(EVQ_BIND,r,Start+i,0);
            }
            pD->evqPS[Start+i] = image;
        }
"""
    anchor = "        a[i] = v ? v->pSRV : NULL;"
    rewrite("tritonView.c", [(anchor, bind.replace("\n", " \\\n") + anchor, 1)])
    draw = """    for (UINT i=0; i<D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT; ++i) {
        const EvqBoundImage image = pD->evqPS[i];
        if (image.key) evq_chain_event(EVQ_DRAW,image.key,image.width,image.height,i,0);
    }
"""
    anchor = "    ID3D11DeviceContext1_Draw"
    rewrite("tritonState.c", [(anchor, draw + anchor, 7)])
    (root / "window-chain.json").write_text(json.dumps(manifest, indent=2)+"\n")


if __name__ == "__main__":
    instrument(Path(sys.argv[1]))
