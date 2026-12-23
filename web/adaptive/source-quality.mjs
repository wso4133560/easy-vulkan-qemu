// Opt-in private relay to QEMU only. A request and its echo never acknowledge
// a frame. The independent status Fence follows a completed encoder job.
const request = 0x80000000;
const query = 0x45565135, status = 0x45565136, still = 0x45565137, settle = 0x45565138;

// noVNC sends each ClientFence as one binary message. The private
// exchange is scoped to this local relay and must not be proxied back.
export function reservedFence(b) {
    if (b[0] !== 248 || b.length < 13 || b[8] !== 16) return false;
    const tag = b.readUInt32BE(9);
    return tag === query || tag === status || tag === still || tag === settle;
}
const managedBytes = 49152;
const depth = base => Math.min(6, Math.max(4, Math.ceil((base + 16) * .06)));
const valid = qp => qp === 0 || (Number.isInteger(qp) && qp >= 21 && qp <= 46);
function packet(tag, token, qp, flags) {
    const b = Buffer.alloc(25);
    b[0] = 248;
    b.writeUInt32BE(flags, 4);
    b[8] = 16;
    b.writeUInt32BE(tag, 9);
    b.writeUInt32BE(qp, 13);
    b.writeBigUInt64BE(token, 17);
    return b;
}

export class SourceQuality {
    constructor(vnc, now, counters, sample) {
        this.vnc = vnc;
        this.now = now;
        this.start = now();
        this.counters = counters;
        this.sample = sample;
        this.ready = false;
        this.disabled = false;
        this.pending = null;
        this.last = 0n;
        this.qp = 0;
        this.lastChange = this.lastRaise = -Infinity;
        this.cool = 0;
        this.initialUntil = -Infinity;
        this.delivery = null;
        this.pause = null;
        this.stillAt = -Infinity;
        this.probeAt = this.wireAt = -Infinity;
        counters.transportSent = counters.transportSeen = 0;
        counters.controlRequests = counters.controlApplied = counters.controlMax = 0;
        counters.controlDenied = counters.controlTimeout = 0;
    }

    consume(b) {
        if (b.length !== 25 || b[0] !== 248 || b[8] !== 16) return false;
        const flags = b.readUInt32BE(4), tag = b.readUInt32BE(9);
        const id = b.readBigUInt64BE(17), qp = b.readUInt32BE(13);
        if (!id || id > this.last) return false;
        if ((tag === query || tag === still || tag === settle) && flags === 0) return true;
        if (tag !== status || flags !== request) return false;
        if (this.vnc.destroyed || this.vnc.writableLength > 65536) throw new Error('local-backlog');
        this.vnc.write(packet(status, id, qp, 0));
        if (id !== this.pending?.id) return true;
        const settled = this.pending.settling && qp === 0;
        if (!valid(qp) || (!settled && qp !== this.pending.qp)) {
            this.counters.controlDenied++;
            if (qp !== 0xffffffff || this.qp) throw new Error('quality-status');
            this.pending = null;
            this.disable();
            return true;
        }
        const t = this.now(), lag = Math.round(t - this.pending.at);
        if (settled) this.counters.controlSettled = (this.counters.controlSettled || 0) + 1;
        if (this.pending.handoff) {
            this.counters.recoveredKey = (this.counters.recoveredKey || 0) + 1;
        } else if (this.pending.restore || settled) {
            this.stillAt = t;
            this.counters.sharpened = (this.counters.sharpened || 0) + 1;
        }
        this.ready = !this.disabled;
        this.pending = null;
        this.counters.controlApplied++;
        if (!qp) this.delivery = null;
        if (this.qp !== qp) {
            this.lastChange = t;
            this.qp = qp;
        }
        this.counters.controlMax = Math.max(this.counters.controlMax, qp);
        this.counters.controlLast = qp;
        this.sample?.({t:Math.round(t-this.start), transition:'quality', qp, lag});
        return true;
    }

