import test from 'node:test';
import assert from 'node:assert/strict';
import {EventEmitter} from 'node:events';
import {SourceQuality} from '../adaptive/source-quality.mjs';
import {adaptiveBridge} from '../adaptive/adaptive-bridge.mjs';
import {AdaptiveWindow, fence} from '../adaptive/adaptive-window.mjs';
import {update} from '../adaptive/source-framer.mjs';

const reply = (token, qp, tag='EVQ6', flags=0x80000000) => {
    const b=Buffer.alloc(25);
    b[0]=248;b[8]=16;
    b.writeUInt32BE(flags,4);
    b.write(tag,9,4,'ascii');
    b.writeUInt32BE(qp,13);
    b.writeBigUInt64BE(token,17);
    return b;
};
const request = (token, qp) => reply(token,qp,'EVQ5');
const turn = () => new Promise(resolve=>setImmediate(resolve));

function local() {
    let t=0;
    const writes=[], counters={};
    const clock=()=>t;
    const vnc={writableLength:0,write:b=>writes.push(b)};
    const control=new SourceQuality(vnc,clock,counters);
    const pace=new AdaptiveWindow(clock);
    return {control,writes,counters,vnc,pace,set:x=>{t=x}};
}

test('only an applied result, never the normal echo, enables local control',()=>{
    const {control:c,pace,writes,counters}=local();
    c.onCredit(2n,pace,false,0);
    assert.deepEqual(writes,[request(2n,0)]);
    assert.ok(!c.usable(pace,0));
    assert.equal(c.consume(fence(2n)),false);
    assert.equal(c.consume(reply(2n,0,'EVQ5',0)),true);
    assert.ok(!c.usable(pace,0));
    assert.equal(c.consume(reply(2n,0)),true);
    assert.ok(c.usable(pace,0));
    assert.deepEqual(writes.at(-1),reply(2n,0,'EVQ6',0));
    c.consume(reply(2n,0));
    assert.equal(counters.controlApplied,1);
    assert.equal(pace.acks,0);
    assert.equal(pace.flight.size,0);
});

test('a stale, repeated, invalid or out of order directive never overwrites the live one',()=>{
    const {control:c,writes}=local();
    for(const qp of [20,47,1,-1,21.5,NaN,Infinity])c.ask(1n,qp);
    c.ask(0n,0);
    assert.equal(writes.length,0);
    c.ask(2n,0);c.consume(reply(2n,0));
    c.ask(2n,30);c.ask(1n,24);
    c.ask(4n,21);c.ask(5n,46);
    assert.deepEqual(writes.filter(row=>row.readUInt32BE(4)!==0),[request(2n,0),request(4n,21)]);
    assert.ok(c.consume(reply(2n,0)));
    assert.equal(c.qp,0);
    c.consume(reply(4n,21));
    assert.equal(c.qp,21);
    c.ask(5n,46);c.consume(reply(5n,46));
    assert.equal(c.qp,46);
    assert.equal(c.consume(reply(0n,0)),false);
    assert.equal(c.consume(reply(6n,0)),false);
    assert.equal(c.consume(reply(5n,0,'TEST')),false);
});

test('a probe on an old or unsupported build leaves the original stream usable',()=>{
    for(const device of ['timeout','unsupported']){
        const {control:c,counters,pace,set,writes}=local();
        c.onCredit(2n,pace,false,0);
        c.consume(reply(2n,0,'EVQ5',0));
        if(device==='timeout'){
            set(12000);
            c.onCredit(2n,pace,false,0); // idle, no new source picture
            assert.equal(counters.controlTimeout,0);
            c.onCredit(3n,pace,false,0);
            assert.equal(counters.controlTimeout,1);
        }else{
            c.consume(reply(2n,0xffffffff));
            assert.equal(counters.controlDenied,1);
        }
        c.onCredit(4n,pace,true,0);
        assert.ok(c.disabled&&!c.usable(pace,0));
        assert.equal(writes.filter(x=>x.readUInt32BE(4)).length,1);
    }
});

test('handoff restores a pending reduction, missing or contradictory state fails closed',()=>{
    for(const status of ['ok','missing','denied','wrong']){
        const {control:c,pace,set,writes}=local();
        c.ask(2n,0);c.consume(reply(2n,0));
        c.ask(3n,32);
        c.disable();
        c.consume(reply(3n,32));
        c.onCredit(4n,pace,false,0);
        assert.deepEqual(writes.at(-1),request(4n,0));
        if(status==='ok'){
            c.consume(reply(4n,0));
            assert.equal(c.qp,0);
            assert.ok(!c.usable(pace,0));
            c.onCredit(5n,pace,false,0);
            assert.equal(writes.filter(x=>x.readUInt32BE(4)).length,3);
        }else if(status==='missing'){
            set(1200);
            assert.throws(()=>c.onCredit(5n,pace,false,0),/quality-timeout/);
        }else{
            assert.throws(()=>c.consume(reply(4n,status==='denied'?0xffffffff:26)),/quality-status/);
        }
    }
});

