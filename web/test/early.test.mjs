import test from 'node:test';
import assert from 'node:assert/strict';
import {EventEmitter} from 'node:events';
import {adaptiveBridge} from '../adaptive/adaptive-bridge.mjs';
import {AdaptiveWindow, fence} from '../adaptive/adaptive-window.mjs';
import {update} from '../adaptive/source-framer.mjs';

const turn = () => new Promise(resolve=>setImmediate(resolve));

function link(options={}, delay=40) {
    let time=0;
    const sent=[],writes=[];
    const ws=Object.assign(new EventEmitter(),{
        readyState:1,bufferedAmount:0,send(b,flags,cb){sent.push(b);cb()},
        close(code,why){this.readyState=3;this.code=code;this.reason=why},
    });
    const vnc=Object.assign(new EventEmitter(),{writableLength:0,
        write(b,done){writes.push(b);done?.();return true},destroy(){this.destroyed=true}});
    const z=adaptiveBridge(ws,vnc,{direct:true,onDemand:true,
        now:()=>time,worker:()=>{throw new Error('unexpected-encoder')},...options});
    const init=Buffer.alloc(24);
    init.writeUInt16BE(1024);init.writeUInt16BE(768,2);init[4]=32;
    const version=Buffer.from('RFB 003.008\n');
    vnc.emit('data',version);
    function client(b){ws.emit('message',b,true)}
    time=delay;client(version);
    vnc.emit('data',Buffer.concat([Buffer.of(1,1,0,0,0,0), init, fence(1n)]));
    client(fence(1n,false));client(Buffer.of(150,1,0,0,0,0,4,0,3,0));
    function push(token,n,apply=null,reset=false,format=null) {
        const data=Buffer.alloc(n,8);
        const header=reset?Buffer.of(0,0,0,1,0x67,1,0,0,1,0x68,1,0,0,0,1,0x65):Buffer.of(0,0,1,0x61);
        (format||header).copy(data);
        const b=Buffer.concat([update(1024,768,n,reset),data,fence(token),apply??Buffer.alloc(0)]);
        vnc.emit('data',b.subarray(0,15));
        vnc.emit('data',b.subarray(15,b.length-2));
        vnc.emit('data',b.subarray(-2));
        const raw=sent.findLast(b=>b.length>41);
        assert.deepEqual(raw.subarray(24,-17),data);
        return fence(raw.readBigUInt64BE(raw.length-8),false);
    }
    const messages=()=>writes.filter(b=>b.length===25 && b.readUInt32BE(4)===0x80000000);
    return {z,vnc,ws,client,push,sent,writes,messages,at:t=>{time=t},stop:()=>z.finish('peer')};
}

function earlyWindow({greeting=42,rtt=110,original=40100,pressed=760,encoded=false}={}) {
    let time=0;
    const pace=new AdaptiveWindow(()=>time),set=t=>{ time=t; };
    pace.noteGreeting(greeting);
    const id=pace.sent(original,encoded);
    set(rtt);pace.feedback(fence(id,false));
    set(pressed);pace.input();
    return {pace,set};
}

test('an input after a large recent full screen can prepare but cannot itself switch',()=>{
    const {pace,set}=earlyWindow();
    assert.equal(pace.anticipateInput(),true);
    set(945);assert.equal(pace.earlyRate(200),0);
    set(952);assert.equal(pace.earlyRate(40100),0);
    set(967);const estimate=pace.earlyRate(13300);
    assert.ok(estimate>4800&&estimate<5300);
    pace.enterCompression(estimate);
    assert.equal(pace.bps,2800000);
    assert.equal(pace.originalBase,42);
    assert.equal(pace.earlyRate(14111),0);
});

test('no speculative compression on a fast path, slow viewer, missing greeting or old receipt',()=>{
    for(const cond of [{greeting:0},{rtt:77},{rtt:515},{original:7500},{pressed:145},{pressed:2800},{encoded:true}]){
        const {pace}=earlyWindow(cond);
        assert.equal(pace.anticipateInput(),false);
        assert.equal(pace.earlyRate(14000),0);
        assert.equal(pace.earlyRate(15000),0);
    }
});

test('isolated updates, small deltas, and late unrelated video do not trigger a handoff',()=>{
    for(const [gap,bytes] of [[16,4600],[88,14000],[1400,15000]]) {
        const {pace,set}=earlyWindow();
        assert.equal(pace.anticipateInput(),true);
        set(1000);assert.equal(pace.earlyRate(48400),0);
        set(1000+gap);assert.equal(pace.earlyRate(bytes),0);
    }
});

test('the first slow complete picture primes at most one context, with at most one reference decode',async()=>{
    for (const [enabled,delay,want] of [[true,110,1],[false,110,0],[true,49,0]]) {
        let created=0,closed=0,decoded=0;
        const worker=()=>{created++;return {decode(){decoded++},encode(){},close(){closed++}}};
        const l=link({earlyStart:enabled,worker});
        try{
            l.at(70);const f=l.push(2n,39500,null,true);await turn();
            assert.equal(created,0);
            l.at(70+delay);l.client(f);await turn();
            l.at(70+delay+4);l.client(f);await turn();
            assert.equal(created,want);
            assert.equal(l.z.summary().switches,0);
            assert.equal(l.z.summary().reencoded,0);
            assert.equal(decoded,want);assert.equal(l.z.summary().localAck,1);
            assert.equal(l.messages().length,0);
        } finally {l.stop()}
        assert.equal(closed,want);
    }
});

test('prefetch follows a genuine receipt only and primes the identical independent picture once',async()=>{
    let calls=0,decodeRow;
    const worker=()=>({decode(buf,row,cb){calls++;decodeRow=row;assert.equal(row.data,buf);cb()},close(){},encode(){}});
    const l=link({earlyStart:true,worker});
    try{
        l.at(70);const first=l.push(2n,39500,null,true);await turn();
        l.at(182);l.client(first);await turn();assert.equal(calls,1);
        l.at(850);l.client(Buffer.of(5,1,0,10,0,12));
        l.at(864);l.client(Buffer.of(5,0,0,10,0,12));await turn();
        assert.equal(calls,1);assert.equal(l.z.summary().primeRef,1);
        assert.equal(l.z.summary().localAck,1);
        assert.equal(l.z.summary().output,1);
        assert.equal(decodeRow.width,1024);assert.equal(decodeRow.height,768);
        assert.equal(decodeRow.reset,true);
    }finally{l.stop()}
});

test('duplicate or rejected receipt cannot retry a detached reference worker',async()=>{
    let closed=0,attempts=0;
    const worker=()=>({decode(){attempts++;throw Error('busy')},close(){closed++}});
    const l=link({earlyStart:true,worker});
    try{
        l.at(70);const f=l.push(2n,39500,null,true);await turn();
        l.at(186);l.client(f);
        l.at(190);l.client(f);
        l.at(780);l.client(Buffer.of(5,1,0,10,0,10));await turn();
        assert.equal(l.ws.readyState,1);assert.equal(attempts,1);
        assert.equal(l.z.summary().localAck,1);
        assert.equal(closed,1);
    }finally{l.stop()}
    assert.equal(closed,1);
});

