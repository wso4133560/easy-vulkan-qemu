import test from 'node:test';
import assert from 'node:assert/strict';
import {EventEmitter} from 'node:events';
import {AdaptiveWindow, fence, inputKind, marker} from '../adaptive/adaptive-window.mjs';
import {AccessUnitHistory, SourceFramer, update} from '../adaptive/source-framer.mjs';
import {adaptiveBridge} from '../adaptive/adaptive-bridge.mjs';

const hello = () => {
    const head = Buffer.alloc(24);
    head.writeUInt16BE(1024); head.writeUInt16BE(768, 2); head[4] = 32;
    head.writeUInt32BE(4, 20);
    return Buffer.concat([Buffer.from('RFB 003.008\n'), Buffer.from([1,1,0,0,0,0]), head, Buffer.from('test')]);
};
const full = (n, w=1024, h=768, reset=false) => Buffer.concat([
    update(w,h,5,reset),Buffer.from([0,0,1,0x61,n])]);
const sleep = ms => new Promise(resolve=>setTimeout(resolve, ms));

test('RFB parser accepts arbitrary fragmented and coalesced reads, cursor, clipboard and resize', () => {
    const resize = Buffer.alloc(16);
    resize[3]=1; resize.writeUInt16BE(640,8); resize.writeUInt16BE(360,10); resize.writeInt32BE(-223,12);
    const cursor=Buffer.alloc(16+9*2);
    cursor[3]=1;cursor.writeUInt16BE(2,8);cursor.writeUInt16BE(2,10);cursor.writeInt32BE(-239,12);
    const blob=Buffer.concat([hello(),Buffer.of(150),full(1),fence(3n),cursor,
        Buffer.of(3,0,0,0,0,0,0,3,1,2,3),resize,full(2,640,360,true)]);
    for (const stride of [1,2,5,23,145,4096]) {
        let messages=[],buffers=[];
        const p=new SourceFramer((msg,b)=>{messages.push(msg);buffers.push(b)});
        for (let i=0;i<blob.length;i+=stride) p.push(blob.subarray(i,i+stride));
        assert.deepEqual(Buffer.concat(buffers),blob);
        assert.deepEqual(messages.filter(m=>m.video).map(m=>m.video.width),[1024,640]);
        assert.equal(messages.find(m=>m.ticket).ticket,3n);
    }
});
test('partial pictures, unexpected codecs and impossible sizes cannot corrupt reference chains',()=>{
    const p=new SourceFramer(()=>{});
    p.push(hello());
    assert.throws(()=>p.push(full(4,320,360)),/partial/);
    const q=new SourceFramer(()=>{});q.push(hello());
    const raw=full(1);raw.writeInt32BE(0,12);
    assert.throws(()=>q.push(raw),/encoding/);
    const large=new SourceFramer(()=>{});large.push(hello());
    assert.throws(()=>large.push(update(1024,768,0x7fffffff,false)),/oversize/);
});
test('input classification keeps pointer transitions, ordinary keys and extended QEMU keys distinct',()=>{
    for (const [type,n,name] of [[5,6,'pointer'],[4,8,'key'],[255,12,'key'],[248,17,''],[5,8,'']]){
        const b=Buffer.alloc(n);b[0]=type;assert.equal(inputKind(b),name);
    }
});
test('response rate backs off on stalls, recovers gradually, and rejects forged or duplicate credit',()=>{
    let time=0;
    const c=new AdaptiveWindow(()=>time);
    const id=c.sent(2100);
    assert.equal(Number(id>>32n),marker);
    assert.equal(c.feedback(fence(1n,false)),false);
    assert.equal(c.feedback(fence(id+1n,false)),true);
    assert.equal(c.flight.size,1);
    time=75;c.feedback(fence(id,false));c.feedback(fence(id,false));
    assert.equal(c.bytes,0);assert.equal(c.acks,1);
    const initial=c.bps;
    for(let i=0;i<44;i++){const next=c.sent(1000);time+=76;c.feedback(fence(next,false))}
    assert.ok(c.bps>initial);
    const before=c.bps;
    c.sent(95000);time+=850;
    c.input();assert.ok(c.wait(time)>0);
    assert.ok(c.bps<before);
    assert.ok(c.flight.size<=6);
    time+=12500;assert.throws(()=>c.wait(time),/timeout/);
});
test('an input bypasses one regular interval only for a fresh frame',()=>{
    let t=50;
    const c=new AdaptiveWindow(()=>t);
    c.sent(2700);t=62;
    assert.ok(c.wait(60)>0);
    c.input();assert.ok(c.wait(60)>0);
    t+=2;assert.equal(c.wait(t),0);
    c.sent(1400);assert.ok(c.wait(t)>0);
});
function setup(options={}) {
    const sent=[],writes=[],encoded=[],decoded=[];
    const ws=Object.assign(new EventEmitter(),{readyState:1,bufferedAmount:0,
        send(b,opt,cb){sent.push(b);cb()},close(code){this.readyState=3;this.code=code}});
    const vnc=Object.assign(new EventEmitter(),{writableLength:0,
        write(b){writes.push(b);return true},destroy(){this.destroyed=true}});
    let current,closed=false;
    const mock={decode(b,info,done){current=b.at(-1);decoded.push(current);done()},
        encode(bps,done){encoded.push(current);done(Buffer.of(0,0,0,1,0x65,current),true)},
        close(){closed=true}};
    const state=adaptiveBridge(ws,vnc,{worker:()=>mock, ...options});
    vnc.emit('data',hello());vnc.emit('data',fence(1n));
    ws.emit('message',fence(1n,false),true);
    ws.emit('message',Buffer.of(150,1,0,0,0,0,4,0,3,0),true);
    const video=n=>vnc.emit('data',Buffer.concat([full(n),fence(BigInt(n+1))]));
    return {sent,writes,encoded,decoded,ws,vnc,state,video,closed:()=>closed};
}
test('all source references are decoded, only latest is sent, and a static last frame survives backpressure',async()=>{
    const z=setup();
    try {
        z.ws.bufferedAmount=65000;
        z.video(1);z.video(2);await sleep(25);
        z.video(3);await sleep(20);
        assert.deepEqual(z.decoded,[1,2,3]);assert.equal(z.encoded.length,0);
        z.ws.bufferedAmount=0;
        await sleep(55);assert.deepEqual(z.encoded,[3]);
        const id=z.sent.at(-1).readBigUInt64BE(z.sent.at(-1).length-8);
        const before=z.writes.length;
        z.ws.emit('message',fence(id,false),true);
        z.ws.emit('message',fence(id,false),true);
        assert.equal(z.state.summary().acks,1); assert.equal(z.writes.length,before);
        assert.equal(z.state.summary().replaced,2);
    } finally {z.state.finish('peer')}
    assert.ok(z.closed());
});
test('user key and button transitions overtake local credits without changing their order',async()=>{
    const z=setup();
    try {
        z.video(1);
        const input=[Buffer.of(5,1,0,0,0,0),Buffer.of(5,0,0,0,0,0),
            Buffer.of(4,1,0,0,0,0,0,74),Buffer.of(4,0,0,0,0,0,0,74)];
        for(const b of input)z.ws.emit('message',b,true);
        assert.deepEqual(z.writes.slice(-4),input);
        await sleep(35);
        assert.deepEqual(z.writes.at(-1),fence(2n,false));
        assert.equal(z.state.summary().inputs,4);
    } finally {z.state.finish('peer')}
});
test('unsupported server message closes the adaptive path cleanly for a new session',()=>{
    const z=setup();z.video(1);z.vnc.emit('data',Buffer.of(93));
    assert.equal(z.ws.code,1011);assert.ok(z.vnc.destroyed);assert.ok(z.closed());
});

