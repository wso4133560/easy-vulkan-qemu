"""Verify a full EVQ_WINDOW_BLT=queue capture. Queue acceptance is not Present return."""
from collections import defaultdict
import argparse
import json
from pathlib import Path
import venus_timeline as vt


def analyze(events):
    phases={'frame-submit','frame-extent','frame-queued','frame-written','frame-fence',
            'frame-consumed','frame-return','frame-wake'}
    blocked={'frame-fallback','frame-route','error','blt-source','blt-fallback','slot-submit'}
    groups=defaultdict(dict)
    for event in events:
        name=event['stage']
        if name in blocked:
            raise ValueError(f'failed or mixed path: {name}')
        if name not in phases:
            continue
        key=tuple(event[k] for k in ('pid','session','seq','view'))
        if name in groups[key]:
            raise ValueError('duplicate handoff event')
        groups[key][name]=event
    if not groups:
        raise ValueError('missing kernel handoff')
    out=[]
    streams={}
    for (pid,stream,seq,n),g in sorted(groups.items(), key=lambda pair:min(e['start'] for e in pair[1].values())):
        if set(g)!=phases or not pid or not stream or not seq or not 0<n<=0x7ffffffe:
            raise ValueError('incomplete handoff')
        submit,shape,queued,fence,write,receipt,ret=(g['frame-'+s] for s in
            ['submit','extent','queued','fence','written','consumed','return'])
        if any(e['start']>e['end'] or not e['thread'] for e in g.values()):
            raise ValueError('negative interval')
        idx=submit['info']
        wake=g['frame-wake']
        if (wake['thread']!=submit['thread'] or wake['aux']!=1 or wake['info']!=idx
                or not max(queued['end'],write['end'])<=wake['start']<=wake['end']<=receipt['start']):
            raise ValueError('missing, premature or invalid notify')
        w,h=shape['info'],shape['aux']
        old,slot,width,height,released,previous_seq=streams.get((pid,stream),(0,idx,w,h,0,0))
        if (slot!=idx or idx not in range(3) or n!=old+1 or (width,height)!=(w,h)
                or w<=0 or h<=0 or max(w,h)>4096 or w*h>2097152 or submit['start']<released
                or seq<=previous_seq):
            raise ValueError('stale, resized or reused slot')
        if any(e['info']!=idx for e in (fence,write,receipt,queued,ret)):
            raise ValueError('cross-slot handoff')
        if (submit['aux']!=(2 if n==1 else 1) or receipt['aux'] not in (4,8) or
                any(e['aux']!=1 for e in (fence,write,queued,ret))):
            raise ValueError('failed submit, producer, consumption or DXGI return')
        if (any(e['thread']!=submit['thread'] for e in (shape,queued,receipt,ret)) or
                fence['thread']!=write['thread'] or write['thread']==ret['thread']):
            raise ValueError('wrong owner')
        if not (submit['end']<=shape['end']<=queued['start']<=queued['end']<=receipt['start']
                <=receipt['end']<=ret['start']<=ret['end']
                and shape['end']<=fence['start']==write['start']<=fence['end']<=write['end']<=receipt['end']):
            raise ValueError('invalid handoff order')
        streams[pid,stream]=(n,idx,w,h,ret['end'],seq)
        out.append(dict(pid=pid,stream=stream,index=idx,generation=n,seq=seq,width=w,height=h,
                        queued_before_write=queued['end']<write['end'],kernel_waited=receipt['aux']==8,
                        present_before_write=ret['end']<write['end'],receipt_wait_us=receipt['us'],
                        wake_us=wake['us'],producer_us=write['us'],submit_to_receipt_us=receipt['end']-submit['start']))
    return out


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('trace',type=Path)
    print(json.dumps(analyze(vt.events(parser.parse_args().trace.read_bytes()))))