    // RFB feedback can include a whole presentation turn. On a long path
    // sample the transport behind an actual picture, in the same direction
    // and on the same socket. It never returns either kind of frame credit.
    afterFrame(ws, pace, bytes) {
        if (!this.ready || this.disabled || !pace.measured || pace.rawBase <= 50 ||
            bytes < 4096 || ws.readyState !== 1 || ws.bufferedAmount > 65536 ||
            typeof ws.ping !== 'function') return;
        const t = this.now();
        if (t - this.probeAt < (this.echo ? 900 : 420)) return;
        if (!this.onPong) {
            this.wire = ws;
            this.onPong = data => {
                const row = this.echo;
                if (!row || !Buffer.isBuffer(data) || !row.tag.equals(data)) return;
                this.echo = null;
                const at = this.now(), delay = at - row.t;
                this.counters.transportSeen++;
                this.sample?.({t:Math.round(row.t - this.start), echo:Math.round(delay * 100)/100, bytes:row.bytes});
                // Only positive evidence of ample headroom is useful. A
                // delayed pong might simply reflect a busy browser or proxy.
                const clear = delay >= row.base - 10 && delay <= row.base + Math.min(5, row.bytes / 2400);
                this.wireGood = clear && at - this.wireAt < 750;
                this.wireAt = clear ? at : -Infinity;
            };
            ws.on('pong', this.onPong);
        }
        const tag = Buffer.alloc(8);
        tag.write('EVRA');
        tag.writeUInt32BE(++this.counters.transportSent >>> 0, 4);
        this.probeAt = t;
        this.echo = {tag, bytes, t, base:pace.rawBase};
        ws.ping(tag);
    }

    headroom(pace) {
        return this.wireGood && this.now() - this.wireAt <= 560 &&
            pace.rtt <= pace.rawBase + 21;
    }

    closeWire() {
        if (this.onPong) this.wire.off('pong', this.onPong);
        this.onPong = this.wire = this.echo = null;
        this.wireGood = false;
        this.wireAt = -Infinity;
    }

    disable(retired = false) {
        this.closeWire();
        // An already admitted job can still apply its QP. Wait for its
        // outcome and request the original settings on the next live
        // ticket. Resize/unsubscribe retire the old encoder in QEMU.
        if (retired) {
            this.pending = null;
            this.qp = this.counters.controlLast = 0;
        }
        this.resetWait();
        this.delivery = null;
        this.disabled = true;
        this.ready = false;
    }

    ask(id, qp, restore = false) {
        if (restore && (qp !== 0 || !(this.canSharpen || this.canRestart))) return;
        if ((this.disabled && qp) || this.pending || id <= this.last || !valid(qp)) return;
        const t = this.now();
        if (this.vnc.destroyed || this.vnc.writableLength > 65536) throw new Error('local-backlog');
        this.vnc.write(packet(restore ? still : query, id, qp, request));
        this.pending = {id, qp, at:t, restore, handoff:restore && this.disabled};
        this.last = id;
        this.counters.controlRequests++;
    }