function idr(n) {
    const body=Buffer.of(0,0,0,1,0x67,1,0,0,1,0x68,1,0,0,0,1,0x65,n);
    return Buffer.concat([update(1024,768,body.length,true),body]);
}

test('good links keep the complete original AVC payload, slow links start a fresh independent chain',async()=>{
    let time=0;
    const z=setup({direct:true,now:()=>time});
    try {
        const raw=idr(1);
        z.vnc.emit('data',Buffer.concat([raw,fence(2n)]));
        assert.deepEqual(z.sent.at(-1).subarray(0,-17),raw);
        assert.equal(z.encoded.length,0);
        time=50;z.video(2);
        assert.equal(z.state.summary().direct,2);
        // A short cold-start burst must not immediately lower bitrate.
        time=190;z.video(3);
        assert.equal(z.state.summary().direct,3);
        time=700;z.video(4);
        assert.equal(z.state.summary().switches,1);
        assert.equal(z.state.summary().reencoded,0);
        for(const data of z.sent.slice(-3)){
            const id=data.readBigUInt64BE(data.length-8);
            z.ws.emit('message',fence(id,false),true);
        }
        await sleep(32);
        assert.equal(z.state.summary().reencoded,1);
        assert.equal(z.sent.at(-1).readUInt32BE(20),2);
        assert.equal(z.encoded.at(-1),4);
        assert.equal(z.state.summary().peak,3);
    } finally {z.state.finish('peer')}
});

test('outstanding pictures and bytes stay bounded while the viewer stops acknowledging',async()=>{
    let time=0;
    const z=setup({now:()=>time});
    try {
        for(let i=1;i<=12;i++){
            time+=43; z.video(i);await sleep(4);
        }
        assert.ok(z.encoded.length<=6);
        assert.ok(z.state.summary().replaced>0);
        assert.ok(z.state.summary().peak<=6);
        const key=Buffer.of(4,1,0,0,0,0,0,74);
        z.ws.emit('message',key,true);
        assert.equal(z.writes.at(-1),key);
        time+=13000;
        await sleep(36);
        assert.equal(z.ws.code,1011);
        assert.ok(z.closed());
    } finally {z.state.finish('peer')}
});