test('retiring a generation cancels late replies and a blocked local write cannot grant credit',()=>{
    const {control:c,pace,vnc,writes}=local();
    c.ask(2n,0);c.consume(reply(2n,0));
    c.ask(3n,34);c.disable(true);
    c.consume(reply(3n,34));
    c.onCredit(4n,pace,false,0);
    assert.equal(c.qp,0);
    assert.equal(writes.filter(x=>x.readUInt32BE(4)).length,2);
    vnc.writableLength=65537;
    assert.throws(()=>c.consume(reply(3n,34)),/backlog/);
    const x=local();x.vnc.destroyed=true;
    assert.throws(()=>x.control.ask(3n,0),/backlog/);
    assert.equal(x.writes.length,0);
});

test('a large static picture alone never selects lower quality and occasional updates stay original',()=>{
    const {control:c,pace,set,writes}=local();
    pace.noteGreeting(42);
    c.ask(1n,0);c.consume(reply(1n,0));
    for(let i=0;i<25;i++){
        set(i*400);
        const token=pace.sent(i===0?41000:700);
        c.onCredit(BigInt(i+2),pace,false,0);
        set(i*400+(i===0?175:50));
        assert.ok(pace.feedback(fence(token,false)));
    }
    assert.equal(writes.filter(x=>x.readUInt32BE(4)).length,1);
    assert.ok(c.usable(pace,0));
    assert.equal(c.usable(pace,131073),false);
    for(let i=0;i<6;i++) pace.sent(2000);
    assert.equal(c.usable(pace,0),false);
});

test('the initial motion can follow a tiny button picture and a very slow desktop',()=>{
    const {control:c,pace,set}=local();
    pace.noteGreeting(40);
    const id=pace.sent(39500);
    c.ask(2n,0);
    set(240);pace.feedback(fence(id,false));
    set(990);pace.sent(165);
    c.consume(reply(2n,0));c.onCredit(3n,pace,false,0);
    assert.equal(c.pending,null);
    set(1007);pace.sent(15000);
    c.onCredit(4n,pace,false,0);
    assert.equal(c.pending.id,4n);
    assert.ok(c.pending.qp>=31&&c.pending.qp<=41);
    assert.equal(pace.flight.size,2);
});

test('a still request cannot reduce quality or start before an acknowledged reduction',()=>{
    const {control:c,writes,counters}=local();
    c.ask(1n,0,true);assert.equal(writes.length,0);
    c.ask(2n,0);c.consume(reply(2n,0));
    c.ask(3n,31);c.consume(reply(3n,31));
    c.ask(4n,25,true);assert.equal(writes.length,4);
    c.ask(4n,0,true);
    assert.deepEqual(writes.at(-1),reply(4n,0,'EVQ7'));
    assert.equal(c.consume(reply(4n,0,'EVQ7',0)),true);
    assert.equal(c.qp,31);
    c.consume(reply(4n,0));assert.equal(c.qp,0);
    assert.equal(counters.sharpened,1);
    c.ask(5n,0,true);
    assert.equal(writes.length,6);
});

