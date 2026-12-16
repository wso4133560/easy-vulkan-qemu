/* SPDX-License-Identifier: MIT
 * Restricted to the lab's ETW reader. Only composition scheduling events
 * are exported. Retain neither payloads, object addresses nor raw handles.
 */
#ifndef EVQ_HANDOFF_EVENTS_H
#define EVQ_HANDOFF_EVENTS_H
static const GUID evq_win32k = {0x8c416c79,0xd49b,0x4f01,{0xa4,0x67,0xe5,0x6d,0x3a,0xa8,0x23,0x4c}};
static const GUID evq_dcomp = {0xc44219d0,0xf344,0x11df,{0xa5,0xe2,0xb3,0x07,0xdf,0xd7,0x20,0x85}};
static OnsetIds frame_ids = {TRUE,0,23,{6,7,8,9,10,11,12,13,14,15,16,59,60,63,64,65,
                                       157,158,194,195,196,202,323}};
static OnsetIds commit_ids = {TRUE,0,3,{25,40,41}};
static OnsetIds updates = {TRUE,0,3,{201,202,301}};

static ULONG enable_handoff(TRACEHANDLE session)
{
    ULONG rc = enable_ids(session,&dwm_core,0xa9,frame_ids);
    if (!rc) rc = enable_ids(session,&evq_dcomp,2,commit_ids);
    if (!rc) rc = enable_ids(session,&evq_win32k,0x1000,updates);
    return rc;
}

static BOOL event_allowed(const OnsetIds *ids, USHORT id)
{
    for (USHORT i=0; i<ids->count; ++i)
        if (ids->ids[i]==id) return TRUE;
    return FALSE;
}

static ULONGLONG bind_tag(ULONGLONG v)
{
    if (!v) return 0;
    v = (v ^ (v >> 30)) * 0xbf58476d1ce4e5b9ULL;
    v = (v ^ (v >> 27)) * 0x94d049bb133111ebULL;
    return v ^ (v >> 31);
}

static ULONGLONG field64(const BYTE *p)
{
    ULONGLONG v;
    memcpy(&v,p,sizeof(v));
    return v;
}
static DWORD field32(const BYTE *p)
{
    DWORD v;
    memcpy(&v,p,sizeof(v));
    return v;
}

/* Event layouts checked against the 64-bit manifest. Keep only header
 * timing for unknown layouts. Never infer identity from a nearby timestamp. */
static void handoff_record(const EVENT_RECORD *ev)
{
    const EVENT_HEADER *h = &ev->EventHeader;
    const USHORT id = h->EventDescriptor.Id, ver = h->EventDescriptor.Version;
    const BYTE *p = ev->UserData;
    USHORT n = ev->UserDataLength;
    const char *source;
    ULONGLONG key=0, count=0, surface=0;
    DWORD state=0, w=0, height=0, producer=0;
    if (IsEqualGUID(&h->ProviderId,&dwm_core) && event_allowed(&frame_ids,id)) {
        source="dwm";
        if (!ver && id==196 && n>=24) {
            key=bind_tag(field64(p));
            count=field64(p+8);
        } else if (!ver && id==323 && n==12) {
            key=bind_tag(field32(p));
            producer=field32(p+4);
            count=field32(p+8);
        } else if (!ver && id==64 && n==8) {
            state=field32(p);
            count=field32(p+4);
        }
    } else if (IsEqualGUID(&h->ProviderId,&evq_dcomp) && event_allowed(&commit_ids,id)) {
        source="commit";
        if (!ver && id==25 && n==20) {
            key=bind_tag(field32(p+8));
            count=field32(p+12);
            state=field32(p+16);
        }
    } else if (IsEqualGUID(&h->ProviderId,&evq_win32k) && event_allowed(&updates,id)) {
        source="update";
        if (ver==1 && id==201 && n==56) {
            count=field64(p+20);
            surface=bind_tag(field64(p+28));
            key=bind_tag(field64(p+36));
            w=field32(p+48);
            height=field32(p+52);
        } else if (ver==1 && id==301 && n==56) {
            count=field32(p+12);
            state=field32(p+24);
            surface=bind_tag(field64(p+36));
            key=bind_tag(field64(p+44));
        }
    } else if (IsEqualGUID(&h->ProviderId,&dxgi_runtime) &&
               (id==42 || id==43 || id==55 || id==56)) {
        source="dxgi";
    } else return;
    fprintf(external,"%lld,%s,%u,%u,%u,%lu,%lu,%u,%llu,%llu,%llu,%lu,%lu,%lu,%lu\n",
            h->TimeStamp.QuadPart,source,id,ver,h->EventDescriptor.Opcode,h->ProcessId,
            h->ThreadId,n,key,surface,count,state,w,height,producer);
    event_count++;
}
#endif