test('old or out-of-order acknowledgements cannot prepare a replacement IDR', async () => {
    for (const stale of [true,false]) {
        let creates=0,decodes=0;
        const worker=()=>{ creates++;return {decode(b,h,cb){decodes++;cb()},close(){}} };
        const l=link({earlyStart:true,worker});
        try{
            l.at(70);const original=l.push(2n,39500,null,true);await turn();
            l.at(85);const newer=l.push(3n,40500,null,true);await turn();
            l.at(188);l.client(stale?original:newer);await turn();
            l.at(202);l.client(stale?newer:original);await turn();
            assert.equal(decodes,0);assert.equal(creates,0);
            assert.equal(l.z.summary().acks,2);
            assert.equal(l.z.summary().localAck,2);
            assert.equal(l.z.summary().switches,0);
        }finally{l.stop()}
    }
});

test('unretained large independent picture has no speculative relay',async()=>{
    let creates=0;
    const l=link({earlyStart:true,historyBytes:8,worker:()=>{creates++;return {close(){}}}});
    try{
        l.at(70);const f=l.push(2n,39500,null,true);await turn();
        l.at(184);l.client(f);await turn();
        assert.equal(creates,0);assert.equal(l.z.summary().direct,1);
    }finally{l.stop()}
});

test('a late decode completion cannot make a replacement reference ready',async()=>{
    let finish=null,closed=0;
    const l=link({earlyStart:true,worker:()=>({decode(b,h,cb){finish=cb},close(){closed++}})});
    try{
        l.at(70);const f=l.push(2n,39500,null,true);await turn();
        l.at(182);l.client(f);await turn();
        assert.equal(typeof finish,'function');
        l.at(193);l.push(3n,30000,null,true);await turn();
        finish();await turn();
        assert.equal(l.z.summary().primeReady,undefined);
        assert.equal(l.z.summary().reencoded,0);
    }finally{l.stop()}
    assert.equal(closed,1);
});

test('handoff skips exactly one completed reference in the same generation', async()=>{
    for (const mode of ['ready','busy','replaced']) {
        const decoded=[],keys=[];
        let awaiting;
        const worker=()=>({
            decode(b,h,cb){
                decoded.push([b.length,h.reset]);
                if(mode==='busy' && decoded.length===1)awaiting=cb;
                else cb();
            },
            encode(rate,cb,key){keys.push(key);cb(Buffer.of(0,0,1,0x65,6),true)},
            close(){}
        });
        const l=link({earlyStart:true,worker});
        try{
            l.at(70);const f=l.push(2n,39500,null,true);await turn();
            l.at(182);l.client(f);await turn();
            l.at(850);l.client(Buffer.of(5,1,0,10,0,10));
            l.at(866);l.client(Buffer.of(5,0,0,10,0,10));
            l.at(925);const second=l.push(3n,14230,null,mode==='replaced');await turn();
            const data=Buffer.alloc(14720,5);Buffer.of(0,0,1,0x61).copy(data);
            l.at(941);l.vnc.emit('data',Buffer.concat([update(1024,768,data.length,false),data,fence(4n)]));
            awaiting?.();
            l.at(988);l.client(second);
            await turn();await new Promise(r=>setTimeout(r,12));
            const s=l.z.summary();
            assert.equal(s.switches,1,mode);
            assert.equal(s.primeUsed||0,mode==='ready'?1:0);
            assert.deepEqual(decoded,[
                [39500,true],...(mode==='busy'?[[39500,true]]:[]),
                [14230,mode==='replaced'],[14720,false],
            ],mode);
            assert.deepEqual(keys,[true],mode);
            assert.equal(s.localAck,3);assert.equal(s.direct,2);
            assert.equal(s.reencoded,1);assert.equal(s.refresh,0);
            assert.equal(s.replayed,mode==='busy'?2:1);
        }finally{l.stop()}
    }
});

test('an already playing stream leaves initial credit handling alone even after the first receipt',async()=>{
    let created=0,closed=0,ref=[];
    const worker=()=>{created++;return {
        decode(b,row,cb){ref.push(b.length);cb()},encode(){},close(){closed++}
    }};
    const l=link({earlyStart:true,worker});
    try{
        l.at(70);const f=l.push(2n,39500,null,true);await turn();
        l.at(86);l.push(3n,15625);await turn();
        l.at(102);l.push(4n,15625);await turn();
        l.at(176);l.client(f);await turn();
        l.at(190);l.client(f);await turn();
        assert.equal(created,0);
        assert.deepEqual(ref,[]);
        assert.equal(l.z.summary().primeRef||0,0);
        assert.equal(l.z.summary().direct,3);
    }finally{l.stop()}
    assert.equal(closed,0);
});

function nvAnchor(changed=0){
    return Buffer.of(0,0,0,1,0x67,0x64,0,32,172,3,22,12,18,49,
        0,0,0,1,0x68,235,143,44+changed,0,0,0,1,0x65,184,8,9);
}
test('replacement IDR still decodes once. Only a ready NVDEC with the same parameter sets stays open',async()=>{
    for(const kind of ['same','pps','sps','pending','extra','corrupt']){
        let later;
        const log=[],encoded=[];
        const worker=()=>({
            decode(b,h,cb){
                log.push([b.length,h.reset]);
                if(kind==='pending'&&log.length===1)later=cb;
                else cb();
            },encode(rate,cb,key){encoded.push(key);cb(Buffer.of(0,0,1,0x65,6),true)},
            close(){}
        });
        const l=link({earlyStart:true,worker});
        try{
            l.at(70);const f=l.push(2n,39500,null,true,nvAnchor());await turn();
            l.at(182);l.client(f);await turn();
            l.at(850);l.client(Buffer.of(5,1,0,10,0,10));
            l.at(866);l.client(Buffer.of(5,0,0,10,0,10));
            let other=nvAnchor(kind==='pps'?1:0);
            other[other.length-1]=18;
            if(kind==='sps')other[10]^=1;
            if(kind==='extra')other=Buffer.concat([other,Buffer.of(0,0,1,0x61)]);
            if(kind==='corrupt')other[26]|=128;
            l.at(925);const b=l.push(3n,14701,null,true,other);await turn();
            const data=Buffer.alloc(14720,5);Buffer.of(0,0,1,0x61).copy(data);
            l.at(941);l.vnc.emit('data',Buffer.concat([update(1024,768,data.length,false),data,fence(4n)]));
            later?.();l.at(988);l.client(b);
            await turn();await new Promise(r=>setTimeout(r,12));
            const s=l.z.summary();
            assert.equal(s.switches,1,kind);assert.equal(s.primeUsed||0,0);
            assert.deepEqual(log,[[39500,true],[14701,kind!=='same'],[14720,false]],kind);
            assert.deepEqual(encoded,[true],kind);assert.equal(s.sameDecoder||0,kind==='same'?1:0,kind);
            assert.equal(s.localAck,3);assert.equal(s.direct,2);assert.equal(s.reencoded,1);
        }finally{l.stop()}
    }
});