function link(options={}, delay=40) {
    let time=0;
    const sent=[],writes=[];
    const ws=Object.assign(new EventEmitter(),{
        readyState:1,bufferedAmount:0,send(b,flags,cb){sent.push(b);cb()},
        close(code,why){this.readyState=3;this.code=code;this.reason=why},
    });
    const vnc=Object.assign(new EventEmitter(),{writableLength:0,
        write(b,done){writes.push(b);done?.();return true},destroy(){this.destroyed=true}});
    const z=adaptiveBridge(ws,vnc,{direct:true,onDemand:true,sourceQuality:true,
        now:()=>time,worker:()=>{throw new Error('unexpected-encoder')},...options});
    const init=Buffer.alloc(24);
    init.writeUInt16BE(1024);init.writeUInt16BE(768,2);init[4]=32;
    const version=Buffer.from('RFB 003.008\n');
    vnc.emit('data',version);
    function client(b){ws.emit('message',b,true)}
    time=delay;client(version);
    vnc.emit('data',Buffer.concat([Buffer.of(1,1,0,0,0,0), init, fence(1n)]));
    client(fence(1n,false));client(Buffer.of(150,1,0,0,0,0,4,0,3,0));
    function push(token,n,apply=null,reset=false) {
        const data=Buffer.alloc(n,8);
        const header=reset?Buffer.of(0,0,0,1,0x67,1,0,0,1,0x68,1,0,0,0,1,0x65):Buffer.of(0,0,1,0x61);
        header.copy(data);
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

async function reduce(l) {
    const {push,at,vnc,messages,client}=l;
    const first=push(2n,39500,null,true);
    await turn();
    assert.deepEqual(messages(),[request(2n,0)]);
    vnc.emit('data',reply(2n,0,'EVQ5',0));
    at(280);client(first);
    at(905);
    const big=push(3n,14800,reply(2n,0));
    await turn();
    assert.equal(messages().length,2);
    const qp=messages()[1].readUInt32BE(13);
    assert.ok(qp>=30);
    at(921);const last=push(4n,1250,reply(3n,qp));
    await turn();
    at(1017);client(big);
    return last;
}

test('the negotiated path keeps local credits separate and issues one still after drain',async()=>{
    const l=link();
    try {
        const final=await reduce(l);
        const k=Buffer.of(4,1,0,0,0,0,0,74);
        l.client(k);
        assert.deepEqual(l.writes.at(-1),k);
        assert.equal(l.z.summary().localAck,2);
        assert.equal(l.z.summary().controlApplied,2);
        assert.equal(l.z.summary().peak,2);
        assert.equal(l.sent.filter(b=>b.length===25).length,0);
        l.at(1600);l.client(final);await turn();
        assert.deepEqual(l.messages().at(-1),reply(4n,0,'EVQ7'));
        assert.deepEqual(l.writes.at(-1),fence(4n,false));
        const receipt=l.push(5n,39500,reply(4n,0),true);
        l.at(1700);l.client(receipt);await turn();
        const info=l.z.summary();
        assert.equal(info.controlLast,0);assert.equal(info.controlApplied,3);
        assert.equal(info.localAck,4);assert.equal(info.acks,4);
        assert.equal(info.sharpened,1);assert.equal(info.reencoded,0);
        assert.equal(l.writes.filter(b=>b[0]===3).length,0);
    } finally {l.stop()}
});

test('a close during the quiet period cannot refresh a departed client',async()=>{
    const l=link();
    try {
        const end=await reduce(l);
        l.at(1040);l.client(end);await turn();
        assert.equal(l.messages().length,2);
        l.at(1700);l.ws.emit('close');
        await turn();
        assert.equal(l.messages().length,2);
        assert.equal(l.z.summary().sharpened,undefined);
        assert.ok(l.vnc.destroyed);
    } finally {l.stop()}
});

test('a newer size cancels both the scheduled still and the former quality state',async()=>{
    const l=link();
    try {
        const end=await reduce(l);
        const resize=Buffer.alloc(16);
        resize[3]=1;resize.writeUInt16BE(640,8);resize.writeUInt16BE(360,10);
        resize.writeInt32BE(-223,12);
        l.vnc.emit('data',resize);
        l.at(1821);l.client(end);await turn();
        assert.equal(l.messages().length,2);
        assert.equal(l.z.summary().localAck,3);
        assert.equal(l.z.summary().controlLast,0);
        assert.equal(l.ws.readyState,1);
    } finally {l.stop()}
});

test('disabled control preserves the original RFB bytes and never emits a directive',async()=>{
    const l=link({sourceQuality:false});
    try {
        const ack=l.push(2n,32000,null,true);
        await turn();l.client(ack);
        assert.equal(l.z.summary().localAck,1);
        assert.equal(l.z.summary().controlRequests,undefined);
        assert.equal(l.messages().length,0);
        assert.equal(l.z.summary().reencoded,0);
    } finally {l.stop()}
});

test('an applied value different from the request ends only this connection',async()=>{
    const l=link();
    try {
        l.push(2n,18000,null,true);await turn();
        l.vnc.emit('data',reply(2n,29));
        assert.equal(l.ws.code,1011);
        assert.equal(l.ws.reason,'adaptive-unavailable');
        assert.ok(l.vnc.destroyed);
    } finally {l.stop()}
});

test('after a pause the confirmed still, not the old QP, determines the next starting quality',()=>{
    for(const [rtt,delay,expected] of [[250,1400,true],[56,1400,false],[250,8000,false]]){
        const {control:c,pace,set}=local();
        pace.noteGreeting(42);
        c.ask(2n,0);c.consume(reply(2n,0));c.ask(3n,33);c.consume(reply(3n,33));
        for(let i=0;i<12;i++){
            set(70*i);const ack=fence(pace.sent(1700),false);
            set(70*i+50);pace.feedback(ack);
        }
        set(1650);c.ask(4n,0,true);
        const still=pace.sent(39500);
        set(1651);c.consume(reply(4n,0));
        set(1650+rtt);pace.feedback(fence(still,false));
        set(1651+delay);pace.sent(15000);
        c.onCredit(6n,pace,false,0);
        assert.equal(!!c.pending,expected);
        if(expected)assert.ok(c.pending.qp>=32&&c.pending.qp<=39);
    }
});

test('recovery requires a measured cadence and checks how many bytes can be delivered',()=>{
    const {control:c,pace}=local();
    c.qp=34;c.lastChange=0;
    pace.noteGreeting(43);pace.base=41;pace.rtt=57;
    pace.recent=Array.from({length:24},(_,i)=>({t:2000+i*16.7,bytes:1800,rtt:57}));
    pace.lastAck=pace.recent.at(-1).t;
    assert.equal(c.recovery(pace,700),0);
    assert.equal(c.recovery(pace,1900),1);
    pace.recent[6].bytes=14000;pace.recent[6].rtt=63;
    assert.ok(c.recovery(pace,800)>=2);
    for(let i=0;i<4;i++)pace.recent[i].rtt=110;
    assert.equal(c.recovery(pace,900),0);
    pace.recent=pace.recent.slice(-15);
    assert.equal(c.recovery(pace,900),0);
});

test('a peer cannot forward a private status or directive as a ClientFence',()=>{
    for(const b of [request(7n,35),reply(7n,0),reply(7n,0,'EVQ7')]){
        const l=link();
        try {
            const count=l.writes.length;
            l.client(b);
            assert.equal(l.ws.code,1011);
            assert.equal(l.writes.length,count);
        } finally {l.stop()}
    }
});

test('a same-size announcement on a full pull does not claim an encoder reset',async()=>{
    const l=link();
    try {
        await reduce(l);
        const resize=Buffer.alloc(16);
        resize[3]=1;resize.writeUInt16BE(1024,8);resize.writeUInt16BE(768,10);
        resize.writeInt32BE(-223,12);
        l.vnc.emit('data',resize);
        assert.ok(l.z.summary().controlLast>=30);
        l.client(Buffer.of(150,1,0,0,0,0,4,0,3,0));
        assert.equal(l.z.summary().controlLast,0);
    } finally {l.stop()}
});

test('short delivery estimate expires and cannot survive a quiet refresh',()=>{
    const {control:c,pace,set}=local();
    c.qp=36;c.lastChange=0;pace.base=42;pace.rtt=55;
    pace.recent=Array.from({length:24},(_,i)=>({t:1000+i*16.7,bytes:1560,rtt:55}));
    pace.lastAck=pace.recent.at(-1).t;
    set(pace.lastAck);
    c.observe(7200,40,1000);
    assert.ok(c.recovery(pace,1300)>=2);
    c.observe(8400,0,1200);
    assert.equal(c.delivery.rate,180);
    // Close to budget, avoid raising into the same queue on every probe.
    for(const row of pace.recent)row.bytes=2530;
    assert.equal(c.recovery(pace,1900),0);
    set(9000);
    assert.equal(c.recovery(pace,1900),1);
    c.ask(3n,0);
    c.consume(reply(3n,0));
    assert.equal(c.delivery,null);
});

test('a lone overdue large reference is distinct from persistent backpressure',()=>{
    for(const [bytes,age,request] of [[13100,110,false],[13100,198,true],[2200,110,true]]){
        const {control:c,pace,set}=local();
        set(1030);
        c.ready=true;c.qp=33;c.lastChange=0;
        pace.acks=15;pace.base=41;pace.measured=true;pace.rtt=53;
        pace.lastAck=960;
        pace.recent=Array.from({length:15},(_,i)=>({t:726+i*16.7,bytes:2200,rtt:53,full:true}));
        pace.flight.set(1n,{sent:1030-age,bytes});
        c.onCredit(3n,pace,true,0);
        assert.equal(!!c.pending,request);
    }
});

test('quality recovery ignores implausible throughput and batched feedback',()=>{
    const {control:c,pace,set}=local();
    set(2000);
    for(const [bytes,delay] of [[2048,0],[2048,-90],[50,68],[1250000,25],[4800,480]]) {
        c.observe(bytes,delay,1990);
    }
    assert.equal(c.delivery,null);
    c.qp=35;c.lastChange=80;pace.base=45;pace.rtt=56;pace.lastAck=2000;
    c.observe(9600,35,1980);
    pace.recent=Array.from({length:24},(_,i)=>({t:1500+i*21.7,bytes:1420,rtt:55}));
    assert.equal(c.recovery(pace,1400),0);
    for(const [i,r]of pace.recent.entries()){r.t=1600+i*16.7;r.rtt=118}
    assert.equal(c.recovery(pace,1400),0);
});

function feedRaw(l, token, key=false, response=null) {
    const bytes=key ? Buffer.of(0,0,0,1,0x67,1,0,0,1,0x68,1,0,0,0,1,0x65,5)
        : Buffer.of(0,0,0,1,0x61,1,1,1,1,1,1,1,1);
    const buf=Buffer.concat([update(1024,768,bytes.length,key),bytes,fence(token),response??Buffer.alloc(0)]);
    l.vnc.emit('data',buf);
}

test('out-of-history handoff requests one independent GL picture on its own live ticket',async()=>{
    let decoded=0;
    const worker={decode(d,x,done){decoded++;done()},close(){},stop(){},encode(){}};
    const l=link({historyBytes:0,worker:()=>worker});
    try {
        await reduce(l);
        l.at(1600);
        feedRaw(l,5n);
        await turn();
        assert.equal(l.z.summary().switches,1);
        assert.equal(l.z.summary().discarded,1);
        assert.equal(l.z.summary().refresh,1);
        assert.deepEqual(l.messages().at(-1),reply(5n,0,'EVQ7'));
        assert.equal(l.writes.filter(b=>b[0]===3).length,0);
        assert.equal(decoded,0);
        feedRaw(l,6n,true,reply(5n,0));await turn();
        assert.equal(l.z.summary().controlLast,0);
        assert.equal(l.z.summary().recoveredKey,1);
        assert.equal(l.z.summary().sharpened??0,0);
        assert.equal(decoded,1);
        assert.equal(l.z.summary().localAck,5);
    }finally{l.stop()}
});

test('controller never orders a further reduction after the switch deadline',()=>{
    const {control:c,pace,set}=local();
    set(2000);c.ready=true;c.qp=33;c.lastChange=0;
    pace.acks=15;pace.base=41;pace.rtt=53;pace.lastAck=1570;
    pace.flight.set(1n,{sent:1540,bytes:2500});
    c.onCredit(3n,pace,true,0);
    assert.equal(c.pending,null);
    c.disable();c.onCredit(4n,pace,false,0);
    assert.equal(c.pending.qp,0);
    assert.equal(c.pending.restore,false);
});

test('a picture may carry its own local ticket before the previous QP status',async()=>{
    const worker={decode(d,x,done){done()},close(){},stop(){},encode(){}};
    for(const withStatus of [true,false]){
        const l=link({historyBytes:0,worker:()=>worker});
        try {
            const first=l.push(2n,39500,null,true);
            await turn();
            l.at(280);l.client(first);
            l.at(905);l.push(3n,14800,reply(2n,0));
            await turn();
            const qp=l.messages().at(-1).readUInt32BE(13);
            assert.ok(qp>0);
            l.at(1530);
            feedRaw(l,4n);
            if(withStatus)l.vnc.emit('data',reply(3n,qp));
            await turn();
            assert.equal(l.z.summary().refresh,1);
            assert.equal(l.writes.filter(b=>b[0]===3).length,withStatus?0:1);
            assert.equal(l.z.summary().localKey??0,withStatus?1:0);
            if(withStatus){
                assert.deepEqual(l.messages().at(-1),reply(4n,0,'EVQ7'));
                const requested=l.writes.indexOf(l.messages().at(-1));
                assert.ok(l.writes.findIndex(b=>b.equals(fence(4n,false)))>requested);
                feedRaw(l,5n,true,reply(4n,0));await turn();
                assert.equal(l.z.summary().recoveredKey,1);
            }
        }finally{l.stop()}
    }
});

test('pause credit only for a bounded feedback gap, not slow progress or a byte overflow',()=>{
    for(const end of ['drain','time','bytes','socket','retire','progress','reset']){
        const {control:c,pace,set,counters}=local();
        set(1200);c.ready=true;c.qp=30;
        pace.acks=25;pace.lastAck=end==='progress'?1184:1010;
        pace.base=41;pace.rtt=56;
        for(let i=0;i<4;i++)pace.flight.set(BigInt(i+1),{sent:1000+17*i,bytes:3100});
        pace.bytes=12400;
        assert.equal(c.pauseCredits(pace,0),end!=='progress');
        if(end==='progress')continue;
        set(1660);
        assert.equal(c.pauseCredits(pace,0),true);
        assert.equal(counters.waits,1);
        pace.lastAck=1660;pace.flight.delete(1n);
        assert.equal(c.pauseCredits(pace,0),true);
        if(end==='drain'){
            pace.flight.clear();
            pace.flight.set(5n,{sent:1661,bytes:1000});
        }else if(end==='time')set(2075);
        else if(end==='bytes')pace.bytes=262145;
        else if(end==='retire')c.disable();
        else if(end==='reset')c.resetWait();
        if(end==='reset')set(1700);
        assert.equal(c.pauseCredits(pace,end==='socket'?131073:0),false);
        if(end==='time'){
            assert.equal(counters.expired,1);
            assert.equal(c.pauseCredits(pace,0),false);
        }
        if(end==='drain')assert.equal(counters.cleared,1);
    }
});
test('a short outage parks only local media and forwards keyboard and mouse immediately',async()=>{
    const l=link();
    try{
        let tail=await reduce(l);l.at(1020);l.client(tail);await turn();
        for(let i=0;i<10;i++){
            l.at(1040+50*i);const fb=l.push(5n+BigInt(i),1800);await turn();
            l.at(1083+50*i);l.client(fb);await turn();
        }
        const credits=[];
        for(let i=0;i<4;i++){
            l.at(1550+16*i);credits.push(l.push(15n+BigInt(i),1800));await turn();
        }
        l.at(1790);l.client(tail);await turn();
        const b=l.z.summary(),m=Buffer.of(5,1,0,20,0,30),k=Buffer.of(4,1,0,0,0,0,0,65);
        assert.equal(b.waits,1);
        l.at(2160);l.client(m);l.client(k);
        assert.deepEqual(l.writes.slice(-2),[m,k]);
        for(const fb of credits){l.client(fb);await turn()}
        assert.equal(l.z.summary().cleared,1);
        assert.equal(l.z.summary().switches,0);
        assert.equal(l.z.summary().pending,0);
        assert.ok(l.z.summary().localAck>b.localAck);
    }finally{l.stop()}
});

test('managed high-delay transport reserves room for the other producer credit',()=>{
    const {control:c,pace,set}=local();
    set(2000);c.ready=true;c.qp=27;c.lastChange=1200;
    pace.acks=13;pace.measured=true;pace.lastAck=1980;pace.bytes=38000;
    for (const [base,depth] of [[42,4],[61,5],[81,6]]) {
        pace.base=base;pace.rtt=base+13;
        assert.equal(c.limit(pace,2),depth);
        assert.equal(c.limit(pace,1),Math.min(5,depth));
    }
    pace.rtt=pace.base+38;
    assert.equal(c.limit(pace,2),3);
    pace.rtt=pace.base+13;pace.bytes=60000;
    assert.equal(c.limit(pace,2),3);
    pace.bytes=12000;pace.lastAck=1790;
    assert.equal(c.limit(pace,2),3);
});

test('the high-delay handshake extension requires opt-in and an absolute ceiling',async()=>{
    for (const [enabled,rtt,probe] of [[false,79,false],[true,82,true],[true,94,false]]){
        let decoded=0;
        const worker={decode(d,x,done){decoded++;done()},encode(){},close(){},stop(){}};
        const l=link({sourceQuality:enabled,worker:()=>worker},rtt);
        try {
            feedRaw(l,2n,true);await turn();
            assert.equal(l.z.summary().handshake,rtt);
            assert.equal(l.messages().length,probe?1:0);
            assert.equal(decoded,probe?0:1);
        }finally{l.stop()}
    }
});

test('pause immediately after a change settles one pending job without inventing a job or acknowledgement',async()=>{
    for(const actual of ['settled','already-started']){
        const l=link();
        try {
            const first=l.push(2n,39500,null,true);await turn();
            l.at(280);l.client(first);
            l.at(905);const motion=l.push(3n,14800,reply(2n,0));await turn();
            const qp=l.messages().at(-1).readUInt32BE(13);
            assert.ok(qp>0);
            l.at(1020);l.client(motion);await turn();
            assert.equal(l.z.summary().localAck,1);
            l.at(1550);l.client(motion);await turn();
            assert.deepEqual(l.messages().at(-1),reply(3n,0,'EVQ8'));
            assert.equal(l.z.summary().localAck,2);
            assert.equal(l.z.summary().controlSettles,1);
            assert.equal(l.z.summary().controlRequests,2);
            assert.equal(l.z.summary().controlApplied,1);
            assert.equal(l.z.summary().acks,2);
            l.vnc.emit('data',reply(3n,0,'EVQ8',0));
            const fb=l.push(4n,actual==='settled'?39500:3540,
                reply(3n,actual==='settled'?0:qp),actual==='settled');
            l.at(1650);l.client(fb);await turn();
            assert.equal(l.z.summary().controlApplied,2);
            assert.equal(l.z.summary().controlLast,actual==='settled'?0:qp);
            assert.equal(l.z.summary().controlSettled??0,actual==='settled'?1:0);
            assert.equal(l.z.summary().sharpened??0,actual==='settled'?1:0);
            l.at(2450);l.client(fb);await turn();
            assert.equal(l.messages().length,actual==='settled'?3:4);
            if(actual==='already-started')assert.deepEqual(l.messages().at(-1),reply(4n,0,'EVQ7'));
            assert.equal(l.z.summary().acks,3);
        }finally{l.stop()}
    }
});

test('settlement requires outstanding work and the original result still owns its token',()=>{
    const {control:c,pace,counters,writes}=local();
    c.ask(2n,0);c.settle(2n);
    assert.equal(writes.length,1);
    c.consume(reply(2n,0));
    c.ask(3n,35);c.consume(reply(3n,35));
    c.ask(5n,0);c.settle(4n);
    assert.equal(counters.controlSettles,undefined);
    c.settle(6n);c.settle(6n);
    assert.equal(counters.controlSettles,1);
    assert.deepEqual(writes.at(-1),reply(6n,0,'EVQ8'));
    c.consume(reply(6n,0));assert.equal(c.qp,35);
    c.consume(reply(5n,0));assert.equal(c.qp,0);
    c.ask(6n,35);assert.equal(c.pending,null);
    assert.equal(pace.acks,0);
    c.ask(7n,30);c.disable(true);
    c.settle(7n);c.consume(reply(7n,30));
    assert.equal(counters.controlSettles,1);
    assert.equal(c.qp,0);
});

test('a low-delay confirmed change need not shrink the window for 160 ms',()=>{
    const {control:c,pace,set}=local();
    set(1060);c.ready=true;c.qp=27;c.lastChange=1045;
    pace.base=79;pace.measured=true;pace.rtt=92;pace.lastAck=1040;
    pace.bytes=29100;
    assert.equal(c.limit(pace,2),6);
    pace.rtt=108;assert.equal(c.limit(pace,2),3);
    pace.bytes=73200;pace.rtt=85;
    assert.equal(c.limit(pace,2),3);
    c.qp=0;assert.equal(c.limit(pace,2),6);
    pace.bytes=99100;assert.equal(c.limit(pace,2),3);
    pace.bytes=72300;pace.rtt=98;assert.equal(c.limit(pace,2),3);
});

test('an expensive greeting is not itself congestion on subsequent managed pictures',()=>{
    for(const [cost,expected] of [[68,6],[235,3]]){
        const {control:c,pace,set}=local();
        pace.noteGreeting(82,86);
        const first=pace.sent(40000);
        c.ask(1n,0);
        set(82+cost);pace.feedback(fence(first,false));
        set(1050);pace.sent(15100);
        c.consume(reply(1n,0));c.onCredit(2n,pace,false,0);
        set(1067);c.consume(reply(2n,c.pending.qp));pace.sent(5400);
        assert.equal(c.limit(pace,2),expected);
        set(1290);assert.equal(c.limit(pace,2),3);
    }
});

test('a quality increase must still fit the known in-flight byte budget',()=>{
    for(const [bytes,rtt,expected]of [[8650,97,0],[5200,97,3],[8800,86,2]]){
        const {control:c,pace,set}=local();
        set(2000);c.ready=true;c.qp=25;c.lastChange=500;
        pace.base=82;pace.rtt=rtt;pace.measured=true;pace.lastAck=2000;
        pace.recent=Array.from({length:24},(_,i)=>({t:1616+i*16.7,bytes,rtt,full:true}));
        c.observe(35000,42,1960);
        assert.equal(c.recovery(pace,1500),expected);
    }
});

test('sustained pressure from the byte ceiling is distinct from low source cadence',()=>{
    for(const [bytes,full,rtt,cut]of [[11100,true,97,true],[11100,false,97,false],[3500,true,97,false],[11100,true,86,false]]){
        const {control:c,pace,set}=local();
        set(2000);c.ready=true;c.qp=23;c.lastChange=50;
        pace.base=84;pace.rtt=rtt;pace.measured=true;pace.acks=40;pace.lastAck=1998;
        pace.recent=Array.from({length:25},(_,i)=>({t:1518+i*20,bytes,rtt,full}));
        for(let i=0;i<4;i++)pace.sent(bytes);
        c.onCredit(6n,pace,false,0);
        assert.equal(!!c.pending,cut);
        if(cut)assert.ok(c.pending.qp>=25&&c.pending.qp<=26);
    }
});

test('recovered quality does not strand a clean long link at the smaller byte window',()=>{
    const {control:c,pace,set}=local();
    set(2000);c.ready=true;c.qp=21;c.lastChange=1450;
    pace.measured=true;pace.base=78;pace.rtt=82;pace.lastAck=1999;pace.bytes=55100;
    assert.equal(c.limit(pace,2),3);
    pace.recent=Array.from({length:8},(_,i)=>({t:1859+i*20,bytes:14000,rtt:82,full:true}));
    assert.equal(c.limit(pace,2),6);
    assert.equal(c.limit(pace,1),5);
    pace.recent[0].rtt=130;assert.equal(c.limit(pace,2),3);
    pace.recent[0].rtt=82;pace.rtt=97;assert.equal(c.limit(pace,2),3);
    pace.rtt=82;pace.bytes=100000;assert.equal(c.limit(pace,2),3);
    pace.bytes=55100;set(2320);assert.equal(c.limit(pace,2),3);
});

function wireLink(){
    const {control:c,pace,set,counters}=local();
    const ws=new EventEmitter(),bodies=[];
    Object.assign(ws,{readyState:1,bufferedAmount:0,ping:b=>bodies.push(Buffer.from(b))});
    c.ready=true;c.qp=24;
    pace.base=79;pace.rtt=96;pace.measured=true;
    pace.bytes=54400;pace.lastAck=1000;
    return {c,pace,ws,bodies,set,counters};
}

test('long path transport hints require two timely matching replies and never acknowledge a picture',()=>{
    const {c,ws,pace,bodies,set,counters}=wireLink();
    function sample(at,rtt) {
        set(at);c.afterFrame(ws,pace,8900);
        set(at+rtt);ws.emit('pong',bodies.at(-1));
        pace.lastAck=at+rtt;
    }
    sample(1000,78);assert.equal(c.limit(pace,2),3);
    set(1100);c.afterFrame(ws,pace,12000);assert.equal(bodies.length,1);
    set(1450);c.afterFrame(ws,pace,9000);
    set(1520);ws.emit('pong',bodies[0]);assert.equal(c.limit(pace,2),3);
    set(1529);ws.emit('pong',bodies[1]);pace.lastAck=1529;
    assert.equal(c.limit(pace,2),6);assert.equal(c.limit(pace,1),5);
    assert.equal(pace.acks,0);assert.equal(counters.transportSeen,2);
    pace.bytes=103000;assert.equal(c.limit(pace,2),3);
    pace.bytes=56000;pace.rtt=113;assert.equal(c.limit(pace,2),3);
    pace.rtt=96;sample(1900,93);assert.equal(c.limit(pace,2),3);
    sample(2350,77);sample(2800,78);assert.equal(c.limit(pace,2),6);
    set(3500);pace.lastAck=3500;assert.equal(c.limit(pace,2),3);
    c.disable();assert.equal(ws.listenerCount('pong'),0);
    c.afterFrame(ws,pace,9200);assert.equal(bodies.length,5);
});

test('no transport samples on ordinary short paths, small pictures, inactive peers or missing ping',()=>{
    const {c,ws,pace,bodies,set}=wireLink();
    set(400);
    pace.base=45;c.afterFrame(ws,pace,16000);
    pace.base=79;c.afterFrame(ws,pace,1000);
    c.ready=false;c.afterFrame(ws,pace,16000);c.ready=true;
    c.afterFrame(new EventEmitter(),pace,12000);
    ws.readyState=2;c.afterFrame(ws,pace,12000);
    assert.equal(bodies.length,0);assert.equal(ws.listenerCount('pong'),0);
    ws.readyState=1;c.afterFrame(ws,pace,10000);
    set(910);c.afterFrame(ws,pace,10000);assert.equal(bodies.length,1);
    set(1470);c.afterFrame(ws,pace,10000);assert.equal(bodies.length,2);
    c.closeWire();assert.equal(ws.listenerCount('pong'),0);
});

test('confirmed transport headroom can lift quality despite a fixed presentation phase',()=>{
    for (const [rtt,expected] of [[78,3],[94,0]]) {
        const {c,ws,pace,bodies,set}=wireLink();
        c.qp=25;c.lastChange=380;
        for(const at of [1050,1520]){
            set(at);c.afterFrame(ws,pace,8700);set(at+rtt);ws.emit('pong',bodies.at(-1));
        }
        set(2000);pace.lastAck=2000;
        pace.recent=Array.from({length:24},(_,i)=>({t:1616+i*16.7,bytes:8700,rtt:96,full:true}));
        assert.equal(c.recovery(pace,1620),expected);
        pace.recent[0].t-=105;assert.equal(c.recovery(pace,1620),0);
        c.closeWire();
    }
});

test('a full healthy source window parks admission without starting another codec',()=>{
    const {control:c,pace,set}=local();
    set(1000);c.ready=true;c.qp=25;c.lastChange=140;
    pace.acks=15;pace.base=80;pace.measured=true;pace.lastAck=1000;pace.rtt=95;
    for(let i=0;i<6;i++)pace.sent(11200);
    set(1140);
    assert.equal(c.usable(pace,0),false);
    assert.equal(c.usable(pace,0,false),true);
    assert.equal(c.usable(pace,131073,false),false);
    pace.bytes=262145;assert.equal(c.usable(pace,0,false),false);pace.bytes=67200;
    set(1411);assert.equal(c.usable(pace,0,false),false);
    c.disable();assert.equal(c.usable(pace,0,false),false);
});

test('a briefly delayed but already draining ACK train preserves full quality',()=>{
    // Rounded observations from a high-throughput session. Each row is
    // [relative arrival, round trip]. No future information is available.
    const tail=[[0,63],[24,71],[52,81],[70,68],[84,59]];
    for (const [name,rows,cut] of [
        ['draining',tail,false],
        ['backlog growing',[[0,55],[24,61],[52,72],[70,76],[84,82]],true],
        ['still slow',[[0,63],[24,71],[52,81],[76,68],[99,59]],true],
        ['still queued',[[0,69],[24,81],[52,94],[70,87],[84,82]],true],
    ]) {
        const {control:c,pace,set}=local();
        set(1600);c.ready=true;c.lastChange=0;
        pace.acks=1500;pace.base=40;pace.rtt=55;pace.measured=true;
        pace.recent=Array.from({length:12},(_,i)=>({
            t:1300+i*16,bytes:12800,rtt:45,full:true
        })).concat(rows.map(([t,rtt])=>({t:t+1500,rtt,bytes:13300,full:true})));
        pace.lastAck=pace.recent.at(-1).t;
        pace.flight.set(1501n,{sent:1555,bytes:13700});
        c.onCredit(1502n,pace,false,0);
        assert.equal(!!c.pending,cut,name);
    }
});

test('a draining pair cannot mask sustained slow delivery or a stalled socket',()=>{
    for(const blocked of [false,true]){
        const {control:c,pace,set}=local();
        set(1700);c.ready=true;c.lastChange=0;
        pace.acks=200;pace.base=40;pace.rtt=68;pace.measured=true;
        pace.recent=Array.from({length:18},(_,i)=>({
            t:1200+i*25,bytes:11000,rtt:76,full:true,
        })).concat([{t:1641,bytes:11000,rtt:68,full:true},
                   {t:1657,bytes:11000,rtt:59,full:true}]);
        pace.lastAck=1657;
        pace.flight.set(201n,{sent:blocked?1550:1647,bytes:11000});
        c.onCredit(202n,pace,blocked,0);
        assert.ok(c.pending?.qp>=27);
    }
});