    // Called on release attempts only. Keep the original viewer limit, plus
    // QEMU's two credits. A missing status never blocks ordinary delivery.
    onCredit(id, pace, stalled, buffered) {
        const t = this.now(), age = pace.oldest ? t - pace.oldest.sent : 0;
        if (this.pending) {
            if (id > this.pending.id && t - this.pending.at > 1050) {
                this.counters.controlTimeout++;
                if (this.qp || this.pending.qp) throw new Error('quality-timeout');
                this.pending = null;
                this.disable();
            }
            return;
        }
        if (this.disabled) {
            if (this.qp && id > this.last) this.ask(id, 0);
            return;
        }
        if (!this.ready) {
            if (!this.last) this.ask(id, 0);
            return;
        }
        // A deadline breach belongs to the decoder handoff. Do not
        // spend its live ticket on another change in the wrong direction.
        if (!this.usable(pace, buffered) || t - this.lastChange < 270 ||
            id <= this.last || !pace.flight.size) return;
        if (this.initialQuality(id, pace, t)) return;
        if (pace.acks < 6) return;
        const base = pace.rawBase, elapsed = t - this.lastChange;
        const a = pace.recent;
        const qp = this.qp || 20;
        const burst = buffered > 131072 || stalled && age >= Math.max(92, base + 48);
        const recent = a.slice(-10);
        const span = recent.length ? pace.lastAck - recent[0].t : 0;
        const last = a.at(-1);
        const delivery = recent.length > 1 ? last.t - recent.at(-2).t : 0;
        // Separate a single large IDR from a delivery stall on ordinary
        // pictures. Delay on a small P picture is also queue evidence.
        const ordinary = recent.slice(-7,-1);
        const normal = ordinary.length ?
            ordinary.reduce((sum, row) => sum + row.bytes, 0) / ordinary.length : 0;
        const delayed = last && last.full && last.rtt >= base + 38 && delivery >= 36 &&
            last.bytes < normal * 1.9 && last.t > this.lastChange + 95;
        // Do not cut quality for a single large reference by itself.
        // A persistent stall or delay on an ordinary frame still wins.
        const big = normal > 0 && pace.oldest?.bytes >= normal * 1.9;
        const hard = (burst && age >= Math.max(98, base + (big ? 96 : 52))) || delayed;
        if (last?.full && delivery >= 26 && last.rtt > base + 23 &&
            last.t > this.lastChange + 60 && last.t > (this.delivery?.at ?? -Infinity)) {
            this.observe(last.bytes, delivery, last.t);
        }
        const limited = pace.rawLimited(330) && recent[0]?.t > this.lastChange + 60;
        const enough = recent.length === 10 && recent[0].t > this.lastChange + 70;
        const lastFive = recent.slice(-5);
        // A short watcher stall can stretch the five-ACK window just as
        // the path recovers. Suppress only the early hint if two replies
        // are back at 60 Hz and queue delay is already falling. Keep the
        // longer congestion test and the hard stall path independent.
        const draining = lastFive.length === 5 && last.rtt <= base + 21 &&
            last.t - lastFive[2].t <= 35 && lastFive[2].rtt - last.rtt >= 8 &&
            lastFive[2].rtt > lastFive[3].rtt && lastFive[3].rtt > last.rtt;
        const early = qp === 20 && !draining && lastFive.length === 5 &&
            lastFive[0].t > this.lastChange + 60 &&
            lastFive.every(x => x.full && x.rtt > base + 11) &&
            last.t - lastFive[0].t >= 83;
        const congested = early || enough && span > 207 && pace.rtt > base + 10 &&
            recent.filter(row => row.full).length >= 7;
        const train = qp > 20 && lastFive.length === 5 && lastFive[0].t > this.lastChange + 75 &&
            lastFive.every(row => row.full && row.rtt > base + 18 &&
                row.bytes > normal * .5 && row.bytes < normal * 1.85) &&
            last.t - lastFive[0].t > 105 && last.rtt > base + 37;
        // A long path can saturate its byte window while delay remains
        // moderate. Only order a reduction with full-window evidence.
        const restricted = this.qp && enough && span >= 169 && pace.rtt > base + 8 &&
            recent.filter(row => row.full).length >= 8 &&
            normal * (depth(base) - 1) >= managedBytes * .93;
        const pressure = (congested || restricted) && (!this.headroom(pace) || span > 216);
        if (hard || limited || pressure || train) {
            const jump = Math.max(4, Math.min(13, Math.round(6 * Math.log2(delivery / 13))));
            let step = qp === 20 ? 7 : 3;
            if (restricted && !limited && !congested) step = 2;
            if (train) step = Math.max(5, jump);
            if (hard) step = qp === 20 ? 15 : delayed ? jump : 6;
            if (qp < 46) {
                this.cool = t - this.lastRaise < 1200 ? t + 2250 : t + 960;
                this.ask(id, Math.min(46, qp + step));
            }
            return;
        }
        if (!this.qp || !enough || t < this.cool || elapsed < 590 ||
            pace.rtt > base + 21 || span > 171 || t - pace.lastAck > 42) return;
        const step = this.recovery(pace, elapsed);
        if (!step) return;
        this.lastRaise = t;
        this.ask(id, qp - step <= 20 ? 0 : qp - step);
    }