test('a delayed encoder result cannot replace a fresh desktop after a resize',async()=>{
    let send;
    const worker={decode(b,row,done){done()},encode(rate,cb){send=cb},close(){}};
    const z=setup({worker:()=>worker});
    try {
        z.video(1);await sleep(10);const old=send;
        const size=Buffer.alloc(16);
        size[3]=1;size.writeUInt16BE(640,8);size.writeUInt16BE(360,10);size.writeInt32BE(-223,12);
        z.vnc.emit('data',Buffer.concat([size,full(2,640,360,true),fence(3n)]));
        old(Buffer.of(0,0,1,0x65,1),true);await sleep(10);
        assert.equal(z.state.summary().output,0);
        assert.notEqual(old,send);
        send(Buffer.of(0,0,1,0x65,2),true);
        assert.equal(z.state.summary().output,1);
        assert.equal(z.sent.at(-1).readUInt16BE(8),640);
        assert.equal(z.sent.at(-1).readUInt32BE(20),2);
    } finally {z.state.finish('peer')}
});
test('the first compressed target reflects delivered bandwidth and has a safe cold-start rate',()=>{
    let t=0;
    const c=new AdaptiveWindow(()=>t);
    c.enterCompression();assert.equal(c.bps,700000);
    for(let i=0;i<36;i++){
        const id=c.sent(11200);
        t+=21;
        c.feedback(fence(id,false));
    }
    c.enterCompression();assert.equal(c.bps,2800000);
    for(let i=0;i<22;i++){
        const id=c.sent(1700);t+=85;c.feedback(fence(id,false));
    }
    c.enterCompression();assert.equal(c.bps,210000);
});
test('a new compressed chain learns the changed RTT and stays responsive after a path change',()=>{
    let t=0;const c=new AdaptiveWindow(()=>t);
    for(let i=0;i<18;i++){
        const id=c.sent(9600);t+=38;c.feedback(fence(id,false));
    }
    assert.equal(c.base,38);
    c.enterCompression();
    const id=c.sent(9800,true);
    t+=214;c.feedback(fence(id,false));
    assert.equal(c.base,160);
    for(let i=0;i<22;i++){
        const id=c.sent(3100,true);t+=92;c.feedback(fence(id,false));
    }
    assert.equal(c.base,92);
    assert.ok(c.bps>=700000);
});

test('a saturated acknowledgement window limits bitrate even before a large timeout',()=>{
    let t=0;
    const c=new AdaptiveWindow(()=>t);
    const initial=c.sent(1200,true);t+=70;c.feedback(fence(initial,false));
    // Four in flight, 24ms apart, feedback at 96ms. Insufficient goodput
    // below the 700 kbit/s target with 26ms of sustained queue delay.
    const ids=[];
    for(let i=0;i<63;i++){
        if(ids.length===4)c.feedback(fence(ids.shift(),false));
        ids.push(c.sent(1730,true));
        t+=24;
    }
    assert.ok(c.bps<700000 && c.bps>=430000,c.bps);
    assert.ok(c.budget<Infinity);
    assert.ok(c.peak<=4);
});

test('a new stream starts independently after an encoder or transport failure',async()=>{
    const first=setup();
    try {
        first.video(1);await sleep(18);
        first.vnc.emit('error',new Error('local test failure'));
        assert.equal(first.ws.code,1011);
        assert.ok(first.closed());
        assert.equal(first.state.summary().reason,'vnc-error');
        const next=setup();
        try {
            next.video(2);await sleep(18);
            assert.equal(next.state.summary().output,1);
            assert.equal(next.state.summary().acks,0);
            assert.equal(next.sent.at(-1).readUInt32BE(20),2);
        } finally {next.state.finish('peer')}
    } finally {first.state.finish('peer')}
});

test('a viewer closing during an encode never sends late output or reports a worker error',async()=>{
    let callback,closed=0;
    const worker={decode(b,row,done){done()},encode(rate,done){callback=done},close(){closed++}};
    const z=setup({worker:()=>worker});
    z.video(1);await sleep(20);
    assert.equal(typeof callback,'function');
    z.ws.readyState=2;
    callback(Buffer.of(0,0,1,0x65,1),true);
    z.ws.emit('close');
    assert.equal(z.state.summary().reason,'peer');
    assert.equal(z.state.summary().output,0);
    assert.equal(closed,1);
});

test('low tiers can recover between bursts without consecutive perfect acknowledgements',()=>{
    let t=0;
    const c=new AdaptiveWindow(()=>t);
    c.change(-4,t);
    c.base=78;c.measured=true;
    // Ordered delivery of three frames at a time. Round trips vary,
    // the best delay is still low and there is no growing queue.
    for(let i=0;i<20;i++){
        const a=c.sent(1400,true);t+=42;
        const b=c.sent(1400,true);t+=42;
        const d=c.sent(1400,true);t+=80;
        for(const id of [a,b,d])c.feedback(fence(id,false));
    }
    assert.ok(c.index>=1,c.index);
    assert.ok(c.peak<=3);
    assert.ok(c.rtt<170);
    const previous=c.index;
    for(let i=0;i<8;i++){
        const id=c.sent(2100,true);t+=410;c.feedback(fence(id,false))
    }
    assert.ok(c.index<previous);
});
test('burst recovery does not engage while the original path or upper tiers are active',()=>{
    let t=0;
    const c=new AdaptiveWindow(()=>t);
    for(let i=0;i<25;i++){
        const id=c.sent(4000,true);t+=42;c.feedback(fence(id,false));
    }
    assert.equal(c.recoveryUntil,-Infinity);
    c.change(-20,t);
    const original=c.sent(3900,false);t+=450;c.feedback(fence(original,false));
    assert.equal(c.recoveryUntil,-Infinity);
});

function source(z, frame, ticket) {
    z.vnc.emit('data',Buffer.concat([frame,fence(BigInt(ticket))]));
}
function acknowledge(z, row=z.sent.at(-1)) {
    z.ws.emit('message',fence(row.readBigUInt64BE(row.length-8),false),true);
}

