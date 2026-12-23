import {SourceQuality, reservedFence} from './source-quality.mjs';
import {AdaptiveWindow, fence, inputKind} from './adaptive-window.mjs';
import {AccessUnitHistory, SourceFramer, update} from './source-framer.mjs';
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
// ticket is returned only once that row is consumed. The viewer receives a new
// ticket for each emitted picture. Never return a synthetic ticket upstream.
export function adaptiveBridge(ws, vnc, options = {}) {
    const now = options.now || (() => performance.now());
    const pace = new AdaptiveWindow(now);
    let direct = !!options.direct, helloAt;
    const counters = {direct:0, reencoded:0, switches:0, handshake:0, source:0, output:0, replaced:0, reset:0, idr:0, bytes:0,
        localAck:0, key:0, pointer:0, inputs:0, priority:0, advanced:0, reason:'', maxPending:0};
    let worker = null, pending = 0, encoding = false, latest = null, lastSource = null;
    let epoch = 0, subscription = false, mustReset = true;
    let releaseTimer = null, refreshTimer = null;
    let lastDirect = null, restart = null;
    // The opt-in path starts a new reference chain only on demand. Once a
    // decoder is needed it stays warm for the rest of this connection.
    const onDemand = !!(options.onDemand && options.direct);
    const control = onDemand && options.sourceQuality
        ? new SourceQuality(vnc, now, counters, options.sample) : null;
    let lazy = onDemand;
    const history = onDemand ? new AccessUnitHistory(options.historyBytes) : null;
    let priming = null;
    counters.replayed = counters.historyPeak = 0;
    counters.refresh = counters.discarded = counters.prepared = 0;
    const spawnRelay = options.worker || (cb => new GpuRelay(cb));
    let standby = null, retire = null, warmAt = -Infinity;
    function retireStandby() {
        clearTimeout(retire);
        const unused = standby;
        standby = null;
        unused?.close();
    }
    function prepareRelay(t) {
        if (worker || standby || !lazy || !direct || t - warmAt < 5000) return;
        warmAt = t;
        // CUDA startup can exceed the entire grace period. Overlap it
        // with a stalled drain. No frames are decoded on speculation.
        let relay;
        try {
            relay = spawnRelay(reason => {
                if (worker === relay) fail(reason);
                else if (standby === relay) retireStandby();
            });
        } catch { return; }
        counters.prepared++;
        counters.prepareAt ??= Math.round(t - start);
        standby = relay;
        retire = setTimeout(retireStandby, 2000);
    }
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
        probes:pace.probes, up:pace.up, down:pace.down, low:pace.minLevel, high:pace.maxLevel,
        kbps:pace.bps / 1000, fps:pace.fps, rtt:Math.round(pace.rtt)});

    function finish(reason) {
        if (stopped) return;
        stopped = true;
        counters.reason = reason;
        control?.closeWire();
        clearInterval(heartbeat);
        clearTimeout(timer);
        clearImmediate(immediate);
        clearTimeout(releaseTimer);
        clearTimeout(refreshTimer);
        latest = lastSource = null;
        ackQueue.length = 0;
        lastDirect = null;
        history?.clear();
        priming = null;
        retireStandby();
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
        const handoff = onDemand && mustReset && counters.direct > 0 && !direct;
        const wait = pace.wait(latest.at, ws.bufferedAmount, handoff);
        if (wait > 0) return schedule(wait);
        // Admission has already succeeded. This adjustment can only reduce what
        // we encode and tightens the limits for every subsequent picture.
        if (handoff && pace.refineHandoff()) counters.entryKbps = pace.bps / 1000;
        if (handoff && pace.flight.size) counters.overlap = (counters.overlap || 0) + 1;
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
        if (raw && control) {
            lastDirect = row;
            control.afterFrame(ws, pace, data.length);
        }
        if (raw) counters.direct++;
        else {
            counters.firstCompressed ??= Math.round(now() - start);
            counters.reencoded++;
        }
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
    // Healthy path: retain the original QEMU access units. A warm NVDEC follows
    // the upstream chain so we can switch immediately, even on a P frame.
    // Do not confuse TCP slow-start on the first intra picture with steady pressure.
    function rawDeadline() { return pace.acks < 6 ? 465 : 165; }
    // A single IDR can spill into the ws write buffer even on a fast link.
    // Stall upstream credit, not user input. Only QEMU's already admitted
    // pictures may follow it during this short grace period.
    let burstAt = null;
    function briefBurst(t, bytes = 0) {
        if (!onDemand || !direct || ws.bufferedAmount <= 131072) {
            burstAt = null;
            return false;
        }
        burstAt ??= t;
        return t - burstAt < 120 && Math.max(ws.bufferedAmount, pace.bytes) + bytes <= 262144;
    }
    function pass(row, data) {
        if (!options.direct) return false;
        const t = now();
        const age = pace.oldest ? t - pace.oldest.sent : 0;
        const brief = briefBurst(t, data.length + 41);
        const blocked = pace.flight.size >= 6 || (ws.bufferedAmount > 131072 && !brief) ||
            pace.bytes > 262144 || age > rawDeadline() || (pace.acks >= 12 && pace.rtt > 113);
        const managed = direct && control?.usable(pace, ws.bufferedAmount);
        const sustained = onDemand && direct && !blocked && !managed && pace.rawLimited(350);
        if (sustained) prepareRelay(t);
        const limited = sustained && pace.rawLimited(650);
        if (direct && !managed && (blocked || limited)) {
            control?.disable();
            if (limited) counters.limited = (counters.limited || 0) + 1;
            options.sample?.({t:Math.round(t - start), transition:'encode', age:Math.round(age),
                outstanding:pace.flight.size, buffered:ws.bufferedAmount, bytes:pace.bytes,
                acks:pace.acks, rtt:Math.round(pace.rtt)});
            counters.encodeAt ??= Math.round(t - start);
            direct = false;
            mustReset = true;
            counters.switches++;
            pace.enterCompression();
        }
        // The original encoder repeats SPS/PPS on IDR. Never rejoin on
        // an intra picture alone or while an adaptive encode is in flight.
        const key = independent(data);
        if (!direct && !encoding && !blocked && key && pace.index >= 11 &&
            pace.rtt < 66 && pace.flight.size < 4 && t - pace.lastChange > 500 &&
            (!onDemand || pace.mayReturn())) {
            direct = true;
            counters.switches++;
            mustReset = true;
            if (latest) counters.replaced++;
            latest = null;
        }
        if (!direct) return false;
        if (mustReset && !key) throw new Error('source-idr');
        publish(row, data, key, true);
        if (lazy && !stopped) {
            history.remember(data, key);
            counters.historyPeak = Math.max(counters.historyPeak, history.bytes);
        }
        return true;
    }

    // Defer *local* media credits one turn. Keyboard and mouse writes are
    // immediate, ordered, and unaffected by downstream WebSocket congestion.
    function grant(row) {
        if (!row?.consumed || !row.ticket || stopped) return;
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
            // A close handshake can start between queuing and draining.
            // Never wake a decoder or the upstream producer for a departed peer.
            if (closing()) return;
            if (vnc.destroyed || vnc.writableLength > 65536) return fail('local-backlog');
            // QEMU itself allows two tickets. Respect the receiver during
            // startup bursts before deciding if a lower bitrate is needed.
            const oldest = pace.oldest;
            const age = oldest ? now() - oldest.sent : 0;
            const t = now();
            const hold = briefBurst(t);
            // Kernel and VPN queues are invisible to ws.bufferedAmount.
            // A full three-picture window and missing feedback can give
            // CUDA a head start without changing rate or emitting an IDR.
            const stalled = pace.acks >= 8 && pace.flight.size >= 3 &&
                age >= Math.max(80, pace.base + 42) && t - pace.lastAck >= 55;
            if (direct && subscription && control?.pauseCredits(pace, ws.bufferedAmount)) {
                releaseTimer = setTimeout(drainCredits, 18);
                return;
            }
            if (restart) {
                // QEMU writes the local ticket *before* a job's status.
                // Decide on the same turn as its release. A split/missing
                // status still has the normal RFB refresh as a fallback.
                const {row, id} = restart;
                restart = null;
                if (refreshTimer) {
                    try {
                        if (subscription && control.canRestart && id > control.last) {
                            control.ask(id, 0, true);
                            counters.localKey = (counters.localKey || 0) + 1;
                        } else {
                            requestFullDesktop(row);
                        }
                    } catch { return fail('quality-control'); }
                }
            }
            if (control && (direct || control.disabled)) {
                try {
                    control.onCredit(ackQueue[0].readBigUInt64BE(9), pace, stalled, ws.bufferedAmount);
                } catch { return fail('quality-control'); }
            }
            if (((hold && t - burstAt >= 60) || stalled) &&
                !control?.usable(pace, ws.bufferedAmount, false)) prepareRelay(t);
            const managed = direct && control?.usable(pace, ws.bufferedAmount);
            const full = direct && control?.ready && pace.flight.size >= 6 && age <= 410;
            const limit = hold || full ? 0 : direct && (managed || age <= rawDeadline())
                ? Math.max(0, (managed ? control.limit(pace, ackQueue.length) : 3) - pace.flight.size) : 4;
            // A held local ticket reserves no network bytes. The other
            // local slot can always carry the next movement. Restore a
            // paused desktop once, only after the viewer has drained.
            let retry = hold ? 6 : 18;
            for (let i = 0; i < limit && ackQueue.length; i++) {
                const idle = ackQueue.length === 1 && managed && subscription &&
                    (control.canSharpen || control.canSettle) && lastDirect?.epoch === epoch;
                let restore = false;
                if (idle) {
                    const left = 640 - (t - lastDirect.at);
                    if (left > 0) {
                        retry = Math.ceil(left);
                        break;
                    }
                    if (pace.flight.size || ws.bufferedAmount) break;
                    try {
                        const id = ackQueue[0].readBigUInt64BE(9);
                        if (control.canSettle) control.settle(id);
                        else control.ask(id, 0, true);
                        restore = control.pending?.restore || control.pending?.settling;
                    } catch { return fail('quality-control'); }
                }
                vnc.write(ackQueue.shift());
                counters.localAck++;
                if (restore) {
                    counters.sharpen = (counters.sharpen || 0) + 1;
                }
            }
            if (ackQueue.length) releaseTimer = setTimeout(drainCredits, retry);
        });
    }
    function reset() {
        epoch++;
        lastDirect = null;
        control?.resetWait();
        mustReset = true;
        latest = null;
        history?.clear();
        counters.reset++;
    }
    function requestFullDesktop(row) {
        // RFB FramebufferUpdateRequest, incremental=false. Even a stationary
        // desktop must produce a new, complete image. No input is synthesized.
        if (vnc.destroyed || vnc.writableLength > 65536) throw new Error('local-backlog');
        const b = Buffer.alloc(10);
        b[0] = 3;
        b.writeUInt16BE(row.width, 6);
        b.writeUInt16BE(row.height, 8);
        vnc.write(b);
    }
    function requestRefresh(row) {
        // If the local encoder is already rate-limited, the same private
        // restore used at idle can supply an independent decoder anchor.
        // Wait only for this picture's adjacent ticket, not a new picture.
        if (subscription && control?.disabled &&
            (control.canRestart || control.pending?.qp)) row.restart = true;
        else requestFullDesktop(row);
        counters.refresh++;
        counters.requestAt ??= Math.round(now() - start);
        refreshTimer = setTimeout(() => fail('source-refresh'), 1250);
    }

    // Retained pictures reconstruct only the decoder's references. They
    // never own a second local credit or enter the outgoing image queue.
    function decode(row, data, prefix, done) {
        if (!priming && !prefix?.length) return worker.decode(data, row, done);
        if (priming) {
            priming.push({row, data, done});
            return;
        }
        priming = [{row, data, done}]; // counted in the live pending limit
        let cursor = 0;
        function advance() {
            if (closing()) return;
            if (cursor < prefix.length && row.epoch === epoch) {
                const header = {width:row.width, height:row.height, reset:cursor === 0};
                const packet = prefix[cursor];
                prefix[cursor++] = null;
                counters.replayed++;
                worker.decode(packet, header, advance);
                return;
            }
            const live = priming;
            priming = null;
            counters.primedAt = Math.round(now() - start);
            for (const target of live) {
                if (closing()) return;
                if (target.row.epoch === epoch) worker.decode(target.data, target.row, target.done);
                else target.done();
            }
        }
        advance();
    }
    function deliver(msg, b) {
        if (closing()) return;
        if (control?.consume(b)) return;
        if (msg.ticket && subscription && lastSource) {
            const row = lastSource;
            lastSource = null;
            row.ticket = msg.ticket;
            if (row.restart) restart = {row, id:msg.ticket};
            grant(row);
            return;
        }
        lastSource = null;
        if (msg.size) {
            // QEMU can announce the same dimensions for a pull.
            // This alone does not prove the encoder has been retired.
            if (control?.last && lastDirect &&
                (msg.size[0] !== lastDirect.width || msg.size[1] !== lastDirect.height)) {
                control.disable(true);
                drainCredits();
            }
            reset();
        }
        if (msg.handshake && b.length === 12) helloAt = now();
        if (!msg.video) {
            send(b);
            return;
        }
        const v = msg.video;
        if (v.flags) {
            if (counters.refresh && counters.resetsAfter == null) counters.resetsAfter = [];
            if (counters.resetsAfter?.length < 5) counters.resetsAfter.push(Math.round(now() - start));
            reset();
        }
        const row = {width:v.width, height:v.height, epoch, at:now(), consumed:false, ticket:null};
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
        const data = b.subarray(24);
        if (lazy && direct && pass(row, data)) {
            row.consumed = true;
            return;
        }
        if (pending >= 4) return fail('source-depth');
        if (!worker) {
            clearTimeout(retire);
            worker = standby ?? spawnRelay(fail);
            standby = null;
        }
        let prefix;
        if (lazy) {
            // Restart on the current IDR or reconstruct from the last IDR.
            // A truncated prefix cannot be used, even if some deltas remain.
            const key = independent(data);
            if (!key) prefix = history.take();
            else history.clear();
            if (!key && !prefix.length) {
                if (++counters.discarded > 8) return fail('source-refresh');
                if (!refreshTimer) requestRefresh(row);
                row.consumed = true;
                return;
            }
            clearTimeout(refreshTimer);
            refreshTimer = null;
            if (key) counters.independentAt = Math.round(now() - start);
            lazy = false;
            row.reset = key;
        }
        counters.maxPending = Math.max(counters.maxPending, ++pending);
        decode(row, data, prefix, () => {
            if (closing()) return;
            pending--;
            row.consumed = true;
            grant(row);
            if (row.epoch === epoch && !pass(row, data)) {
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
            if (control && reservedFence(b)) return fail('reserved-fence');
            if (helloAt != null && b.length === 12 && b.toString('ascii') === 'RFB 003.008\n') {
                counters.handshake = Math.round(now() - helloAt);
                const ceiling = control ? 86 : 65;
                if (onDemand) pace.noteGreeting(counters.handshake, ceiling);
                if (counters.handshake > ceiling) direct = false;
                helloAt = null;
            }
            if (pace.feedback(b, onDemand && !direct)) { drainCredits(); return schedule(); }
            if (b.length === 10 && b[0] === 150) {
                if (subscription && control?.last) {
                    control.disable(true);
                    drainCredits();
                }
                subscription = b[1] === 1;
            }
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
