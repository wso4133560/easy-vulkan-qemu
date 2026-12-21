import test from 'node:test';
import assert from 'node:assert/strict';
import {EventEmitter} from 'node:events';
import {AdaptiveWindow, fence, inputKind, marker} from '../adaptive/adaptive-window.mjs';
import {SourceFramer, update} from '../adaptive/source-framer.mjs';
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