test('on-demand forwarding needs no side decoder and preserves every original access unit and credit', async()=>{
    const z=setup({direct:true,onDemand:true,worker(){assert.fail('healthy links need no GPU worker')}});
    try {
        const usb=Buffer.of(5,1,0,0,0,0);
        const frames=[idr(1),full(2),full(3),idr(4)];
        for(let i=0;i<frames.length;++i) {
            source(z,frames[i],2+i);
            const row=z.sent.at(-1);
            assert.deepEqual(row.subarray(0,-17),frames[i]);
            acknowledge(z);
        }
        z.ws.emit('message',usb,true);
        assert.deepEqual(z.writes.at(-1),usb);
        await new Promise(resolve=>setImmediate(resolve));
        // Grant limits the immediate batch to three, even on an empty flight.
        assert.equal(z.state.summary().localAck,3);
        await sleep(42);
        assert.deepEqual(z.writes.slice(-4),[2n,3n,4n,5n].map(n=>fence(n,false)));
        assert.equal(z.state.summary().direct,4);
        assert.equal(z.state.summary().maxPending,0);
    } finally { z.state.finish('peer'); }
});

test('on-demand pressure consumes stale deltas, asks once for a complete desktop and restarts on IDR',async()=>{
    const z=setup({direct:true,onDemand:true,historyBytes:0});
    try {
        source(z,idr(1),2);
        acknowledge(z);
        z.ws.bufferedAmount=295000;
        z.video(2);z.video(3);
        const requests=z.writes.filter(b=>b[0]===3);
        assert.deepEqual(requests,[Buffer.of(3,0,0,0,0,0,4,0,3,0)]);
        const input=Buffer.of(4,0,0,0,0,0,0,65);
        z.ws.emit('message',input,true);
        assert.deepEqual(z.writes.at(-1),input);
        assert.deepEqual(z.decoded,[]);
        z.ws.bufferedAmount=0;
        await new Promise(resolve=>setImmediate(resolve));
        source(z,idr(4),5);
        await sleep(56);
        assert.deepEqual(z.decoded,[4]);assert.deepEqual(z.encoded,[4]);
        assert.equal(z.sent.at(-1).readUInt32BE(20),2);
        assert.equal(z.state.summary().localAck,4);
        assert.equal(z.state.summary().refresh,1);
        assert.equal(z.state.summary().discarded,2);
    } finally {z.state.finish('peer')}
});

test('on-demand startup rejects a P picture and clears outstanding refresh work on disconnect',async()=>{
    const a=setup({direct:true,onDemand:true});
    a.video(1);assert.equal(a.ws.code,1011);assert.equal(a.state.summary().reason,'source-idr');
    const z=setup({direct:true,onDemand:true,historyBytes:0});
    source(z,idr(1),2);z.ws.bufferedAmount=295000;
    z.video(2);z.state.finish('peer');
    const count=z.sent.length;
    source(z,idr(3),4);
    await sleep(32);
    assert.equal(z.sent.length,count);assert.equal(z.state.summary().reason,'peer');
    assert.deepEqual(z.decoded,[]);
});

test('short WebSocket bursts pause local grants without adding a queue or starting a decoder',async()=>{
    let time=0;
    const z=setup({direct:true,onDemand:true,now:()=>time});
    try {
        source(z,idr(1),2);
        z.ws.bufferedAmount=145000;
        z.video(2);
        await new Promise(resolve=>setImmediate(resolve));
        assert.equal(z.state.summary().localAck,0);
        assert.equal(z.state.summary().direct,2);
        const key=Buffer.of(4,1,0,0,0,0,0,65);
        z.ws.emit('message',key,true);assert.deepEqual(z.writes.at(-1),key);
        assert.equal(z.state.summary().refresh,0);
        time=90;
        z.ws.bufferedAmount=0;
        for(const b of z.sent.slice(-2))acknowledge(z,b);
        await new Promise(resolve=>setImmediate(resolve));
        assert.equal(z.state.summary().localAck,2);
        assert.deepEqual(z.decoded,[]);
    } finally {z.state.finish('peer')}
});

test('sustained pressure escapes the grace period even without downstream acknowledgements',async()=>{
    let time=0;
    const z=setup({direct:true,onDemand:true,historyBytes:0,now:()=>time});
    try {
        source(z,idr(1),2);
        z.ws.bufferedAmount=150000;
        z.video(2);
        await new Promise(resolve=>setImmediate(resolve));
        time=150;
        await sleep(38);
        assert(z.state.summary().localAck>0);
        z.video(3);
        assert.equal(z.state.summary().refresh,1);
        assert.equal(z.state.summary().switches,1);
    } finally {z.state.finish('peer')}
});

test('persistent drain overlaps the optional cold start, with no decode of pre-reset deltas',async()=>{
    let time=0,starts=0,closed=0;
    const z=setup({direct:true,onDemand:true,historyBytes:0,now:()=>time,worker(){
        starts++;
        return {close(){closed++},decode(){assert.fail('must wait for IDR')}};
    }});
    try {
        source(z,idr(1),2);
        z.ws.bufferedAmount=150000;z.video(2);
        await new Promise(resolve=>setImmediate(resolve));
        assert.equal(starts,0);
        time=81;await sleep(30);
        assert.equal(starts,1);
        assert.equal(z.state.summary().direct,2);
        assert.equal(z.state.summary().refresh,0);
        time=180;z.video(3);
        assert.equal(z.state.summary().refresh,1);assert.equal(starts,1);
    } finally {z.state.finish('peer')}
    assert.equal(closed,1);
});

