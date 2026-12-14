/* After a pixel-shader video draw, publish the command stream before DXGI
 * requests the back buffer. Only the DDI thread touches the immediate
 * context. Never speculate about the final contents of the render target. */
#ifndef EVQ_DDI_TEST
static BOOL CALLBACK evq_choose_video_submit(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    (void)once;
    (void)ctx;
    WCHAR value[4];
    *(BOOL *)param = GetEnvironmentVariableW(L"EVQ_VIDEO_SUBMIT", value, ARRAYSIZE(value)) == 1 &&
                     value[0] == L'1';
    return TRUE;
}

void vgpuAv1SubmitDraw(PTRITON_DEVICE dev)
{
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    static BOOL enabled;
    if (!InitOnceExecuteOnce(&once, evq_choose_video_submit, &enabled, NULL)) return;
    const UINT64 t = vgpuAv1TraceBegin();
    if (!enabled && !t) return;
    av1_slot *ps = (av1_slot *)dev->Av1Bindings + D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT;
    /* One submission at most for an observed binding change. A stale
     * unused binding can at worst cause an extra Flush, never stale pixels. */
    av1_reader *reader = NULL;
    for (UINT i = 0; i < D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT; ++i) {
        if (ps[i].reader && ps[i].fresh) {
            ps[i].fresh = FALSE;
            reader = ps[i].reader;
        }
    }
    if (!reader) return;
    if (enabled) ID3D11DeviceContext1_Flush(dev->pCtx1);
    vgpuAv1TraceEnd(t, 82, enabled, 0, reader->id, reader->width, reader->height);
}
#endif