    initialQuality(id, pace, t) {
        // A restored still can also supply a recent, known full-size
        // observation. Do not carry the previous QP across a pause; a
        // changed connection must be allowed to keep original quality.
        const opening = pace.acks === 1 && this.lastChange < 0;
        const resuming = !this.qp && t - this.stillAt <= 6000 &&
            this.lastChange === this.stillAt;
        if (pace.greeting && (opening || resuming)) {
            const first = opening ? pace.recent[0] : pace.recent.findLast(row =>
                Math.abs(row.t - row.rtt - this.stillAt) < 28 && row.bytes >= 16000);
            // A tiny button-state picture can precede the first moving frame.
            const motion = [...pace.flight.values()].find(row => row.bytes >= 4096);
            if (first && motion && !first.encoded && first.bytes >= 16000 &&
                first.rtt >= pace.greeting + 42 && first.rtt <= pace.greeting + 430 &&
                motion.sent - first.t > 70 && t - first.t <= (opening ? 2500 : 6000) &&
                motion.bytes < first.bytes) {
                this.observe(first.bytes, first.rtt - pace.greeting, first.t);
                const projected = (first.rtt - pace.greeting) * motion.bytes / first.bytes;
                if (projected > 19) {
                    const extra = Math.max(5, Math.min(21, Math.round(6 * Math.log2(projected / 12))));
                    this.cool = t + 780;
                    // The initial full desktop is already acknowledged.
                    // Only use its estimate if one motion frame is small
                    // enough to drain in about two presentation periods.
                    if (projected <= 33) this.initialUntil = t + pace.rawBase + 80;
                    if (opening) this.counters.controlStart = 20 + extra;
                    else this.counters.controlResume = 20 + extra;
                    this.ask(id, 20 + extra);
                    return true;
                }
            }
        }
        return false;
    }

    observe(bytes, ms, at) {
        // This is only a short-lived estimate of serialized delivery,
        // never a claim about the link capacity. Ignore batched feedback.
        if (bytes < 1000 || ms < 26 || ms > 430) return;
        const rate = bytes / ms;
        if (rate >= 75 && rate <= 3000) this.delivery = {at, rate};
    }

    recovery(pace, elapsed) {
        // An ACK may wait for local presentation. Use both cadence and
        // confirmed bytes. Larger pictures (including periodic IDRs) can
        // demonstrate spare capacity without injecting any test traffic.
        const rows = pace.recent.slice(-24);
        if (rows.length < 24 || rows[0].t < this.lastChange + 50 ||
            pace.lastAck - rows[0].t > 414) return 0;
        const base = pace.rawBase;
        let bytes = 0, best = 0, late = 0;
        for (const row of rows) {
            bytes += row.bytes;
            best = Math.max(best, row.bytes / Math.max(4, row.rtt - base + 3));
            if (row.rtt > base + 23) late++;
        }
        if (late > 2) return 0;
        if (this.headroom(pace)) return 3;
        const demand = (bytes / rows.length) * 60 / 1000;
        // Check the remaining window just before adding another frame.
        // Do not pin a path whose timing has returned to propagation delay.
        const fit = managedBytes * .90 / ((bytes / rows.length) * (depth(base) - 1));
        const maximum = pace.rtt <= base + 8 ? 3 :
            Math.min(3, Math.floor(6 * Math.log2(fit)));
        if (maximum < 1) return 0;
        if (this.delivery && this.now() - this.delivery.at <= 4800) {
            const room = this.delivery.rate * .86 / demand;
            if (room >= 1.15) {
                return Math.max(1, Math.min(maximum, Math.floor(5 * Math.log2(room))));
            }
            if (elapsed < 2500) return 0;
        }
        if (best > demand * 1.63) return Math.min(maximum, best > demand * 2.3 ? 3 : 2);
        // A sender using less than the available link cannot measure
        // the full capacity. Permit one conservative probe at a time.
        const trim = Math.max(base, Math.min(pace.greeting || base, base + 5));
        const clean = rows.filter(row => row.rtt <= trim + 11).length;
        if (clean >= 20 && elapsed >= 900) return 1;
        return elapsed >= 1650 && this.qp >= 27 && pace.rtt < base + 20 ? 1 : 0;
    }

