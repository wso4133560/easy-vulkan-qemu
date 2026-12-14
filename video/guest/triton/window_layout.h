#pragma once
/* Private to an unpublished texture. Neither the pointer nor this descriptor
 * is ever serialized to WDDM. Do not key row pitch by dimensions or format. */
struct evq_window_layout {
    void *owner;
    UINT64 pitch, offset;
    UINT work_id; /* diagnostic correlation only */
};

static inline BOOL evq_layout_matches(const struct evq_window_layout *v, const void *image)
{
    return v && image && v->owner == image && v->pitch != 0;
}

BOOL vgpuWindowPrepareLayout(void *texture, struct evq_window_layout *out);