test('failure of a speculative GPU worker cannot tear down a healthy unmodified stream',async()=>{
    let time=0,error,closed=0;
    const z=setup({direct:true,onDemand:true,now:()=>time,
        worker(fail){ error=fail;return {close(){closed++}}; }});
    try {
        source(z,idr(1),2);z.ws.bufferedAmount=150000;z.video(2);
        await new Promise(resolve=>setImmediate(resolve));
        time=77;await sleep(26);
        assert.equal(typeof error,'function');
        error('worker');
        z.ws.bufferedAmount=0;z.video(3);
        assert.equal(z.state.summary().direct,3);assert.equal(z.ws.readyState,1);
        assert.equal(closed,1);
    } finally {z.state.finish('peer')}
});

test('refresh is bounded by the number of undecodable source deltas',async()=>{
    const z=setup({direct:true,onDemand:true,historyBytes:0});
    try {
        source(z,idr(1),2);acknowledge(z);
        z.ws.bufferedAmount=320000;
        for(let i=2;i<=10;i++) {
            z.video(i);
            await new Promise(resolve=>setImmediate(resolve));
        }
        assert.equal(z.state.summary().refresh,1);
        assert.deepEqual(z.decoded,[]);
        assert.equal(z.state.summary().reason,'source-refresh');
        assert.equal(z.ws.code,1011);
    } finally {z.state.finish('peer')}
});

test('a static source failing to refresh cannot leave a stuck viewer',async()=>{
    const z=setup({direct:true,onDemand:true,historyBytes:0});
    try {
        source(z,idr(1),2);acknowledge(z);
        z.ws.bufferedAmount=310000;
        z.video(2);z.ws.bufferedAmount=0;
        await sleep(1325);
        assert.equal(z.ws.code,1011);
        assert.equal(z.state.summary().reason,'source-refresh');
        assert.ok(z.closed());
    } finally {z.state.finish('peer')}
});

test('a resized forced refresh wins over the previous epoch without acknowledging an undecoded picture',async()=>{
    let key,decodes=0;
    const z=setup({direct:true,onDemand:true,historyBytes:0,worker:()=>({
        decode(b,info,done){assert.ok(info.reset);decodes++;key=done},
        encode(rate,done,reset){assert.ok(reset);done(idr(4).subarray(24),true)},
        close(){}
    })});
    try {
        source(z,idr(1),2);acknowledge(z);
        z.ws.bufferedAmount=300000;z.video(2);
        z.ws.bufferedAmount=0;
        source(z,idr(3),4);
        const old=key;
        const resize=Buffer.alloc(16);
        resize.writeUInt16BE(1,2);resize.writeUInt16BE(640,8);
        resize.writeUInt16BE(360,10);resize.writeInt32BE(-223,12);
        z.vnc.emit('data',resize);
        const small=idr(4);
        small.writeUInt16BE(640,8);small.writeUInt16BE(360,10);
        source(z,small,5);
        assert.equal(decodes,2);
        await new Promise(resolve=>setImmediate(resolve));
        assert.equal(z.state.summary().localAck,2);
        old();await sleep(24);
        assert.equal(z.state.summary().output,1);
        assert.equal(z.state.summary().localAck,3);
        key();await sleep(35);
        const last=z.sent.at(-1);
        assert.equal(last.readUInt16BE(8),640);
        assert.equal(last.readUInt16BE(10),360);
        assert.equal(last.readUInt32BE(20),2);
        assert.equal(z.state.summary().output,2);
        assert.equal(z.state.summary().localAck,4);
    } finally {z.state.finish('peer')}
});

test('an acknowledgement stall prepares one optional relay even when the websocket buffer is empty', async()=>{
    let t=0,starts=0;
    const z=setup({direct:true,onDemand:true,now:()=>t,
        worker(){starts++;return {close(){}}}});
    try {
        for(let i=1;i<=14;i++) {
            source(z,i===1?idr(i):full(i),i+1);
            t+=38;acknowledge(z);
            await new Promise(resolve=>setImmediate(resolve));
        }
        for(let i=15;i<=17;i++) {
            z.video(i);
            await new Promise(resolve=>setImmediate(resolve));
            t+=16;
        }
        assert.equal(starts,0);
        t+=23; // A late ACK or a single jittery refresh is still cheap.
        await sleep(40);
        assert.equal(starts,0);
        t+=17;
        await sleep(45);
        assert.equal(starts,1);
        assert.equal(z.state.summary().refresh,0);
        assert.equal(z.state.summary().direct,17);
    } finally {z.state.finish('peer')}
});

test('encoded history is independent, bounded, and drops its whole chain on overflow',()=>{
    const history=new AccessUnitHistory(8);
    history.remember(Buffer.of(0),false);
    assert.equal(history.take().length,0);
    const key=Buffer.of(1,2,3,4);
    history.remember(key,true);key[0]=0;
    history.remember(Buffer.of(5,6,7,8),false);
    assert.deepEqual(history.take().map(x=>x[0]),[1,5]);
    assert.equal(history.bytes,0);
    history.remember(Buffer.alloc(8),true);
    history.remember(Buffer.of(1),false);
    history.remember(Buffer.of(2),false);
    assert.deepEqual(history.take(),[]);
    const frames=new AccessUnitHistory();
    for(let i=0;i<121;i++)frames.remember(Buffer.of(i),i===0);
    assert.equal(frames.take().length,0);
    frames.remember(Buffer.of(9),true);
    frames.remember(Buffer.of(8),true);
    assert.deepEqual(frames.take(),[Buffer.of(8)]);
});