test('only a confirmed exact duplicate can fold into the next independent display',async()=>{
    for(const mode of ['fast','half-period','alone','late','resize','force-between','multi','odd-next','subscription-end','smaller','changed','forced','closed','bad-anchor','two-updates']){
        const decoded=[],keys=[];
        const worker=()=>({
            decode(data,row,done){decoded.push([data.length,row.reset]);done()},
            encode(rate,done,key){keys.push(key);done(Buffer.of(0,0,1,0x65,6),true)},close(){}
        });
        const l=link({worker,earlyStart:true});
        try{
            const first=nvAnchor();
            if(mode==='bad-anchor')first[4]|=128;
            l.at(70);const f=l.push(2n,39500,null,true,first);await turn();
            l.at(182);l.client(f);await turn();
            l.at(850);l.client(Buffer.of(5,1,0,10,0,10));
            l.at(866);l.client(Buffer.of(5,0,0,10,0,10));
            if(mode==='forced')l.client(Buffer.of(3,0,0,0,0,0,4,0,3,0));
            const d=Buffer.alloc(39500,8);first.copy(d);
            if(mode==='changed')d[d.length-1]^=1;
            const send=(id,data,intra)=>l.vnc.emit('data',Buffer.concat([update(1024,768,data.length,intra),data,fence(id)]));
            l.at(935);send(3n,d,true);
            if(['changed','forced','bad-anchor'].includes(mode)){
                assert.equal(l.z.summary().direct,2,mode);
                assert.deepEqual(l.sent.findLast(b=>b.length>41).subarray(24,-17),d);
                continue;
            }
            assert.equal(l.z.summary().direct,1,mode);
            assert.equal(l.z.summary().localAck,1,mode);
            if(mode==='closed'){
                const sent=l.sent.length;l.stop();await new Promise(r=>setTimeout(r,25));
                assert.equal(l.sent.length,sent);continue;
            }
            if(mode==='fast') {
                const count=l.writes.length;
                l.client(Buffer.of(4,1,0,0,0,0,0,65));
                assert.equal(l.writes[count][0],4);
            }
            if(['resize','force-between','subscription-end'].includes(mode)){
                if(mode==='resize'){
                    const b=Buffer.alloc(16);
                    b.writeUInt16BE(1,2);
                    b.writeUInt16BE(800,8);
                    b.writeUInt16BE(600,10);
                    b.writeInt32BE(-223,12);
                    l.vnc.emit('data',b);
                    assert.ok(l.sent.at(-1).equals(b));
                    assert.deepEqual(l.sent.at(-2).subarray(24,-17),d);
                }else if(mode==='force-between')l.client(Buffer.of(3,0,0,0,0,0,4,0,3,0));
                else l.client(Buffer.of(150,0,0,0,0,0,4,0,3,0));
                await turn();
                const info=l.z.summary();
                assert.equal(info.direct,2,mode);
                assert.equal(info.localAck,2,mode);
                assert.equal(info.folded||0,0,mode);
                continue;
            }
            if(mode==='two-updates'){
                l.at(938);send(4n,d,true);
                assert.equal(l.z.summary().folded||0,0);
                assert.ok(l.z.summary().direct>=2);
                continue;
            }
            if(mode!=='alone'){
                const next=Buffer.alloc(mode==='smaller'?1700:14720,5);
                Buffer.of(0,0,0,1,0x41).copy(next);
                if(mode==='multi')Buffer.of(0,0,1,0x61).copy(next,800);
                if(mode==='odd-next')next[4]=0x43;
                l.at(mode==='late'?956:mode==='half-period'?948:939);send(4n,next,false);
            }
            await turn();await new Promise(r=>setTimeout(r,28));
            // Expiry publishes the frame. Credit is returned in the next check phase.
            await turn();
            const info=l.z.summary();
            const folded=mode==='fast'||mode==='half-period';
            assert.equal(info.folded||0,folded?1:0,mode);
            assert.equal(info.direct,mode==='smaller'?3:folded?1:2,mode);
            if(folded){
                assert.deepEqual(decoded,[[39500,true],[39500,false],[14720,false]]);
                assert.deepEqual(keys,[true]);assert.equal(info.reencoded,1);
                assert.equal(info.localAck,3);
            }else if(mode==='alone'){
                assert.equal(info.localAck,2);assert.equal(info.reencoded,0);
                assert.deepEqual(l.sent.findLast(b=>b.length>41).subarray(24,-17),d);
            }
        }finally{l.stop()}
    }
});

test('constrained first refresh is encoded before the successor, never folded',async()=>{
    for(const mode of ['interval','pair','pressure','later','refresh','no-room','superseded','no-reset','key','different','closed','other']){
        const ops=[],deferred=[],rates=[];
        const worker=()=>({
            decode(d,h,done){
                ops.push(['d',d.at(-1),h.reset]);
                if(ops.length===2)deferred.push(done);else done();
            },
            encode(rate,done,key){rates.push(rate);ops.push(['e',key]);done(Buffer.of(0,0,0,1,key?0x65:0x41,8),key)},
            close(){}
        });
        const l=link({worker,earlyStart:true,historyBytes:mode==='no-room'?39500:undefined});
        try{
            const base=nvAnchor(),orig=Buffer.alloc(39500,8);base.copy(orig);
            l.at(70);const f=l.push(2n,39500,null,true,base);await turn();
            l.at(mode==='pressure'?184:327);l.client(f);await turn();
            l.at(850);l.client(Buffer.of(5,1,0,10,0,10));l.at(866);l.client(Buffer.of(5,0,0,10,0,10));
            if(mode==='refresh')l.client(Buffer.of(3,0,0,0,0,0,4,0,3,0));
            const changed=Buffer.alloc(39504,7);base.copy(changed);
            if(mode==='different')changed[7]^=1;
            const next=Buffer.alloc(19991,5);Buffer.of(0,0,0,1,0x41).copy(next);
            const send=(id,d,reset)=>l.vnc.emit('data',Buffer.concat([update(1024,768,d.length,reset),d,fence(id)]));
            l.at(935);send(3n,changed,mode!=='no-reset');
            if(['pressure','refresh','no-room','no-reset','different'].includes(mode)){
                assert.equal(l.z.summary().direct,2,mode);
                assert.deepEqual(l.sent.findLast(b=>b.length>41).subarray(24,-17),changed,mode);
                continue;
            }
            assert.equal(l.z.summary().direct,1,mode);
            assert.equal(l.z.summary().localAck,1,mode);
            if(mode==='key'){
                const n=l.writes.length;l.client(Buffer.of(4,1,0,0,0,0,0,65));
                assert.equal(l.writes[n][0],4);
            }
            if(mode==='other')l.vnc.emit('data',Buffer.of(2));
            if(mode==='later'||mode==='other'){
                await new Promise(r=>setTimeout(r,26));
                assert.equal(l.z.summary().direct,2);
                assert.deepEqual(l.sent.findLast(b=>b.length>41).subarray(24,-17),changed);
                continue;
            }
            l.at(mode==='interval'?945:937);send(4n,next,false);
            assert.equal(l.z.summary().localAck,1,mode);
            assert.equal(deferred.length,1,mode);
            if(mode==='closed'){
                l.stop();const count=l.sent.length;
                deferred.pop()();await turn();assert.equal(l.sent.length,count);continue;
            }
            if(mode==='superseded'){
                const b=Buffer.alloc(16);b.writeUInt16BE(1,2);b.writeUInt16BE(800,8);b.writeUInt16BE(600,10);
                b.writeInt32BE(-223,12);l.vnc.emit('data',b);
                deferred.pop()();await turn();
                assert.equal(l.z.summary().reencoded,0);
                assert.equal(l.z.summary().localAck,3);
                continue;
            }
            deferred.pop()();await turn();
            assert.deepEqual(ops.slice(0,4),[['d',8,true],['d',7,false],['e',true],['d',5,false]]);
            const info=l.z.summary();
            assert.equal(info.direct,1);
            assert.equal(info.reencoded,1);
            assert.equal(info.folded||0,0);
            assert.equal(info.localAck,3);
            assert.equal(info.transcodedLead,1);
            assert.ok(rates[0]>Math.round(920000*30/58));
            assert.ok(rates[0]<=Math.round(920000*30/58*1.35));
            assert.ok(rates[0]<=Math.round((39500+41)*8/213 * 820*30/58));
        }finally{l.stop()}
    }
});