    limit(pace, held) {
        // Budget for propagation, a normal picture and a scheduling turn.
        // Never spend a slot that the other admitted QEMU job might use.
        const base = pace.rawBase, t = pace.now();
        const fresh = t - pace.lastAck < 55;
        const initial = this.qp && t <= this.initialUntil && this.delivery &&
            pace.bytes <= this.delivery.rate * (base + 8) &&
            (!pace.oldest || t - pace.oldest.sent <= base + 42);
        const moderate = this.qp && pace.bytes <= managedBytes &&
            (initial || (fresh && pace.rtt <= base + 22));
        // Original video may need more than 48 KiB for five normal
        // pictures. Require a clean long path and keep the hard bounds.
        // A single downgrade must not lock a recovered high-delay
        // path to the smaller window and thereby prevent recovery.
        const wide = base > 50 && pace.measured && fresh && pace.bytes <= 98304 &&
            (this.headroom(pace) || (this.qp ? pace.rtt <= base + 8 && pace.recent.length >= 8 &&
                pace.recent.slice(-8).every(row => row.rtt <= base + 12)
                : pace.rtt <= base + 12));
        if (moderate || wide) {
            return Math.min(held >= 2 ? 6 : 5, depth(base));
        }
        return 3;
    }

    resetWait() {
        this.pause = null;
    }

    // A short blackout on an ordered link cannot be repaired by encoding
    // more frames behind the same stalled bytes. Keep both local credits
    // parked. Never extend the deadline as individual receipts trickle in.
    pauseCredits(pace, buffered) {
        if (!this.ready || this.disabled || pace.bytes > 262144 ||
            buffered > 131072 || pace.flight.size > 6) {
            this.resetWait();
            return false;
        }
        const t = this.now(), oldest = pace.oldest;
        const count = key => { this.counters[key] = (this.counters[key] || 0) + 1; };
        if (this.pause) {
            if (!oldest || oldest.sent > this.pause.at) {
                this.resetWait();
                count('cleared');
                return false;
            }
            if (t < this.pause.until) return true;
            this.resetWait();
            count('expired');
            return false;
        }
        if (pace.acks < 8 || pace.flight.size < 3 || t - pace.lastAck < 135 ||
            t - oldest.sent < 180 || t - oldest.sent > 410) return false;
        this.pause = {at:t, until:oldest.sent + 930};
        count('waits');
        return true;
    }

    get canSettle() {
        return this.ready && !this.disabled && !!this.pending &&
            !this.pending.restore && !this.pending.settling && !!(this.qp || this.pending.qp);
    }

    // The last quality change may have no following picture. Settle
    // only an unsubmitted job using a live local credit. The original
    // result remains authoritative if the worker won this race.
    settle(id) {
        if (!this.canSettle || id < this.last) return;
        if (this.vnc.destroyed || this.vnc.writableLength > 65536) throw new Error('local-backlog');
        this.vnc.write(packet(settle, id, 0, request));
        this.pending.settling = true;
        this.pending.at = this.now();
        this.last = id;
        this.counters.controlSettles = (this.counters.controlSettles || 0) + 1;
    }

    get canRestart() {
        return this.disabled && this.qp > 0 && !this.pending;
    }

    get canSharpen() {
        return this.ready && !this.disabled && !this.pending && this.qp > 0;
    }

    // A full window forbids a new picture. It does not by itself imply
    // that quality control has failed or that another GPU session is needed.
    usable(pace, buffered, needsSlot = true) {
        if (!this.ready || this.disabled || buffered > 131072 || pace.bytes > 262144 ||
            (needsSlot ? pace.flight.size >= 6 : pace.flight.size > 6)) return false;
        const t = this.now();
        const age = pace.oldest ? t - pace.oldest.sent : 0;
        if (age > 410 || this.qp === 46 && t - this.lastChange > 550 &&
            (pace.rawLimited(375) || age > 190)) return false;
        return true;
    }
}