test('mid-GOP pressure primes only the unmodified prefix and never leaks a local credit',async()=>{
    const z=setup({direct:true,onDemand:true});
    try {
        source(z,idr(1),2);acknowledge(z);z.video(2);acknowledge(z);
        await new Promise(resolve=>setImmediate(resolve));
        assert.equal(z.state.summary().localAck,2);
        assert.deepEqual(z.decoded,[]);
        z.ws.bufferedAmount=300000;
        z.video(3);
        z.ws.bufferedAmount=0;
        await sleep(55);
        assert.deepEqual(z.decoded,[1,2,3]);
        assert.equal(z.state.summary().replayed,2);
        assert.equal(z.state.summary().localAck,3);
        assert.equal(z.state.summary().refresh,0);
        assert.deepEqual(z.encoded,[3]);
        assert.equal(z.sent.at(-1).readUInt32BE(20),2);
        assert.equal(z.writes.filter(b=>b[0]===3).length,0);
    } finally {z.state.finish('peer')}
});

test('input is independent during priming and closing cannot submit the queued live pictures',async()=>{
    const decodes=[],completions=[];
    const z=setup({direct:true,onDemand:true,worker:()=>({
        decode(data,info,cb){decodes.push([data.at(-1),info.reset]);completions.push(cb)},
        close(){}
    })});
    source(z,idr(1),2);acknowledge(z);z.video(2);acknowledge(z);
    await new Promise(resolve=>setImmediate(resolve));
    z.ws.bufferedAmount=300000;z.video(3);z.video(4);
    const key=Buffer.of(4,1,0,0,0,0,0,74);
    z.ws.emit('message',key,true);
    assert.deepEqual(z.writes.at(-1),key);
    assert.equal(z.state.summary().localAck,2);
    assert.deepEqual(decodes,[[1,true]]);
    z.state.finish('peer');completions.shift()();
    assert.equal(decodes.length,1);
    assert.equal(z.state.summary().output,2);
});

test('only the first reset IDR can overlap one draining direct frame after recent progress',()=>{
    let t=0;
    const c=new AdaptiveWindow(()=>t);
    for(let i=0;i<14;i++){
        const id=c.sent(15000);
        t+=38;c.feedback(fence(id,false));
    }
    const head=c.sent(12000);t+=10;
    const tail=c.sent(14000);c.enterCompression();
    t+=140;
    assert(c.wait(t,0,true)>0);
    c.feedback(fence(head,false));
    assert(c.wait(t,0)>0);
    assert.equal(c.wait(t,0,true),0);
    assert(c.wait(t,17000,true)>0);
    t+=86;assert(c.wait(t,0,true)>0);
    c.feedback(fence(tail,false));
    assert.equal(c.wait(t,0,true),0);
});

test('handoff cannot bypass byte caps, encoded references or missing progress',()=>{
    let t=0;
    for(const [size,compressed] of [[49000,false],[1300,true]]){
        const c=new AdaptiveWindow(()=>t);
        for(let i=0;i<14;i++){
            const id=c.sent(5000);
            t+=38;c.feedback(fence(id,false));
        }
        const first=c.sent(1000);
        c.sent(size,compressed);c.enterCompression();
        t+=150;c.feedback(fence(first,false));
        assert(c.wait(t,0,true)>0);
        t+=12300;assert.throws(()=>c.wait(t,0,true),/feedback-timeout/);
    }
});

test('a superseding resize stops reference replay before releasing the new epoch', async()=>{
    const decoded=[], callbacks=[];
    const z=setup({direct:true,onDemand:true,worker:()=>({
        decode(b,info,cb) {
            decoded.push([b.at(-1),info.width,info.reset]);
            callbacks.push(cb);
        },
        encode(rate,cb,reset) {
            assert.ok(reset);
            cb(idr(5).subarray(24),true);
        },
        close() {}
    })});
    try {
        source(z,idr(1),2);acknowledge(z);
        z.video(2);acknowledge(z);
        await new Promise(resolve=>setImmediate(resolve));
        z.ws.bufferedAmount=300000;
        z.video(3);z.video(4);
        const size=Buffer.alloc(16);
        size.writeUInt16BE(1,2);
        size.writeUInt16BE(640,8);size.writeUInt16BE(360,10);
        size.writeInt32BE(-223,12);
        z.vnc.emit('data',size);
        const key=idr(5);
        key.writeUInt16BE(640,8);key.writeUInt16BE(360,10);
        source(z,key,6);
        assert.deepEqual(decoded,[[1,1024,true]]);
        z.ws.bufferedAmount=0;
        callbacks.shift()();
        assert.deepEqual(decoded,[[1,1024,true],[5,640,true]]);
        await new Promise(resolve=>setImmediate(resolve));
        assert.equal(z.state.summary().localAck,4);
        assert.equal(z.state.summary().output,2);
        callbacks.shift()();
        await sleep(32);
        assert.equal(z.state.summary().localAck,5);
        assert.equal(z.state.summary().output,3);
        assert.equal(z.sent.at(-1).readUInt16BE(8),640);
        assert.equal(z.sent.at(-1).readUInt32BE(20),2);
    } finally { z.state.finish('peer'); }
});