test('one fresh start may use a bounded fraction of the estimate with all its bytes charged',()=>{
    let t=250;
    const w=new AdaptiveWindow(()=>t);
    w.enterCompression(1500);
    assert.equal(w.bps,920000);
    const rate=w.openingRate(1500);
    assert.equal(rate,1230000);
    assert.equal(w.openingRate(2300),1242000);
    assert.equal(w.openingRate(900),w.bps);
    w.base=40;
    const limit=w.byteLimit;
    const token=w.sent(8200,true,rate);
    assert.equal(w.bytes,8200);
    assert.equal(w.bps,920000);
    assert.equal(w.byteLimit,limit);
    assert.equal(w.encoderRate,Math.round(920000*30/58));
    assert.ok(Math.abs(w.next-(t+8200*8000/1230000-3))<.01);
    assert.equal(w.openingRate(1500),w.bps);
    t=w.next+1;
    w.sent(4000,true);
    assert.equal(w.next,t+4000*8000/w.bps-3);
    assert.equal(w.bytes,12200);
    assert.ok(w.flight.has(token));
    assert.equal(w.wait(t,0),20);
});

test('a drained direct stream can refine the entry rate while its decoder is still opening',async()=>{
    for (const mode of ['legacy','ordinary','duplicate','slow','bunched']) {
        let release;
        const rates=[];
        const worker=()=>({
            decode(data,row,done){assert(!release);release=done},
            encode(rate,done,key){rates.push(rate);done(Buffer.of(0,0,0,1,0x65,1),true)},
            close(){},
        });
        const l=link({earlyStart:mode!=='legacy',worker});
        let token=2n;
        const send=async(t,n,reset=false)=>{
            l.at(t);const receipt=l.push(token++,n,null,reset);await turn();
            return receipt;
        };
        try {
            // Good original path with sufficient samples to enter at 2.8 Mbit/s.
            for(let i=0;i<16;i++){
                const t=100+i*48;
                const ack=await send(t,49000,i===0);
                l.at(t+41);l.client(ack);await turn();
            }
            const a=await send(1000,14800);
            const b=await send(1016,14900);
            const c=await send(1032,14900);
            l.at(1119);l.client(a);await turn();
            const d=await send(1122,18700);
            l.at(1199);l.client(b);await turn();
            // This IDR can rebuild the stream directly, but GPU work is not done.
            l.at(1201);
            const body=Buffer.alloc(39000,8);
            nvAnchor().copy(body);
            l.vnc.emit('data',Buffer.concat([update(1024,768,body.length,true),body,fence(token++)]));
            await turn();
            assert.equal(typeof release,'function');
            l.at(1279);l.client(c);await turn();
            const drained=mode==='bunched'?1282:1379;
            l.at(drained);l.client(d);
            if(mode==='duplicate')l.client(d);
            assert.equal(rates.length,0);
            l.at(drained+(mode==='ordinary'?10:194));release();
            await new Promise(resolve=>setTimeout(resolve,8));
            const expected=mode==='legacy'||mode==='bunched'?1400000:610000;
            assert.deepEqual(rates,[expected],mode);
            const s=l.z.summary();
            assert.equal(s.acks,20);assert.equal(s.reencoded,1);
            assert.equal(s.switches,1);assert.equal(s.localAck,21);
            assert.equal(s.entryKbps,expected===610000?1220:undefined);
        } finally {l.stop()}
    }
});

test('return checks the independent picture size only when actually leaving the relay',()=>{
    function nearRaw({index=11,limit=3820000,base=46,old=45,rtt=52.54,bytes=8121}={}){
        const w=new AdaptiveWindow(()=>1500);
        Object.assign(w,{index,base,originalBase:old,budget:limit,measured:true,rtt,good:25,
            lastAck:1500,lastChange:600,probeAt:8300});
        w.recent=Array.from({length:25},(_,i)=>({t:1500-(24-i)*17,encoded:true,rtt,bytes}));
        return w;
    }
    const limited=nearRaw();
    assert.ok(limited.mayReturn());
    assert.ok(limited.mayReturn(15000));
    assert.equal(limited.mayReturn(45377),false);
    assert.deepEqual([limited.budget,limited.index,limited.flight.size,limited.probeAt],[3820000,11,0,8300]);
    // Old cap persists despite current feedback indicating ample room.
    const clear=nearRaw({index:12,limit:5010000,base:38.67,old:39.55,rtt:41.57,bytes:10589});
    assert.ok(clear.mayReturn(48000));
    clear.recent[20].encoded=false;
    assert.equal(clear.mayReturn(48000),false);
    const noBase=nearRaw({old:0});
    assert.equal(noBase.mayReturn(48000),false);
    noBase.budget=Infinity;assert.ok(noBase.mayReturn(48000));
    // Without a cap the ordinary high-tier probe remains free to advance.
    const busy=nearRaw({limit:Infinity,rtt:54.5,bytes:9500});
    assert.ok(busy.atOriginalDelay());assert.ok(busy.mayReturn());
    assert.equal(busy.mayReturn(45377),false);
    const exact=nearRaw({rtt:50,bytes:9000});
    assert.ok(exact.mayReturn(60000));
    assert.equal(exact.mayReturn(60001),false);
    const sparse=nearRaw({old:41,rtt:43,bytes:7000});
    sparse.recent=sparse.recent.slice(-8);
    assert.ok(sparse.mayReturn(32000));
    sparse.lastAck=1379;assert.equal(sparse.mayReturn(32000),false);
    sparse.lastAck=1500;sparse.resetFloor=true;
    assert.equal(sparse.mayReturn(32000),false);
});

