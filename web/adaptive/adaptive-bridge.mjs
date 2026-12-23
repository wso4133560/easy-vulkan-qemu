import {AdaptiveWindow, fence, inputKind} from './adaptive-window.mjs';
import {AccessUnitHistory, SourceFramer, update} from './source-framer.mjs';
import {GpuRelay} from './gpu-relay.mjs';

const startCode = Buffer.of(0, 0, 1);
// Less than a 60 Hz interval. Expired candidates always take the original
// path even when the event loop was too busy to fire the timer on time.
const openingWindowMs = 16;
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

// Accept only the QEMU single-slice Annex B form with explicit SPS, PPS
// and IDR, with no trailing NAL. The decoder is reused, never its pixels.
// Unknown layouts deliberately use the original full reset.
function openingFormat(data) {
    if (data.length < 24 || data.readUInt32BE(0) !== 1 || data[4] !== 0x67) return null;
    const pps = data.indexOf(startCode, 5);
    if (pps < 11 || pps > 256 || data[pps - 1] !== 0 || data[pps + 3] !== 0x68) return null;
    const idr = data.indexOf(startCode, pps + 4);
    if (idr < pps + 7 || idr > 384 || data[idr - 1] !== 0 ||
        data[idr + 3] !== 0x65 || idr + 7 > data.length ||
        data.indexOf(startCode, idr + 4) !== -1) return null;
    return Buffer.from(data.subarray(0, idr + 4));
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
    let deferred = null, openingTimer, forceRequested = false;
    let worker = null, pending = 0, encoding = false, latest = null, lastSource = null;
    let epoch = 0, subscription = false, mustReset = true;
    let releaseTimer = null, refreshTimer = null;
    // The opt-in path starts a new reference chain only on demand. Once a
    // decoder is needed it stays warm for the rest of this connection.
    const onDemand = !!(options.onDemand && options.direct);
    let lazy = onDemand;
    const early = onDemand && options.earlyStart === true;
    const history = onDemand ? new AccessUnitHistory(options.historyBytes) : null;
    let priming = null;
    counters.replayed = counters.historyPeak = 0;
    counters.refresh = counters.discarded = counters.prepared = 0;
    const spawnRelay = options.worker || (cb => new GpuRelay(cb));
    let standby = null, retire = null, warmAt = -Infinity;
    let reference = null, candidate = null, warmDecoder = null;
    let openingRevoked = false;
    function continueIDR(target, data, row) {
        const last = warmDecoder;
        warmDecoder = null;
        if (!last || target !== last.worker || last.width !== row.width ||
            last.height !== row.height || !last.format) return false;
        const next = openingFormat(data);
        if (!next || !next.equals(last.format)) return false;
        counters.sameDecoder = (counters.sameDecoder || 0) + 1;
        return true;
    }
    function primeReference() {
        if (candidate || !standby || !reference || history.frames[0] !== reference.data) return;
        const row = candidate = {worker:standby, data:reference.data, ready:false};
        // Decode only the existing independent anchor. A stale, replaced or
        // still busy reference cannot suppress the normal replay.
        const info = reference;
        row.worker.decode(row.data, info, () => {
            if (candidate !== row || standby !== row.worker || stopped) return;
            row.ready = true;
            warmDecoder = {worker:row.worker, width:info.width, height:info.height,
                format:openingFormat(row.data)};
            counters.primeReady = Math.round(now() - start);
        });
        counters.primeRef = (counters.primeRef || 0) + 1;
    }
    // Prepare only the compressed prefix already retained on this connection.
    // One ordered decoder command at a time. No source credit and no output.
    let ahead = null;
    function warmHistory(t) {
        function advance() {
            const item = ahead;
            if (!item || item.advance !== advance || closing()) return;
            if (standby !== item.relay || epoch !== item.epoch || !subscription ||
                history.frames !== item.frames) {
                ahead = null;
                return;
            }
            if (item.sent >= item.limit) {
                item.ready = true;
                return;
            }
            const index = item.sent++;
            try {
                counters.warmed = (counters.warmed || 0) + 1;
                const packet = item.frames[index];
                // Reuse only a completed opening allocation. Submit the new
                // independent reference in full, even if its headers match.
                const reuse = index === 0 && !openingRevoked &&
                    warmDecoder?.leased && continueIDR(item.relay, packet, item);
                if (reuse) counters.reusedAnchor = (counters.reusedAnchor || 0) + 1;
                item.relay.decode(packet, {
                    width:item.width, height:item.height, reset:index === 0 && !reuse,
                }, advance);
            } catch {
                // Never let an optional warm-up kill the direct path.
                if (standby === item.relay) retireStandby();
            }
        }
        ahead = {relay:standby, epoch, started:t, ready:false,
            width:framer.width, height:framer.height,
            frames:history.frames, limit:history.frames.length, sent:0, advance};
        advance();
    }

    // The path is persistently slow, but small originals are still arriving.
    // Never wait for the decoder on this thread. Deliver the next original
    // under the existing three-picture window while it catches up. A hard
    // brake, missed feedback or a new key immediately ends this allowance.
    function drainOriginal(t, age, data) {
        if (!standby || !early || !lazy || !subscription || forceRequested || deferred ||
            candidate || pace.acks < 12 || pace.flight.size > 3 || t - pace.lastAck > 55 ||
            ws.bufferedAmount || pace.bytes + data.length + 41 > 65536 ||
            age > 100 || !history.frames.length || history.frames.length >= 120 ||
            history.bytes + data.length > history.capacity || independent(data)) return false;
        if (!ahead) warmHistory(t);
        if (!ahead || ahead.ready || t - ahead.started >= rawDeadline()) return false;
        counters.bridgeAt ??= Math.round(t - start);
        counters.bridged = (counters.bridged || 0) + 1;
        return true;
    }

    function retireStandby() {
        ahead = null;
        candidate = warmDecoder = null;
        if (early) pace.opening = null;
        clearTimeout(retire);
        const unused = standby;
        standby = null;
        unused?.close();
    }
    function prepareRelay(t, speculative = false) {
        if (worker || standby || !lazy || !direct || t - warmAt < 5000) return;
        warmAt = t;
        // CUDA startup can exceed the entire grace period. Overlap it
        // with a stalled drain. Early mode can decode one acknowledged IDR.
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
        // A prepared decoder may be needed just after the two-second
        // observation period. Only a completed opening offer is eligible.
        // Keep a single timer, never one per input, ACK or video picture.
        let extended = false, keptActive = false;
        function expire() {
            if (stopped || standby !== relay) return;
            // A confirmed transition is using this relay. Do not retire it
            // between two prefix submissions. Keep the existing send cutoff
            // and allow at most one normal idle period for takeover or cleanup.
            if (!keptActive && ahead?.relay === relay && ahead.epoch === epoch &&
                ahead.frames === history.frames && direct && lazy && subscription &&
                !forceRequested && now() - ahead.started < rawDeadline()) {
                keptActive = true;
                counters.keptActive = (counters.keptActive || 0) + 1;
                retire = setTimeout(expire, 2000);
                return;
            }
            if (speculative && early && subscription && direct && lazy &&
                !forceRequested && warmDecoder?.worker === relay && warmDecoder.format) {
                // Cover the existing five-second gap between preparations.
                if (!extended) {
                    extended = true;
                    warmDecoder.leased = !openingRevoked;
                    counters.heldOpening = (counters.heldOpening || 0) + 1;
                    retire = setTimeout(expire, 3000);
                    return;
                }
                // Only a stream of confirmed originals renews the decoder.
                // A lone input, a frozen desktop or stale ACKs cannot do so.
                if (pace.recent.length >= 10 && now() - pace.lastAck <= 90 &&
                    pace.recent.every(r => !r.encoded)) {
                    counters.renewedOpening = (counters.renewedOpening || 0) + 1;
                    retire = setTimeout(expire, 2000);
                    return;
                }
            }
            // An unused opening offer must not defer the normal, later warm-up.
            if (speculative) warmAt = -Infinity;
            retireStandby();
        }
        retire = setTimeout(expire, 2000);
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
        clearInterval(heartbeat);
        clearTimeout(timer);
        clearImmediate(immediate);
        clearTimeout(releaseTimer);
        clearTimeout(refreshTimer);
        clearTimeout(openingTimer);
        deferred = null;
        latest = lastSource = null;
        ackQueue.length = 0;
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
        const row = latest;
        latest = null;
        encodeAdmitted(row, handoff);
    }
    function encodeAdmitted(row, handoff) {
        // Admission has already succeeded. This adjustment can only reduce what
        // we encode and tightens the limits for every subsequent picture.
        if (handoff && pace.refineHandoff()) counters.entryKbps = pace.bps / 1000;
        if (handoff && pace.flight.size) counters.overlap = (counters.overlap || 0) + 1;
        if (row.at >= pace.inputAt && now() < Math.min(pace.inputDeadline, pace.next)) {
            counters.advanced++;
        }
        encoding = true;
        const rate = row.openingBps ? Math.round(row.openingBps * 30 / pace.fps) : pace.encoderRate;
        worker.encode(rate, (data, key) => {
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
        const token = pace.sent(h.length + data.length + 17, !raw, row.openingBps);
        const ack = fence(token);
        send(Buffer.concat([h, data, ack]));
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
        return token;
    }
    // Healthy path: retain the original QEMU access units. A warm NVDEC follows
    // the upstream chain so we can switch immediately, even on a P frame.
    // Do not confuse TCP slow-start on the first intra picture with steady pressure.
    function rawDeadline() { return pace.acks < 6 ? 465 : 165; }
    // A single IDR can spill into the ws write buffer even on a fast link.
    // Stall upstream credit, not user input. Only QEMU's already admitted
    // pictures may follow it during this short grace period.
    const softWindow = 350;
    let burstAt = null, lastExtra = -Infinity;
    function briefBurst(t, bytes = 0) {
        if (!onDemand || !direct || ws.bufferedAmount <= 131072) {
            burstAt = null;
            return false;
        }
        burstAt ??= t;
        return t - burstAt < 120 && Math.max(ws.bufferedAmount, pace.bytes) + bytes <= 262144;
    }
    function releaseOpening(next = null) {
        const held = deferred;
        deferred = null;
        clearTimeout(openingTimer);
        if (!held || closing()) return;
        if (diag) diag.openingMs = Math.round((now() - held.row.at) * 100) / 100;
        // A changed IDR is never folded. Reserve the first independent
        // encode on its own pixels, just ahead of its successor. There
        // is no earlier media in flight and no pending worker operation.
        if (next && !held.row.repeat && !pace.wait(held.row.at, ws.bufferedAmount, true)) {
            next.lead = held.row;
            return;
        }
        if (next && held.row.repeat) counters.folded = (counters.folded || 0) + 1;
        else publish(held.row, held.data, true, true);
        held.row.consumed = true;
        grant(held.row);
    }
    function pass(row, data) {
        if (!options.direct) return false;
        const t = now();
        const age = pace.oldest ? t - pace.oldest.sent : 0;
        const brief = briefBurst(t, data.length + 41);
        const blocked = pace.flight.size >= 6 || (ws.bufferedAmount > 131072 && !brief) ||
            pace.bytes > 262144 || age > rawDeadline() || (pace.acks >= 12 && pace.rtt > 113);
        // Do not open a GPU context on a marginal warning if the same
        // interval also supported a fourth original. Below three quarters
        // of 60 Hz, one extra slot cannot recover the lost cadence.
        // Preparation does not authorize a switch or a larger send window.
        const sustained = onDemand && direct && !blocked && pace.rawLimited(softWindow);
        if (sustained && lazy && !standby) {
            if (t - lastExtra >= softWindow || pace.rawLimited(softWindow, 45)) prepareRelay(t);
            else counters.heldWarm = (counters.heldWarm || 0) + 1;
        }
        const confirmed = !!ahead || (sustained && pace.rawLimited(650));
        const limited = confirmed && (blocked || !drainOriginal(t, age, data));
        const watch = early && subscription && direct && lazy && standby && !blocked && !confirmed;
        const begin = watch ? pace.earlyRate(data.length) : 0;
        if (deferred) {
            const singleSlice = begin && t <= deferred.end && data.length >= 6 &&
                data.length <= 131072 && data.readUInt32BE(0) === 1 &&
                (data[4] === 0x41 || data[4] === 0x61) &&
                data.indexOf(startCode, 5) === -1;
            releaseOpening(singleSlice ? row : null);
        }
        if (direct && (blocked || limited || begin)) {
            if (begin) counters.earlyBudget = Math.round(begin);
            if (limited) counters.limited = (counters.limited || 0) + 1;
            options.sample?.({t:Math.round(t - start), transition:'encode', age:Math.round(age),
                outstanding:pace.flight.size, buffered:ws.bufferedAmount, bytes:pace.bytes,
                acks:pace.acks, rtt:Math.round(pace.rtt)});
            counters.encodeAt ??= Math.round(t - start);
            direct = false;
            mustReset = true;
            counters.switches++;
            pace.enterCompression(begin);
            if (row.lead) row.lead.openingBps = pace.openingRate(begin);
        }
        // The original encoder repeats SPS/PPS on IDR. Never rejoin on
        // an intra picture alone or while an adaptive encode is in flight.
        const key = independent(data);
        if (!direct && !encoding && !blocked && key && pace.index >= 11 &&
            pace.rtt < 66 && pace.flight.size < 4 && t - pace.lastChange > 500 &&
            (!onDemand || pace.mayReturn(early ? data.length + 41 : 0))) {
            direct = true;
            counters.switches++;
            mustReset = true;
            if (latest) counters.replaced++;
            latest = null;
        }
        if (!direct) return false;
        if (mustReset && !key) throw new Error('source-idr');
        if (watch && (row.repeat || row.heavy) && key && pace.opening?.previous && !pace.flight.size) {
            // Keep just the normal compressed history for less than a
            // 60 Hz interval. A changed frame must itself be transmitted.
            history.remember(data, true);
            deferred = {row, data:history.frames[0], end:t + openingWindowMs};
            openingTimer = setTimeout(() => {
                try { releaseOpening(); } catch (e) { fail(e.message); }
            }, openingWindowMs);
            if (row.repeat) counters.duplicates = (counters.duplicates || 0) + 1;
            else counters.largeOpening = (counters.largeOpening || 0) + 1;
            return true;
        }
        const token = publish(row, data, key, true);
        if (lazy && !stopped) {
            history.remember(data, key);
            if (early && key) {
                candidate = null;
                reference = pace.seq === 1 && history.frames[0] ? {
                    token,
                    width:row.width, height:row.height, reset:true, data:history.frames[0]
                } : null;
            }
            if (ahead && history.frames !== ahead.frames) ahead = null;
            if (early && !history.frames.length) candidate = reference = null;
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
            if ((hold && t - burstAt >= 60) || stalled) prepareRelay(t);
            const extra = early && direct && subscription && !hold && !ahead &&
                pace.canFillOriginal(ackQueue.length, ws.bufferedAmount);
            const limit = hold ? 0 : direct && age <= rawDeadline()
                ? Math.max(0, (extra ? 4 : 3) - pace.flight.size) : 4;
            if (extra) {
                lastExtra = t;
                counters.fourth = (counters.fourth || 0) + 1;
            }
            for (let i = 0; i < limit && ackQueue.length; i++) {
                vnc.write(ackQueue.shift());
                counters.localAck++;
            }
            if (ackQueue.length) releaseTimer = setTimeout(drainCredits, hold ? 6 : 18);
        });
    }
    function reset() {
        epoch++;
        ahead = null;
        lastExtra = -Infinity;
        candidate = reference = null;
        mustReset = true;
        latest = null;
        history?.clear();
        counters.reset++;
    }
    function requestRefresh(row) {
        // RFB FramebufferUpdateRequest, incremental=false. Even a stationary
        // desktop must produce a new, complete image. No input is synthesized.
        if (vnc.destroyed || vnc.writableLength > 65536) throw new Error('local-backlog');
        const b = Buffer.alloc(10);
        b[0] = 3;
        b.writeUInt16BE(row.width, 6);
        b.writeUInt16BE(row.height, 8);
        vnc.write(b);
        counters.refresh++;
        counters.requestAt ??= Math.round(now() - start);
        refreshTimer = setTimeout(() => fail('source-refresh'), 1250);
    }

    // Retained pictures reconstruct only the decoder's references. They
    // never own a second local credit or enter the outgoing image queue.
    function decode(row, data, prefix, done) {
        const before = ahead;
        ahead = null;
        if (!priming && !prefix?.length) return worker.decode(data, row, done);
        if (priming) {
            priming.push({row, data, done});
            return;
        }
        priming = [{row, data, done}]; // counted in the live pending limit
        const reuse = early && candidate?.ready && candidate.worker === worker &&
            candidate.data === prefix[0];
        // The helper is FIFO. Even an outstanding warm decode precedes all
        // commands below. Its stale callback cannot advance a detached prefix.
        const warmed = before && before.frames === prefix && before.relay === worker &&
            before.epoch === row.epoch && before.width === row.width &&
            before.height === row.height ? before.sent : 0;
        let cursor = warmed || (reuse ? 1 : 0);
        if (warmed) counters.usedWarm = (counters.usedWarm || 0) + warmed;
        if (reuse) {
            warmDecoder = null;
            counters.primeUsed = (counters.primeUsed || 0) + 1;
        }
        candidate = reference = null;
        function advance() {
            if (closing()) return;
            if (cursor < prefix.length && row.epoch === epoch) {
                const packet = prefix[cursor];
                const header = {width:row.width, height:row.height,
                    reset:cursor === 0 && !(early && continueIDR(worker, packet, row))};
                prefix[cursor++] = null;
                counters.replayed++;
                worker.decode(packet, header, advance);
                return;
            }
            if (row.lead) {
                const lead = row.lead;
                row.lead = null;
                if (lead.epoch === epoch) {
                    // The relay is FIFO. Enqueue encode on the decoded
                    // full picture BEFORE any decode can replace it.
                    counters.transcodedLead = (counters.transcodedLead || 0) + 1;
                    encodeAdmitted(lead, true);
                }
                lead.consumed = true;
                grant(lead);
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
        if (msg.ticket && subscription && lastSource) {
            const row = lastSource;
            lastSource = null;
            row.ticket = msg.ticket;
            grant(row);
            return;
        }
        if (options.sample && lastSource && !msg.ticket) {
            // A non-continuous initial framebuffer update carries no
            // upstream credit. Record the boundary, never invent a ticket.
            counters.noTicket = (counters.noTicket || 0) + 1;
            counters.lastUnticketed = counters.source;
        }
        lastSource = null;
        if (deferred && (!msg.video || msg.video.flags)) releaseOpening();
        if (msg.size) {
            // The server can report its initial desktop geometry before
            // offering any picture. Only an existing anchor can be revoked.
            if (reference || candidate || warmDecoder) openingRevoked = true;
            else if (early && !pace.acks) counters.initialGeometry = (counters.initialGeometry || 0) + 1;
            warmDecoder = null;
            if (early) {
                pace.opening = null;
            }
            reset();
        }
        if (msg.handshake && b.length === 12) helloAt = now();
        if (!msg.video) {
            send(b);
            return;
        }
        const v = msg.video;
        const admissible = early && v.flags && !forceRequested && pace.opening &&
            !pace.opening.previous && warmDecoder?.format && candidate?.ready &&
            standby === candidate.worker && subscription && direct && lazy &&
            pace.acks === 1 && !pace.flight.size && history.frames.length === 1 &&
            candidate.data === history.frames[0] && candidate.data.length <= 65536 &&
            warmDecoder.width === v.width && warmDecoder.height === v.height;
        const repeat = !!(admissible && candidate.data.equals(b.subarray(24)));
        const length = b.length - 24;
        const heavy = !!(admissible && !repeat && length >= 16000 && length <= 65536 &&
            length <= history.capacity && pace.opening.rate < 2600 &&
            length * 8 >= 110 * pace.opening.rate && ws.bufferedAmount === 0 &&
            openingFormat(b.subarray(24))?.equals(warmDecoder.format));
        if (v.flags) {
            forceRequested = false;
            if (counters.refresh && counters.resetsAfter == null) counters.resetsAfter = [];
            if (counters.resetsAfter?.length < 5) counters.resetsAfter.push(Math.round(now() - start));
            reset();
        }
        const row = {width:v.width, height:v.height, epoch, at:now(), consumed:false, ticket:null, repeat, heavy};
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
            row.consumed = deferred?.row !== row;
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
            if (!key) {
                prefix = history.take();
            } else {
                // A periodic IDR can supersede a partially replayed GOP.
                // The first reply is proven once its successor is queued
                // (or the whole prefix is ready). Reuse only the decoder.
                // The new independent picture still goes through the FIFO,
                // and the outgoing stream still begins with a full reset.
                if (ahead && !v.flags && !forceRequested && ahead.frames === history.frames &&
                    ahead.relay === worker && ahead.epoch === row.epoch &&
                    (ahead.sent > 1 || ahead.ready)) {
                    warmDecoder = {worker, width:ahead.width, height:ahead.height,
                        format:openingFormat(ahead.frames[0])};
                }
                history.clear();
            }
            if (!key && !prefix.length) {
                if (++counters.discarded > 8) return fail('source-refresh');
                if (!refreshTimer) requestRefresh(row);
                row.consumed = true;
                return;
            }
            clearTimeout(refreshTimer);
            refreshTimer = null;
            if (key) counters.independentAt = Math.round(now() - start);
            if (key) candidate = reference = null;
            lazy = false;
            row.reset = key && !(early && continueIDR(worker, data, row));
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
            if (helloAt != null && b.length === 12 && b.toString('ascii') === 'RFB 003.008\n') {
                counters.handshake = Math.round(now() - helloAt);
                if (onDemand) pace.noteGreeting(counters.handshake);
                if (counters.handshake > 65) direct = false;
                helloAt = null;
            }
            const before = pace.acks;
            if (pace.feedback(b, onDemand && !direct)) {
                // A cold relay can still be opening when the last original
                // is acknowledged. Reuse the normal two-delivery estimator
                // before that live sample ages out behind local GPU work.
                if (early && !direct && mustReset && !encoding && counters.direct &&
                    before !== pace.acks && !pace.flight.size && pace.refineHandoff()) {
                    counters.entryKbps = pace.bps / 1000;
                    counters.drainedAt = Math.round(now() - start);
                }
                // If more pictures arrived before this receipt, opening
                // a CUDA context can compete with the source's own cold start.
                // Leave that path to normal backpressure and avoid the race.
                if (early && direct && lazy && !before && pace.acks === 1 &&
                    reference && reference.token === b.readBigUInt64BE(9) &&
                    history.frames.length === 1 && history.frames[0] === reference.data &&
                    pace.firstBudget()) {
                    prepareRelay(now(), true);
                    if (standby) {
                        try { primeReference(); } catch { retireStandby(); }
                    }
                }
                drainCredits();
                return schedule();
            }
            if (early && b.length === 10 && b[0] === 3 && !b[1] && pace.acks) {
                ahead = null;
                openingRevoked = true;
                forceRequested = true;
                if (deferred) releaseOpening();
            }
            if (b.length === 10 && b[0] === 150) {
                if (deferred) releaseOpening();
                if (early && subscription) {
                    openingRevoked = true;
                    warmDecoder = candidate = reference = null;
                    pace.opening = null;
                }
                lastExtra = -Infinity;
                ahead = null;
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
                    if (early && !deferred && direct && lazy && subscription && standby) pace.anticipateInput();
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