test('a closing peer never starts a speculative worker or grants queued video credit', async()=>{
    let t=0, starts=0;
    const z=setup({direct:true,onDemand:true,now:()=>t,worker(){
        starts++;
        return {close(){}};
    }});
    try {
        z.ws.bufferedAmount=140000;
        source(z,idr(1),2);
        z.ws.readyState=2;
        t=85;
        await new Promise(resolve=>setImmediate(resolve));
        assert.equal(starts,0);
        assert.equal(z.state.summary().localAck,0);
        assert.equal(z.state.summary().reason,'peer');
    } finally { z.state.finish('peer'); }
});

// A 1.5 Mbit/s receiver took over from a fast link. The third delayed
// ACK can arrive while the GPU is opening, after enterCompression().
function handoffRate(kind) {
    let t=0;
    const c=new AdaptiveWindow(()=>t);
    const live=[];
    for(let i=0;i<30;i++){
        live.push(c.sent(15100));
        if(live.length===3)c.feedback(fence(live.shift(),false));
        t+=17;
    }
    for(const id of live){c.feedback(fence(id,false));t+=17}
    const t0=t;
    const tags=[c.sent(14000)];
    t+=17;tags.push(c.sent(14700));
    t+=19;tags.push(c.sent(kind==='different'?4200:14474));
    for(const [i,v]of (kind==='batched'?[126,278,281]:[126,208,285]).entries()){
        t=t0+v;
        c.feedback(fence(tags[i],false));
        if(i===1)c.enterCompression();
    }
    if(kind==='late')t+=450;
    const prior=c.bps;
    const tightened=c.refineHandoff();
    return {prior,tightened,rate:c.bps,fps:c.fps};
}
test('two consistent, slowing raw deliveries bound the first compressed picture',()=>{
    assert.deepEqual(handoffRate('regular'),{prior:2800000,tightened:true,rate:1220000,fps:60});
});
test('keep the original estimate for batched, conflicting, old or idle acknowledgments',()=>{
    for(const kind of ['batched','different','late']){
        const r=handoffRate(kind);assert.equal(r.rate,r.prior,kind);assert.equal(r.tightened,false,kind);
    }
    let t=0;
    const w=new AdaptiveWindow(()=>t);
    assert.equal(w.refineHandoff(),false);
    for(let i=0;i<10;i++){
        const id=w.sent(14490);
        t+=81;w.feedback(fence(id,false));
    }
    w.enterCompression();
    const before=w.bps;
    assert.equal(w.refineHandoff(),false);
    assert.equal(w.bps,before);
});

test('a held source credit can shorten the last RTT while the same slow link is draining',()=>{
    let t=0;
    const c=new AdaptiveWindow(()=>t);
    for(let i=0;i<15;i++){
        const id=c.sent(29000);
        t+=38;c.feedback(fence(id,false));
    }
    const offset=t;
    const a=c.sent(14798);
    t=offset+19;const b=c.sent(14042);
    t=offset+32;const d=c.sent(14712);
    t=offset+132;c.feedback(fence(a,false));
    t=offset+157;const e=c.sent(17636);
    t=offset+207;c.feedback(fence(b,false));c.enterCompression();
    t=offset+286;c.feedback(fence(d,false));
    t=offset+380;c.feedback(fence(e,false));
    assert.equal(c.bps,2800000);
    assert.equal(c.refineHandoff(),true);
    assert.equal(c.bps,1220000);
});

function recoveryPath({delay=40, baseline=37, sampleBytes=2670, budget=1280000,
                       jitter=0, step=17, n=44, enabled=true}={}) {
    let t=0;
    const c=new AdaptiveWindow(()=>t);
    c.base=baseline;c.measured=true;c.acks=30;
    c.enterCompression();
    c.change(7-c.index,t);
    c.probeAt=6800;c.budget=budget;
    const sent=[];
    let probes=0;
    for(let i=0;i<n;i++){
        const due=i*step;
        while(sent.length && sent[0].when<=due){
            const {id,when}=sent.shift();t=when;
            assert.ok(c.feedback(fence(id,false),enabled));
            probes=c.probes;
        }
        t=due;
        sent.push({id:c.sent(sampleBytes,true),when:t+delay+(i%5===4?jitter:0)});
    }
    return {c,probes};
}

test('a full stream back near its original floor can retire a stale cap one tier at a time',()=>{
    const {c,probes}=recoveryPath();
    assert.equal(probes,1);
    assert.equal(c.index,7);
    assert.equal(c.bps,1620000);
    assert.ok(c.peak<=4);
    assert.equal(recoveryPath({enabled:false}).c.bps,1280000);
    assert.equal(recoveryPath({budget:850000}).probes,0);
    const next=recoveryPath({sampleBytes:3500,budget:Infinity});
    assert.equal(next.probes,1);
    assert.equal(next.c.bps,2100000);
});
test('recovery needs sustained throughput and the old fast route, not just a low new floor',()=>{
    for(const options of [{delay:55},{sampleBytes:600},{jitter:14},
                          {step:34},{n:26},{delay:88,baseline:80}]) {
        assert.equal(recoveryPath(options).probes,0,JSON.stringify(options));
    }
    const c=new AdaptiveWindow(()=>1000);
    assert.equal(c.probeRestored(),false);
});