function threeOutstanding({base=44, step=21, span=59, size=15000, encoded=false, count=12, shift=0}={}) {
    let t=0;const pace=new AdaptiveWindow(()=>t), queue=[];
    if(base)pace.noteGreeting(base);
    for(let i=0;i<count+3;i++){
        t=i*step;
        queue.push(pace.sent(size,encoded));
        if(queue.length===3 && i<count+2){
            t=(i-2)*step+span;
            assert.ok(pace.feedback(fence(queue.shift(),false)));
        }
    }
    t+=shift;
    assert.equal(pace.flight.size,3);
    return pace;
}
test('admit at most one extra original under repeated window pressure and light queueing',()=>{
    const pace=threeOutstanding();
    const flight=[...pace.flight], usage=pace.bytes;
    assert.equal(pace.canFillOriginal(2,0),true);
    assert.equal(pace.canFillOriginal(1,0),false);
    assert.equal(pace.canFillOriginal(2,65537),false);
    assert.equal(pace.bytes,usage);
    assert.deepEqual([...pace.flight],flight);
    pace.sent(6000);
    assert.equal(pace.canFillOriginal(2,0),false);
});
test('old samples, high pressure, compressed frames and thin sources never borrow a slot',()=>{
    for(const options of [
       {base:0},{step:29,span:80},{step:22,span:63},{step:21,span:62,size:29100},
       {shift:55},{encoded:true},{count:7},{base:78,span:84,step:30},
    ]) assert.equal(threeOutstanding(options).canFillOriginal(2,0),false,JSON.stringify(options));
    const pace=threeOutstanding();
    for(const item of pace.recent.slice(-4))item.full=false;
    assert.equal(pace.canFillOriginal(2,0),false);
});

test('only the enabled gateway releases one real held ticket and returns to the ordinary drain',async()=>{
 for(const enabled of [false,true]) {
    const l=link({earlyStart:enabled},44),a=[];
    try {
      const emit=async j=>{
         l.at(80+21*j-(j===10?5:0));
         a.push(l.push(BigInt(2+j),15000,null,j===0));
         await turn();
      };
      await emit(0);await emit(1);
      for(let i=0;i<8;i++) {
        await emit(i+2);
        if(i===7)await emit(10);
        l.at(80+21*i+59);l.client(a[i]);
        await turn();
      }
      const mid=l.z.summary();
      assert.equal(mid.pending,3);
      assert.equal(mid.fourth||0,enabled?1:0);
      assert.equal(mid.localAck,enabled?10:9);
      assert.equal(mid.peak,4);
      for(let i=8;i<11;i++){
        l.at(80+21*i+59);l.client(a[i]);await turn();
      }
      const end=l.z.summary();
      assert.equal(end.pending,0);assert.equal(end.localAck,11);
      assert.equal(end.output,11);assert.equal(end.acks,11);
      assert.equal(end.switches,0);
    } finally { l.stop() }
 }
});

test('the wire estimate can prepare just below the highest tier including its startup reserve',()=>{
    const {pace,set}=earlyWindow({greeting:44,rtt:92,original:40000});
    assert.equal(pace.anticipateInput(),true);
    set(983);assert.equal(pace.earlyRate(40100),0);
    set(998);const measured=pace.earlyRate(22500);
    assert.ok(measured>7100 && measured<7400);
    pace.enterCompression(measured);
    assert.equal(pace.bps,2800000);
    assert.equal(pace.flight.size,0);
    for(const opts of [
        {greeting:44,rtt:86,original:40000},
        {greeting:44,rtt:87,original:41600},
        {greeting:44,rtt:95,original:112000},
    ]) assert.equal(earlyWindow(opts).pace.anticipateInput(),false);
});
test('extra preparation headroom cannot force a switch for small moving rectangles',()=>{
    const {pace,set}=earlyWindow({greeting:44,rtt:92,original:40000});
    assert.equal(pace.anticipateInput(),true);
    set(984);assert.equal(pace.earlyRate(41000),0);
    set(995);assert.equal(pace.earlyRate(14000),0);
    set(1010);assert.equal(pace.earlyRate(14500),0);
});

async function fourthThenSofter() {
    let workers=0;
    const l=link({earlyStart:true,worker:()=>{
        workers++;
        return {decode(b,h,done){done()},encode(bps,done){done(Buffer.alloc(640),true)},close(){}};
    }},44);
    const a=[];
    async function emit(j) {
        l.at(80+21*j-(j===10?5:0));
        a.push(l.push(BigInt(2+j),8000+j,null,j===0));await turn();
    }
    try {
        await emit(0);await emit(1);
        for(let i=0;i<8;i++){
            await emit(i+2);if(i===7)await emit(10);
            l.at(80+21*i+59);l.client(a[i]);await turn();
        }
        assert.equal(l.z.summary().fourth,1);
        const slow=async i=>{
            l.at(80+21*i+62);l.client(a[i]);await turn();await emit(i+3);
        };
        return {l,a,slow,count:()=>workers};
    }catch(e){l.stop();throw e}
}

test('do not open a new GPU context on mixed spare and pressure evidence in the same short window',async()=>{
    const {l,slow,count}=await fourthThenSofter();
    try {
        for(let i=8;i<23;i++)await slow(i);
        const p=l.z.summary();
        assert.equal(p.direct,26);
        assert.equal(p.switches,0);assert.equal(p.output,26);
        assert.equal(p.prepared,0);assert.equal(count(),0);
        assert.ok(p.heldWarm>0);
        for(let i=23;i<29;i++)await slow(i);
        assert.equal(l.z.summary().prepared,1);
        assert.equal(count(),1);
    }finally{l.stop()}
});

test('an observed hard stall still admits the very next frame even with a recent spare delivery',async()=>{
    const {l,count}=await fourthThenSofter();
    try {
        l.at(472);
        const delta=Buffer.alloc(6000,8);Buffer.of(0,0,1,0x61).copy(delta);
        l.vnc.emit('data',Buffer.concat([update(1024,768,6000,false),delta,fence(13n)]));
        await turn();
        const result=l.z.summary();
        assert.equal(result.switches,1);assert.equal(result.prepared,0);
        assert.equal(result.replayed,11);assert.equal(result.pending,3);
        assert.equal(count(),1);
    }finally{l.stop()}
});

test('a brief earlier spare slot does not suppress preparation after a quarter of the cadence is lost',async()=>{
    const {l,a,count}=await fourthThenSofter();
    try {
        // Three outstanding originals, then accept only one per 24 ms.
        // The most recent 350 ms fall below 45 Hz while the earlier fourth
        // slot is still inside the same window. Do not switch on this alone.
        for(let i=8;i<=18;i++){
            const at=310+(i-8)*24;
            l.at(at);l.client(a[i]);await turn();
            l.at(at+1);
            a.push(l.push(BigInt(i+5),8000+i+3));await turn();
        }
        const p=l.z.summary();
        assert.equal(p.switches,0);
        assert.equal(p.direct,a.length);
        assert.equal(p.prepared,1);
        assert.equal(count(),1);
        assert.equal(p.fourth,1);
        assert.ok(p.peak<=4 && p.maxPending<=4);
    }finally{l.stop()}
});
test('a marginal 45 Hz sample still waits. A lower rate needs the usual pressure evidence too',()=>{
    let now=440;
    const a=new AdaptiveWindow(()=>now);
    a.measured=true;a.noteGreeting(44);a.rtt=68;a.lastAck=now;
    a.recent=Array.from({length:19},(_,i)=>({t:now+(i-18)*400/18,rtt:68,full:true,encoded:false}));
    assert.equal(a.rawLimited(395),true);
    assert.equal(a.rawLimited(395,45),false);
    a.recent[0].t-=1;
    assert.equal(a.rawLimited(395,45),true);
    a.recent[8].encoded=true;
    assert.equal(a.rawLimited(395,45),false);
    a.recent[8].encoded=false;
    for(let i=14;i<19;++i)a.recent[i].full=false;
    assert.equal(a.rawLimited(395,45),false);
    now+=100;
    assert.equal(a.rawLimited(395,45),false);
});

