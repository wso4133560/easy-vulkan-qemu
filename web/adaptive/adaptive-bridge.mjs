import {AdaptiveWindow, fence, inputKind} from './adaptive-window.mjs';
import {SourceFramer, update} from './source-framer.mjs';
import {GpuRelay} from './gpu-relay.mjs';

const startCode = Buffer.of(0, 0, 1);
function independent(data) {
    let sps = false, pps = false, i = 0;
    while ((i = data.indexOf(startCode, i)) !== -1) {
        i += 3;
        const type = data[i] & 31;
        if (type === 7) sps = true;
        if (type === 8) pps = true;
        if (type === 5) return sps && pps;
        if (type === 1) return false;
    }
    return false;
}

// Unmodified noVNC and QEMU, two *independent* credit domains. The local
// ticket is returned only after hardware decode. The viewer receives a new
// ticket for each emitted picture. Never return a synthetic ticket upstream.
export function adaptiveBridge(ws, vnc, options = {}) {
    const now = options.now || (() => performance.now());
    const pace = new AdaptiveWindow(now);
    let direct = !!options.direct, helloAt;
    const counters = {direct:0, reencoded:0, switches:0, handshake:0, source:0, output:0, replaced:0, reset:0, idr:0, bytes:0,
        localAck:0, key:0, pointer:0, inputs:0, priority:0, advanced:0, reason:'', maxPending:0};
    let worker = null, pending = 0, encoding = false, latest = null, lastSource = null;
    let epoch = 0, subscription = false, mustReset = true;
    let releaseTimer = null;
    let stopped = false, timer = null, timerAt = Infinity, immediate = null;
    let lastMask = 0, lastLocal = 0n, lastInput = -Infinity, lastReport = now();
    let lastOutput = 0, lastBytes = 0, start = now();
    const ackQueue = [];
    // Diagnostics are opt-in and never retain input details. This is the
    // local Unix write duration only, not a guest presentation timestamp.
    let lastWake = now(), lastVideo = 0;
    const diag = options.sample ? {writes:0, totalUs:0, maxUs:0, loopMs:0, sourceGapMs:0} : null;
    const heartbeat = diag && setInterval(() => {
        const t = now();
        const slip = Math.round(t - lastWake - 60);
        diag.loopMs = Math.max(diag.loopMs, slip);
        if (slip > 95) options.sample({t:Math.round(t - start), loopDelay:slip,
            decoder:pending, encoder:encoding, depth:pace.flight.size});
        lastWake = t;
    }, 60);
    heartbeat?.unref();
    const framer = new SourceFramer(deliver);
    const summary = () => ({...counters, diagnostics:diag || undefined, duration:Math.round(now() - start),
        pending:pace.flight.size, peak:pace.peak, peakBytes:pace.peakBytes, acks:pace.acks,
        up:pace.up, down:pace.down, low:pace.minLevel, high:pace.maxLevel,
        kbps:pace.bps / 1000, fps:pace.fps, rtt:Math.round(pace.rtt)});

    function finish(reason) {
        if (stopped) return;
        stopped = true;
        counters.reason = reason;
        clearInterval(heartbeat);
        clearTimeout(timer);
        clearImmediate(immediate);
        clearTimeout(releaseTimer);
        latest = lastSource = null;
        ackQueue.length = 0;
        worker?.close();
        vnc.destroy();
        if (ws.readyState === 1) {
            if (reason === 'peer') ws.close(1000);
            else ws.close(1011, 'adaptive-unavailable');
        }
        options.report?.(summary());
    }
    function fail(reason) {
        finish(ws.readyState >= 2 ? 'peer' : (reason || 'bridge'));
    }
    function closing() {
        if (!stopped && ws.readyState >= 2) finish('peer');
        return stopped;
    }

    function schedule(ms = 0) {
        if (stopped || !latest || encoding || pending) return;
        const at = now() + ms;
        if (timer && timerAt <= at) return;
        clearTimeout(timer);
        timerAt = at;
        timer = setTimeout(() => {
            timer = null;
            if (stopped || !latest || encoding || pending) return;
            try { pump(); } catch (e) { fail(e.message); }
        }, Math.ceil(ms));
    }
    function send(b) {
        if (closing()) return;
        if (ws.readyState !== 1 || ws.bufferedAmount > (2 << 20)) throw new Error('blocked');
        ws.send(b, {binary:true, compress:false}, err => { if (err) fail('send'); });
    }
    function pump() {
        if (closing()) return;
        const wait = pace.wait(latest.at, ws.bufferedAmount);
        if (wait > 0) return schedule(wait);
        const row = latest;
        if (row.at >= pace.inputAt && now() < Math.min(pace.inputDeadline, pace.next)) {
            counters.advanced++;
        }
        latest = null;
        encoding = true;
        worker.encode(pace.encoderRate, (data, key) => {
            encoding = false;
            if (closing()) return;
            if (row.epoch !== epoch) return schedule();
            if (mustReset && !key) return fail('missing-idr');
            if (data.length > (2 << 20)) return fail('picture-size');
            publish(row, data, key, false);
            schedule();
        }, mustReset);
    }
    function publish(row, data, key, raw) {
        const h = update(row.width, row.height, data.length, mustReset);
        const ack = fence(pace.sent(h.length + data.length + 17, !raw));
        send(Buffer.concat([h, data, ack]));
        if (raw) counters.direct++; else counters.reencoded++;
        mustReset = false;
        counters.output++;
        counters.bytes += data.length;
        if (key) counters.idr++;
        if (lastInput !== -Infinity && row.at >= lastInput) {
            counters.priority++;
            lastInput = -Infinity;
        }
        if (options.sample && now() - lastReport >= 500) {
            const dt = now() - lastReport;
            options.sample({t:Math.round(now() - start), target:raw ? 0 : pace.bps, raw,
                kbps:Math.round((counters.bytes - lastBytes) * 8 / dt),
                fps:Math.round((counters.output - lastOutput) * 1000 / dt),
                rtt:Math.round(pace.rtt), base:Math.round(pace.base), depth:pace.flight.size, bytes:pace.bytes});
            lastReport = now();
            lastOutput = counters.output;
            lastBytes = counters.bytes;
        }
    }
    // Healthy path: retain the original QEMU access units. NVDEC follows
    // the upstream chain so we can switch immediately, even on a P frame.
    // Do not confuse TCP slow-start on the first intra picture with steady pressure.
    function rawDeadline() { return pace.acks < 6 ? 465 : 165; }
    function pass(row, data) {
        if (!options.direct) return false;
        const t = now();
        const age = pace.oldest ? t - pace.oldest.sent : 0;
        const blocked = pace.flight.size >= 6 || ws.bufferedAmount > 131072 ||
            pace.bytes > 262144 || age > rawDeadline() || (pace.acks >= 12 && pace.rtt > 113);
        if (direct && blocked) {
            options.sample?.({t:Math.round(t - start), transition:'encode', age:Math.round(age),
                outstanding:pace.flight.size, buffered:ws.bufferedAmount, bytes:pace.bytes,
                acks:pace.acks, rtt:Math.round(pace.rtt)});
            direct = false;
            mustReset = true;
            counters.switches++;
            pace.enterCompression();
        }
        // The original encoder repeats SPS/PPS on IDR. Never rejoin on
        // an intra picture alone or while an adaptive encode is in flight.
        const key = independent(data);
        if (!direct && !encoding && !blocked && key && pace.index >= 11 &&
            pace.rtt < 66 && pace.flight.size < 4 && t - pace.lastChange > 500) {
            direct = true;
            counters.switches++;
            mustReset = true;
            if (latest) counters.replaced++;
            latest = null;
        }
        if (!direct) return false;
        if (mustReset && !key) throw new Error('source-idr');
        publish(row, data, key, true);
        return true;
    }

    // Defer *local* media credits one turn. Keyboard and mouse writes are
    // immediate, ordered, and unaffected by downstream WebSocket congestion.
    function grant(row) {
        if (!row?.decoded || !row.ticket || stopped) return;
        if (row.ticket <= lastLocal || ackQueue.length >= 4) return fail('ticket-order');
        lastLocal = row.ticket;
        ackQueue.push(fence(row.ticket, false));
        row.ticket = null;
        drainCredits();
    }
    function drainCredits() {
        if (stopped || !ackQueue.length || immediate) return;
        clearTimeout(releaseTimer);
        immediate = setImmediate(() => {
            immediate = null;
            if (stopped) return;
            if (vnc.destroyed || vnc.writableLength > 65536) return fail('local-backlog');
            // QEMU itself allows two tickets. Respect the receiver during
            // startup bursts before deciding if a lower bitrate is needed.
            const oldest = pace.oldest;
            const age = oldest ? now() - oldest.sent : 0;
            const limit = direct && age <= rawDeadline() ? Math.max(0, 3 - pace.flight.size) : 4;
            for (let i = 0; i < limit && ackQueue.length; i++) {
                vnc.write(ackQueue.shift());
                counters.localAck++;
            }
            if (ackQueue.length) releaseTimer = setTimeout(drainCredits, 18);
        });
    }
    function reset() {
        epoch++;
        mustReset = true;
        latest = null;
        counters.reset++;
    }
    function deliver(msg, b) {
        if (closing()) return;
        if (msg.ticket && subscription && lastSource) {
            const row = lastSource;
            lastSource = null;
            row.ticket = msg.ticket;
            grant(row);
            return;
        }
        lastSource = null;
        if (msg.size) reset();
        if (msg.handshake && b.length === 12) helloAt = now();
        if (!msg.video) {
            send(b);
            return;
        }
        const v = msg.video;
        if (v.flags) reset();
        const row = {width:v.width, height:v.height, epoch, at:now(), decoded:false, ticket:null};
        // Reset the upstream decoder exactly once per new reference chain.
        row.reset = !!v.flags || !worker || decoderEpoch !== epoch;
        decoderEpoch = epoch;
        lastSource = row;
        if (diag && lastVideo) {
            const gap = Math.round(row.at - lastVideo);
            diag.sourceGapMs = Math.max(diag.sourceGapMs, gap);
            if (gap > 145) options.sample({t:Math.round(row.at - start), sourceGap:gap,
                decoder:pending, encoder:encoding, depth:pace.flight.size});
        }
        lastVideo = row.at;
        counters.source++;
        if (++pending > 4) return fail('source-depth');
        counters.maxPending = Math.max(counters.maxPending, pending);
        worker ??= (options.worker || (cb => new GpuRelay(cb)))(fail);
        worker.decode(b.subarray(24), row, () => {
            if (closing()) return;
            pending--;
            row.decoded = true;
            grant(row);
            if (row.epoch === epoch && !pass(row, b.subarray(24))) {
                if (latest) counters.replaced++;
                latest = row;
            }
            schedule();
        });
    }
    let decoderEpoch = -1;

    ws.on('message', (b, binary) => {
        if (stopped) return;
        if (!binary || !Buffer.isBuffer(b) || !b.length) return fail('client-format');
        try {
            if (helloAt != null && b.length === 12 && b.toString('ascii') === 'RFB 003.008\n') {
                counters.handshake = Math.round(now() - helloAt);
                if (counters.handshake > 65) direct = false;
                helloAt = null;
            }
            if (pace.feedback(b)) { drainCredits(); return schedule(); }
            if (b.length === 10 && b[0] === 150) subscription = b[1] === 1;
            const kind = inputKind(b);
            if (kind) {
                const pressed = kind === 'key' || b[1] !== lastMask;
                if (kind === 'pointer') lastMask = b[1];
                counters[kind]++;
                if (pressed) {
                    lastInput = now();
                    pace.input();
                    counters.inputs++;
                    schedule();
                }
            }
            if (vnc.destroyed || vnc.writableLength > (1 << 20)) return fail('input-backlog');
            if (diag && kind) {
                const begin = now();
                vnc.write(b, () => {
                    const us = Math.round((now() - begin) * 1000);
                    diag.writes++;
                    diag.totalUs += us;
                    diag.maxUs = Math.max(diag.maxUs, us);
                });
            } else vnc.write(b);
        } catch { fail('client'); }
    });
    vnc.on('data', block => {
        if (stopped) return;
        try { framer.push(block); }
        catch (e) { fail(e.message); }
    });
    ws.once('error', () => fail('ws-error'));
    ws.once('close', () => finish('peer'));
    vnc.once('error', () => fail('vnc-error'));
    vnc.once('close', () => finish('vnc-close'));
    return {summary, finish};
}