function traffic({period=25, delay=73, duration=900, raw=true, base=38}={}) {
    let t=0;
    const c=new AdaptiveWindow(()=>t), queue=[];
    c.base=base;c.measured=true;
    for (let i=0;i*period<duration;i++){
        const at=i*period;
        while(queue.length && queue[0].at<=at) {
            const entry=queue.shift();t=entry.at;
            c.feedback(fence(entry.id,false));
        }
        t=at;
        queue.push({id:c.sent(14500,!raw),at:t+delay});
    }
    return c;
}
test('a full raw window can suppress frame rate for a long time without hitting a timeout',()=>{
    const c=traffic();
    assert.equal(c.peak,3);
    assert.ok(c.rtt<80);
    assert.ok(c.rawLimited(350));
    assert.ok(c.rawLimited(650));
    const early=traffic({duration:550});
    assert.ok(early.rawLimited(350));
    assert.equal(early.rawLimited(650),false);
});
test('slow sources, uncongested latency, healthy cadence and compressed frames do not count',()=>{
    for(const x of [{period:34,delay:53},{period:17,delay:48},{period:25,delay:74,base:65},
                    {period:26,delay:48},{raw:false},{duration:280}]) {
        assert.equal(traffic(x).rawLimited(350),false,JSON.stringify(x));
    }
});
test('only v2 switches on continuous medium pressure and emits a fresh IDR',async()=>{
    for(const onDemand of [false,true]){
        let t=0;
        const z=setup({direct:true,onDemand,now:()=>t}), queue=[];
        try {
            for(let i=1;i<=58;i++){
                const at=i<=16?i*17:16*17+(i-16)*25;
                while(queue.length && queue[0].at<=at){
                    const entry=queue.shift();t=entry.at;
                    z.ws.emit('message',fence(entry.id,false),true);
                    await new Promise(r=>setImmediate(r));
                }
                t=at;
                if(i===1)z.vnc.emit('data',Buffer.concat([idr(1),fence(2n)]));
                else z.video(i);
                if(z.state.summary().switches)break;
                const last=z.sent.at(-1);
                queue.push({id:last.readBigUInt64BE(last.length-8),at:t+(i<=16?38:73)});
            }
            assert.equal(z.state.summary().switches,Number(onDemand));
            if(onDemand){
                assert.equal(z.state.summary().limited,1);
                for(const entry of queue){t=entry.at;z.ws.emit('message',fence(entry.id,false),true)}
                await sleep(30);
                assert.ok(z.encoded.length>=1);
                assert.equal(z.sent.at(-1).readUInt32BE(20),2);
            }
        } finally {z.ws.emit('close')}
    }
});

test('the original path estimate does not rise to the congested floor after a failed return',()=>{
    const c=traffic();
    c.enterCompression();
    assert.equal(c.originalBase,38);
    c.base=51;c.measured=true;c.enterCompression();
    assert.equal(c.originalBase,38);
});
test('a connection limited from the first picture can use the greeting as a timing reference',()=>{
    const c=traffic({base:62,delay:73});
    assert.equal(c.rawLimited(650),false);
    c.noteGreeting(38);
    assert.equal(c.rawLimited(650),true);
    c.enterCompression();
    assert.equal(c.originalBase,38);
});
test('a small relative queue on a slower baseline is insufficient to restore the original stream',()=>{
    const good=recoveryPath({budget:Infinity,sampleBytes:3620,enabled:false}).c;
    const busy=recoveryPath({delay:58,budget:Infinity,sampleBytes:3620,enabled:false}).c;
    assert.equal(good.atOriginalDelay(),true);
    assert.equal(busy.atOriginalDelay(),false);
    assert.equal(new AdaptiveWindow().mayReturn(),true);
    assert.equal(good.mayReturn(),true);
    assert.equal(busy.mayReturn(),false);
});

test('v2 distinguishes encoder undershoot from goodput loss at the same delay',()=>{
    function feed(step,delay,v2){
        let t=0;
        const c=new AdaptiveWindow(()=>t), flight=[];
        c.change(5,t); // 2800 kbit/s, 60 FPS
        c.base=38;c.measured=true;
        for(let i=0;t<1120;i++){
            t=i*step;
            while(flight.length && flight[0].until<=t){
                const row=flight.shift();t=row.until;
                c.feedback(fence(row.id,false),v2);
                t=i*step;
            }
            flight.push({id:c.sent(5690,true),until:t+delay});
        }
        return c;
    }
    assert.ok(feed(17,58,false).budget<Infinity);
    assert.equal(feed(17,58,true).budget,Infinity);
    assert.ok(feed(24,58,true).budget<Infinity);
    assert.ok(feed(17,72,true).budget<Infinity);
});

test('ordinary return to direct remains possible for 24/30 FPS or easily compressed desktop content',()=>{
    function canResume(step,size,delay){
        let time=0;
        const c=new AdaptiveWindow(()=>time);
        c.index=10;c.originalBase=38;c.measured=true;c.base=38;
        const sent=[];
        for(let i=0;i<240;i++){
            const capture=step*i;
            while(sent.length && sent[0].due<=capture) {
                const x=sent.shift();time=x.due;
                c.feedback(fence(x.id,false),true);
                if (c.index>=11 && time-c.lastChange>500 && c.mayReturn()) {
                    return true;
                }
            }
            time=capture;
            sent.push({id:c.sent(size,true),due:time+delay});
        }
        return false;
    }
    assert.equal(canResume(33,9100,41),true);
    assert.equal(canResume(17,2200,41),true);
    assert.equal(canResume(42,2100,41),true);
    assert.equal(canResume(17,7400,56),false);
    assert.equal(canResume(33,5200,54),false);
});