async function limitedPath({on=true,delay=true,options={},anchor=null}={}) {
    const pairs=[],pending=[],returned=[]; let closed=0;
    const l=link({earlyStart:on,worker:()=>({
        decode(data,h,done) {
            pairs.push([data.length,Boolean(h.reset)]);
            if (delay)pending.push(done);
            else done();
        },
        encode(bps,done){done(Buffer.alloc(640),true)},
        close(){closed++},
    }),...options},40);
    async function frame(i,ack=true,key=false,size=8000+i,time) {
        const t=time??(80+i*21);
        l.at(t);
        const data=Buffer.alloc(size,8);
        if (key || i===0)Buffer.of(0,0,0,1,0x67,1,0,0,1,0x68,1,0,0,0,1,0x65).copy(data);
        else Buffer.of(0,0,1,0x61).copy(data);
        if(anchor && !i)anchor.copy(data);
        const before=l.sent.length;
        l.vnc.emit('data',Buffer.concat([update(1024,768,size,key||i===0),data,fence(BigInt(i+2))]));
        const raw=l.sent.slice(before).find(b=>b.length>41);
        if(raw) {
            assert.deepEqual(raw.subarray(24,-17),data);
            returned.push(fence(raw.readBigUInt64BE(raw.length-8),false));
        }
        await turn();
        if(i>=2&&ack&&returned[i-2]){
            l.at(t+20);l.client(returned[i-2]);await turn();
        }
    }
    function release(){assert.ok(pending.length);pending.shift()()}
    try{
        let at=0;
        for(;at<46;at++){
            await frame(at);
            const x=l.z.summary();
            if (x.switches || x.bridged)break;
        }
        return {l,pairs,pending,returned,frame,at,release,closed:()=>closed};
    } catch(e) {l.stop();throw e}
}

test('keep the existing three-credit stream alive while the committed decoder catches up',async()=>{
    const {l,pairs,pending,at,frame,release}=await limitedPath();
    try {
        assert.equal(at,34);
        assert.equal(l.z.summary().switches,0);
        assert.deepEqual(pairs,[[8000,true]]);
        assert.equal(pending.length,1);
        const keyboard=Buffer.of(4,1,0,0,0,0,0,65);
        l.client(keyboard);
        assert.deepEqual(l.writes.at(-1),keyboard);
        for(let i=35;i<38;i++)await frame(i);
        const p=l.z.summary();
        assert.equal(p.bridged,4);assert.equal(p.output,38);
        assert.equal(p.pending,2);assert.equal(p.peak,3);
        assert.equal(p.acks,36);assert.equal(p.reencoded,0);
        while(pending.length)release();
        assert.equal(pairs.length,34);
        await frame(38);
        assert.equal(l.z.summary().switches,1);
        while(pending.length)release();
        assert.deepEqual(pairs,Array.from({length:39},(_,i)=>[8000+i,i===0]));
        assert.equal(l.z.summary().usedWarm,34);
        assert.equal(l.z.summary().replayed,4);
        assert.equal(l.z.summary().refresh,0);
        assert.equal(l.z.summary().localAck,38);
        await turn();
        assert.equal(l.z.summary().localAck,39);
    }finally{l.stop()}
});

test('a deadline ends overlap even if the warm decoder never reports readiness',async()=>{
    const {l,pairs,pending,frame,release}=await limitedPath();
    try {
        for(let i=35;i<=41;i++)await frame(i);
        const x=l.z.summary();
        assert.equal(x.switches,0);
        assert.equal(x.bridged,8);
        await frame(42);
        assert.equal(l.z.summary().switches,1);
        assert.equal(l.z.summary().usedWarm,1);
        assert.equal(pending.length,2);
        release();
        assert.equal(pending.length,1);
        while(pending.length)release();
        assert.deepEqual(pairs,Array.from({length:43},(_,i)=>[8000+i,i===0]));
        assert.equal(l.z.summary().replayed,41);
    }finally{l.stop()}
});

test('no overlap when disabled, out of history or already ready',async()=>{
    for(const opt of [{on:false},{options:{historyBytes:273000}},{delay:false}]){
        const {l}=await limitedPath(opt);
        try {
            assert.equal(l.z.summary().bridged||0,0);
            assert.equal(l.z.summary().switches,1);
            // The compression timer can run on either side of setImmediate.
            // Count originals separately and explicitly drain the ready case.
            if(opt.delay===false){
                for(let tries=0;tries<50&&!l.z.summary().reencoded;tries++)
                    await new Promise(resolve=>setTimeout(resolve,2));
            }
            const x=l.z.summary();
            assert.equal(x.direct,34);
            assert.equal(x.reencoded,opt.delay===false?1:0);
            assert.equal(x.output,x.direct+x.reencoded);
            assert.equal(l.z.summary().refresh,0);
        }finally{l.stop()}
    }
});

test('a large next picture, stalled feedback or socket queue preempts the wait',async()=>{
    for(const reason of ['large','blocked','missing']){
        const {l,frame}=await limitedPath();
        try{
            assert.equal(l.z.summary().bridged,1);
            if(reason==='blocked')l.ws.bufferedAmount=2048;
            await frame(35,false,false,reason==='large'?56000:8035,reason==='missing'?910:815);
            assert.equal(l.z.summary().switches,1);
            assert.equal(l.z.summary().bridged,1);
            assert.equal(l.z.summary().peak,3);
        } finally {l.stop()}
    }
});

test('a detached decoder callback cannot cross reset, resize, unsubscribe, force or close',async()=>{
    for(const why of ['reset','resize','unsubscribe','force','close']){
        const {l,frame,release,pairs,pending}=await limitedPath();
        try{
            assert.equal(l.z.summary().bridged,1);
            if(why==='reset')await frame(35,false,true);
            if(why==='resize'){
                const size=Buffer.alloc(16);
                size.writeUInt16BE(1,2);size.writeUInt16BE(800,8);
                size.writeUInt16BE(600,10);size.writeInt32BE(-223,12);
                l.vnc.emit('data',size);
            }
            if(why==='unsubscribe')l.client(Buffer.of(150,0,0,0,0,0,4,0,3,0));
            if(why==='force')l.client(Buffer.of(3,0,0,0,0,0,4,0,3,0));
            if(why==='close')l.stop();
            const before=pairs.length;
            release();
            assert.equal(pairs.length,before);
            assert.equal(l.z.summary().usedWarm||0,0);
        }finally{l.stop()}
    }
});

async function boundaryCase(mode){
    const {l,pairs,pending,release}=await limitedPath({anchor:nvAnchor()});
    try {
        assert.equal(l.z.summary().bridged,1);
        assert.equal(pending.length,1);
        if(mode==='ready')while(pending.length)release();
        else if(mode!=='pending')release();
        const prefix=pairs.length;
        if(mode==='force')l.client(Buffer.of(3,0,0,0,0,0,4,0,3,0));
        const pic=Buffer.alloc(44000,15);
        nvAnchor(mode==='pps'?1:0).copy(pic);
        if(mode==='sps')pic[10]^=1;
        if(mode==='extra')Buffer.of(0,0,1,0x41).copy(pic,60);
        if(mode==='broken')pic[26]|=128;
        const allow=mode==='ready'||mode==='filling';
        l.at(815);
        l.vnc.emit('data',Buffer.concat([update(1024,768,pic.length,mode==='reset'||mode==='force'),pic,fence(37n)]));
        await turn();
        assert.equal(l.z.summary().switches,1,mode);
        assert.equal(l.z.summary().replayed,0,mode);
        assert.equal(l.z.summary().usedWarm||0,0,mode);
        assert.equal(pairs.length,prefix+1,mode);
        assert.deepEqual(pairs.at(-1),[pic.length,!allow],mode);
        assert.equal(l.z.summary().sameDecoder||0,Number(allow),mode);
        while(pending.length)release();
        await turn();
        assert.equal(pairs.length,prefix+1,mode);
        assert.equal(l.z.summary().localAck,36,mode);
        assert.equal(l.z.summary().refresh,0,mode);
    }finally{l.stop();}
}

test('periodic IDR during catch-up supersedes pending work without throwing away the open decoder',async()=>{
    await boundaryCase('filling');
    await boundaryCase('ready');
});
test('format, age of decoder, explicit refresh and a new generation retain the full reset',async()=>{
    for(const reason of ['pending','pps','sps','extra','broken','reset','force'])await boundaryCase(reason);
});

function initialDesktopSize(l) {
    const size=Buffer.alloc(16);
    size.writeUInt16BE(1,2);size.writeUInt16BE(1024,8);
    size.writeUInt16BE(768,10);size.writeInt32BE(-223,12);
    l.vnc.emit('data',size);
}
async function retainedOpening(run,{ready=true,known=true,size=false}={}) {
    const start=globalThis.setTimeout, clear=globalThis.clearTimeout;
    const timers=new Set(),state={made:0,closed:0,decoded:0,encoded:0};
    let finish;
    globalThis.setTimeout=(cb,ms,...args)=>{
        if (ms!==2000 && ms!==3000) return start(cb,ms,...args);
        const task={cb,ms};timers.add(task);return task;
    };
    globalThis.clearTimeout=task=>{if(!timers.delete(task))clear(task)};
    const worker=()=>{state.made++;return {
        decode(b,h,cb){state.decoded++;(state.history??=[]).push([b.length,h.reset]);if(state.pause)state.next=cb;else if(ready)cb();else finish=cb},
        encode(rate,cb){state.encoded++;cb(Buffer.of(0,0,1,0x65,4),true)},
        close(){state.closed++}
    }};
    const l=link({earlyStart:true,worker});
    const next=(t,delay=2000)=>{
        assert.equal(timers.size,1);
        const task=timers.values().next().value;
        assert.equal(task.ms,delay);
        timers.delete(task);l.at(t);task.cb();return task;
    };
    async function frames(base,n=18,offset=3){
        for(let i=0;i<n;i++){
            const t=base+34*i;l.at(t);
            const f=l.push(BigInt(i+offset),4300);await turn();
            l.at(t+32);l.client(f);await turn();
        }
    }
    try {
        if(size)initialDesktopSize(l);
        l.at(70);const f=l.push(2n,39500,null,true,known?nvAnchor():null);await turn();
        l.at(182);l.client(f);await turn();
        assert.equal(state.made,1);assert.equal(state.decoded,1);
        await run({l,state,next,frames,timers,finish});
    } finally {
        l.stop();globalThis.setTimeout=start;globalThis.clearTimeout=clear;
    }
    assert.equal(timers.size,0);
    assert.equal(state.closed,state.made);
}
test('only a completed initial decoder can cover the existing five-second preparation interval',async()=>{
    await retainedOpening(async({l,state,next,timers})=>{
        next(2182);assert.equal(state.closed,0);assert.equal(state.encoded,0);
        assert.equal(l.z.summary().heldOpening,1);
        next(5182,3000);assert.equal(state.closed,1);assert.equal(timers.size,0);
    });
    for(const opt of [{ready:false},{known:false}]){
        await retainedOpening(async({state,next,timers,finish})=>{
            next(2182);assert.equal(state.closed,1);finish?.();assert.equal(timers.size,0);
        },opt);
    }
});
test('active original deliveries renew one timer, stale ACKs release the unused decoder',async()=>{
    await retainedOpening(async({l,state,next,frames,timers})=>{
        await frames(1550);
        next(2182);assert.equal(state.closed,0);
        await frames(4550,18,21);
        next(5182,3000);assert.equal(state.closed,0);
        assert.equal(l.z.summary().renewedOpening,1);
        assert.equal(state.made,1);assert.equal(state.encoded,0);
        assert.equal(state.decoded,1);assert.equal(l.z.summary().switches,0);
        next(7182);assert.equal(timers.size,0);assert.equal(state.closed,1);
    });
});
test('a retained decoder never extends a canceled subscription, refresh or disconnected session',async()=>{
    for(const action of ['stop','leave','replace','force']){
        await retainedOpening(async({l,state,next,timers,frames})=>{
            next(2182);assert.equal(state.closed,0);
            await frames(4550);
            if(action==='stop')l.stop();
            else if(action==='force')l.client(Buffer.of(3,0,0,0,0,0,4,0,3,0));
            else l.client(Buffer.of(150,action==='leave'?0:1,0,0,0,0,4,0,3,0));
            await turn();
            if(timers.size)next(5182,3000);
            assert.equal(state.closed,1);assert.equal(timers.size,0);
            assert.equal(l.z.summary().reencoded,0);
        });
    }
});
test('a slow motionless desktop with a single changed tile is not continuous video',async()=>{
    await retainedOpening(async({l,state,next,frames,timers})=>{
        next(2182);assert.equal(state.closed,0);
        await frames(5100,1);
        next(5182,3000);assert.equal(state.closed,1);assert.equal(timers.size,0);
        assert.equal(l.z.summary().renewedOpening,undefined);
    });
});

test('queue pressure takes the retained relay immediately, and a stale timeout cannot close it',async()=>{
    await retainedOpening(async({l,state,next,timers})=>{
        next(2182);assert.equal(state.closed,0);
        const stale=timers.values().next().value;
        l.at(3420);l.ws.bufferedAmount=300000;
        const data=Buffer.alloc(11920,9);Buffer.of(0,0,1,0x61).copy(data);
        l.vnc.emit('data',Buffer.concat([update(1024,768,data.length,false),data,fence(3n)]));
        await turn();
        assert.equal(l.z.summary().switches,1);
        assert.equal(l.z.summary().primeUsed,1);
        assert.equal(state.made,1);assert.equal(state.decoded,2);
        assert.equal(timers.size,0);
        stale.cb();assert.equal(state.closed,0);assert.equal(timers.size,0);
    });
});
test('activity alone never renews an opening without a current acknowledgement',async()=>{
    await retainedOpening(async({l,state,next,frames,timers})=>{
        next(2182);assert.equal(state.closed,0);
        await frames(4250);
        l.at(5160);l.client(Buffer.of(5,1,0,5,0,10));
        await turn();
        next(5182,3000);assert.equal(state.closed,1);assert.equal(timers.size,0);
        assert.equal(l.z.summary().renewedOpening,undefined);
    });
});

async function transitionOnRetained(kind,stop) {
    await retainedOpening(async({l,state,next,timers})=>{
        const returned=[];
        if(kind!=='ordinary')next(2182);
        if(kind==='after-size')initialDesktopSize(l);
        if(kind==='request'||kind==='force-sized') l.client(Buffer.of(3,0,0,0,0,0,4,0,3,0));
        if(kind==='renew')l.client(Buffer.of(150,1,0,0,0,0,4,0,3,0));
        const start=kind==='expiry'?4550:2520; // Simulate a delayed timer for the unextended case.
        state.pause=true;
        for(let i=0;i<48;i++) {
            const at=start+21*i;l.at(at);
            const picture=i===0?nvAnchor(kind==='pps'?1:0):null;
            if(picture) {
                picture[picture.length-1]^=2;
                if(kind==='sps')picture[8]^=1;
                if(kind==='bad')picture[26]|=128;
            }
            returned.push(l.push(BigInt(3+i),8200+i,null,!i,picture));await turn();
            if(i>=2){l.at(at+20);l.client(returned[i-2]);await turn();}
            if(l.z.summary().bridged)break;
        }
        assert.equal(l.z.summary().bridged,1,kind);
        assert.equal(state.history.length,2,kind);
        assert.deepEqual(state.history.map(x=>x[0]),[39500,8200]);
        assert.equal(state.history[0][1],true);
        assert.equal(state.made,1);assert.equal(state.encoded,0);
        await stop({l,state,next,timers,returned});
    },{size:kind.endsWith('sized')});
}
test('use an extended opening decoder for an exact, newly submitted IDR at history catch-up',async()=>{
    await transitionOnRetained('same',async({l,state})=>{
        assert.equal(state.history[1][1],false);
        assert.equal(l.z.summary().sameDecoder,1);
        assert.equal(l.z.summary().reusedAnchor,1);
        state.pause=false;state.next();await turn();
        assert.ok(state.history.length>20);
        assert.ok(state.history.slice(1).every(x=>!x[1]));
        assert.equal(state.encoded,0);assert.equal(l.z.summary().reencoded,0);
    });
});
test('an unrecognized, changed, reset, or unextended reference still uses the regular decoder reset',async()=>{
    for(const kind of ['bad','sps','pps','request','renew','ordinary']){
        await transitionOnRetained(kind,async({l,state})=>{
            assert.equal(state.history[1][1],true,kind);
            assert.equal(l.z.summary().reusedAnchor,undefined,kind);
        });
    }
});
test('no stale catch-up after renewal, explicit refresh or disconnect',async()=>{
    for(const cancel of ['renew','force','close']){
        await transitionOnRetained('same',async({l,state})=>{
            assert.equal(l.z.summary().reusedAnchor,1);
            if(cancel==='renew')l.client(Buffer.of(150,1,0,0,0,0,4,0,3,0));
            else if(cancel==='force')l.client(Buffer.of(3,0,0,0,0,0,4,0,3,0));
            else l.stop();
            state.pause=false;state.next();await turn();
            assert.equal(state.history.length,2);
            assert.equal(l.z.summary().reencoded,0);
        });
    }
});

test('a desktop-size announcement before the first offered reference cannot revoke a future lease',async()=>{
    await transitionOnRetained('before-sized',async({l,state})=>{
        assert.ok(l.z.summary().reset>=3);assert.equal(l.z.summary().initialGeometry,1);
        assert.equal(l.z.summary().reusedAnchor,1);
        assert.equal(state.history[1][1],false);
    });
});
test('a subsequent resize or explicit viewer refresh still revokes catch-up reuse',async()=>{
    for(const mode of ['after-size','force-sized']) {
        await transitionOnRetained(mode,async({l,state})=>{
            assert.equal(l.z.summary().reusedAnchor,undefined);
            assert.equal(state.history[1][1],true);
        });
    }
});

test('an idle timeout cannot tear down a relay actively reconstructing the handoff prefix',async()=>{
    await transitionOnRetained('expiry',async({l,state,next,timers,returned})=>{
        const began=l.z.summary().bridgeAt;
        assert.ok(began+36>=5182);
        next(began+36,3000);
        assert.equal(state.closed,0,'active relay unexpectedly closed');
        assert.equal(l.z.summary().keptActive,1);
        assert.equal(timers.size,1);
        state.pause=false;state.next();await turn();
        assert.ok(state.history.length>20);
        assert.equal(state.made,1);
        assert.equal(l.z.summary().bridged,1);
        const stale=timers.values().next().value;
        l.at(began+51);l.client(returned.at(-2));await turn();
        l.at(began+54);l.ws.bufferedAmount=300000;
        const packet=Buffer.alloc(7999,8);Buffer.of(0,0,1,0x61).copy(packet);
        l.vnc.emit('data',Buffer.concat([update(1024,768,packet.length,false),packet,fence(99n)]));
        await turn();
        assert.equal(l.z.summary().prepared,1);
        assert.equal(l.z.summary().bridged,1);
        assert.ok(l.z.summary().usedWarm>20);
        assert.equal(timers.size,0);
        stale.cb();assert.equal(state.closed,0);assert.equal(state.made,1);
    });
});
test('a stranded handoff cannot keep extending the idle timer or revive a closed decoder',async()=>{
    await transitionOnRetained('expiry',async({l,state,next,timers})=>{
        const began=l.z.summary().bridgeAt;
        next(began+36,3000);assert.equal(state.closed,0);
        next(began+2036);assert.equal(state.closed,1);
        assert.equal(timers.size,0);
        state.pause=false;state.next();await turn();
        assert.equal(state.history.length,2);
        assert.equal(l.z.summary().keptActive,1);
        assert.equal(l.z.summary().reencoded,0);
    });
});
test('an already expired allowance, explicit request or new subscription does not defer retirement',async()=>{
    for(const action of ['stalled','force','renew']) {
        await transitionOnRetained('expiry',async({l,state,next,timers})=>{
            const began=l.z.summary().bridgeAt;
            if(action==='force')l.client(Buffer.of(3,0,0,0,0,0,4,0,3,0));
            if(action==='renew')l.client(Buffer.of(150,1,0,0,0,0,4,0,3,0));
            await turn();
            if(timers.size)next(began+(action==='stalled'?166:36),3000);
            assert.equal(state.closed,1);
            assert.equal(timers.size,0);
            assert.equal(l.z.summary().keptActive,undefined);
            state.pause=false;state.next();await turn();assert.equal(state.history.length,2);
        });
    }
});
