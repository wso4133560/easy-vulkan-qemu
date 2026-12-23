// Byte and outstanding-frame limits are both needed: WS.bufferedAmount does
// not include the TCP send queue. Fence responses measure RFB progress,
// not presentation. Once encoded, every reference picture must go on the wire.
export const levels = [
    [210, 18], [290, 24], [390, 32], [520, 42], [700, 53], [920, 58],
    [1220, 60], [1620, 60], [2100, 60], [2800, 60], [3650, 60],
    [4700, 60], [6000, 60],
];

export const marker = 0x45565133; // EVQ3, outside the QEMU serial namespace.
export function fence(id, request = true) {
    const b = Buffer.alloc(17);
    b[0] = 248;
    b.writeUInt32BE(request ? 0x80000001 : 1, 4);
    b[8] = 8;
    b.writeBigUInt64BE(id, 9);
    return b;
}

export function inputKind(b) {
    if (b[0] === 5 && (b.length === 6 || (b.length === 7 && (b[1] & 128)))) {
        return 'pointer';
    }
    if ((b[0] === 4 && b.length === 8) ||
        (b[0] === 255 && b[1] === 0 && b.length === 12)) return 'key';
    return '';
}

export class AdaptiveWindow {
    constructor(now = () => performance.now()) {
        this.now = now;
        this.flight = new Map();
        this.index = 4;
        this.base = 85;
        this.measured = false;
        this.next = 0;
        this.lastSend = -Infinity;
        this.bytes = 0;
        this.seq = 0;
        this.rtt = 0;
        this.inputDeadline = 0;
        this.inputAt = -Infinity;
        this.lastChange = now();
        this.lastAck = -Infinity;
        this.good = 0;
        this.slow = 0;
        this.peak = 0;
        this.peakBytes = 0;
        this.up = this.down = this.acks = 0;
        this.minLevel = this.maxLevel = this.index;
        this.recent = [];
        this.budget = Infinity;
        this.probeAt = 0;
        this.greeting = this.originalBase = this.probes = 0;
        this.resetFloor = false;
        this.lastFloor = now();
        this.recoveryUntil = -Infinity;
    }

    // The RFB greeting is small. On a link already limited at connect
    // time, even the smallest full desktop may overstate propagation.
    noteGreeting(ms, ceiling = 65) {
        if (ms >= 12 && ms <= ceiling) this.greeting = ms;
    }
    get rawBase() {
        return Math.min(this.greeting || Infinity, this.originalBase || Infinity, this.base);
    }

    get bps() { return Math.min(this.budget, levels[this.index][0] * 1000); }
    get fps() { return levels[this.index][1]; }
    // The worker's NVENC time base is always 30. Match bits/picture to
    // real cadence; a second budget uses actual output bytes, including IDRs.
    get encoderRate() { return Math.round(this.bps * 30 / this.fps); }
    get limit() { return Math.min(6, Math.max(2, Math.ceil(this.base * this.fps / 1000) + 1)); }
    get byteLimit() { return Math.max(6000, Math.min(98304, this.bps * (this.base + 50) / 8000)); }
    get oldest() { return this.flight.values().next().value; }

    change(delta, t) {
        const next = Math.min(levels.length - 1, Math.max(0, this.index + delta));
        if (this.index !== next) {
            if (next > this.index) this.up++; else this.down++;
            this.index = next;
            this.maxLevel = Math.max(next, this.maxLevel);
            this.minLevel = Math.min(next, this.minLevel);
        }
        this.good = this.slow = 0;
        this.lastChange = t;
    }

    feedback(b, adaptive = false) {
        if (b.length !== 17 || b[0] !== 248 || b[8] !== 8 ||
            b.readUInt32BE(4) !== 1 || b.readUInt32BE(9) !== marker) return false;
        const id = b.readBigUInt64BE(9);
        const row = this.flight.get(id);
        if (!row) return true; // stale or duplicate; never release a QEMU ticket
        this.flight.delete(id);
        this.bytes -= row.bytes;
        const t = this.now();
        const rtt = Math.max(1, t - row.sent);
        if (row.encoded && this.resetFloor) {
            // A new path can change propagation delay and throughput at
            // once. Retire the raw path's RTT history on the first new ACK.
            this.measured = false;
            this.resetFloor = false;
            this.rtt = this.good = this.slow = 0;
            this.lastChange = this.lastFloor = t;
            this.recent.length = 0;
        }
        if (!this.measured || rtt < this.base) {
            this.base = Math.min(160, Math.max(12, rtt));
            this.lastFloor = t;
            this.measured = true;
        }
        this.rtt = this.rtt ? 0.8 * this.rtt + 0.2 * rtt : rtt;
        this.acks++;
        this.recent.push({t, bytes:row.bytes, rtt, encoded:row.encoded, full:this.flight.size >= 2});
        while (this.recent.length > 90 || this.recent[0].t < t - 850) this.recent.shift();
        if (t - this.lastAck > 450) this.good = 0;
        this.lastAck = t;
        // A full acknowledgement window can hide overload: the viewer
        // stalls at a lower FPS without ever reaching a long timeout.
        const span = t - this.recent[0].t;
        // A permanently higher route latency must not pin the lowest
        // tier. Only raise a stale floor on a drained, stable short window.
        if (row.encoded && span >= 690 && t - this.lastFloor >= 2250 &&
            this.flight.size < this.limit - 2) {
            const floor = Math.min(...this.recent.map(s => s.rtt));
            if (floor > this.base + 26 && floor + 24 > this.rtt) {
                this.base = Math.min(160, floor, this.base + 50);
                this.lastFloor = t;
            }
        }
        // Batched TCP deliveries need a recovery path that does not require
        // dozens of consecutive low-RTT ACKs. Arm only after entering one
        // of the three lowest encoded tiers, never on the original path.
        if (row.encoded && this.index <= 2) this.recoveryUntil = t + 5500;
        const recovering = row.encoded && t < this.recoveryUntil && this.index <= 4;
        if (recovering && this.index < 4 && t - this.lastChange >= 780 && span >= 610 &&
            this.recent.length >= Math.max(6, this.fps * span / 1000 * .60)) {
            const delays = this.recent.map(s => s.rtt).sort((a,b) => a - b);
            const drained = delays[0] < this.base + 25;
            const typical = delays[Math.floor(delays.length / 2)] < this.base + 59;
            const tail = delays[Math.floor(delays.length * .85)] < this.base + 114;
            if (drained && typical && tail && this.rtt < this.base + 95) {
                this.budget = Infinity;
                this.change(1, t);
                return true;
            }
        }
        if (this.budget < Infinity && t >= this.probeAt) {
            this.budget = Infinity;
            this.lastChange = t;
        }
        if (row.encoded && (!recovering || this.index >= 4) && span > 660 && this.recent.length >= 6 &&
            t - this.lastChange > 875 && this.rtt > this.base + 16) {
            const bytes = this.recent.slice(1).reduce((n,s) => n + s.bytes, 0);
            const delivered = bytes * 8000 / span;
            // NVENC need not fill its target on every group of pictures.
            // Near full cadence and a small queue, undershoot alone is not
            // a capacity estimate. Larger delays still apply immediately.
            const keepingUp = adaptive && this.rtt <= this.base + 28 &&
                (this.recent.length - 1) * 1000 >= .94 * this.fps * span;
            if (!keepingUp && delivered < this.bps * .985) {
                this.budget = Math.max(210000, Math.round(delivered * .86 / 10000) * 10000);
                this.probeAt = t + 6800;
                const index = levels.findIndex(([k]) => k * 1000 >= this.budget);
                this.change(Math.min(0, index - this.index), t);
            }
        }
        const delayed = rtt > this.base + (recovering ? 86 : 52);
        this.slow = delayed ? this.slow + 1 : 0;
        this.good = rtt <= this.base + 32 && this.rtt <= this.base + 18 ? this.good + 1 : 0;
        if (t - this.lastChange >= 420 && (rtt > this.base + 180 || this.slow >= (recovering ? 3 : 2))) {
            this.change(rtt > this.base + 180 ? -2 : -1, t);
        } else if (this.index < levels.length - 1 && this.budget === Infinity && this.good >= Math.max(9, Math.floor(this.fps * 0.65)) &&
                   t - this.lastChange >= 1250 &&
                   (!adaptive || this.index < 10 || this.mayReturn())) {
            this.change(1, t);
        } else if (adaptive && row.encoded) {
            this.probeRestored();
        }
        return true;
    }

    // Enter the encoder near the recently delivered payload rate, with
    // headroom for the new IDR, transport overhead and input responses.
    enterCompression() {
        const t = this.now(), span = t - this.recent[0]?.t;
        let index = 4;
        if (this.recent.length >= 4 && span > 325 && span < 1500) {
            const bytes = this.recent.slice(1).reduce((n,row) => n + row.bytes, 0);
            const budget = bytes * 8 / span * .72;
            index = 0;
            while (index < 9 && levels[index+1][0] <= budget) index++;
        }
        this.budget = Infinity;
        if (this.acks >= 12 && this.measured && this.rawBase <= 65) {
            this.originalBase = this.rawBase;
        }
        this.resetFloor = true;
        this.recoveryUntil = -Infinity;
        this.change(index - this.index, t);
        this.next = t;
    }

    // With three unacknowledged originals, QEMU can stall below video
    // cadence indefinitely even when no individual ACK is especially late.
    // At ACK time two *other* pictures must still be outstanding. A slow
    // source or an idle desktop alone does not indicate congestion.
    rawLimited(ms) {
        const a = this.recent;
        const base = this.rawBase;
        if (!this.measured || this.rtt < base + 16 ||
            a.length < 10 || this.now() - this.lastAck > 90) return false;
        let n = 0, busy = 0;
        for (let i = a.length - 1; i >= 0; --i) {
            const row = a[i];
            if (row.encoded) return false;
            if (row.full && row.rtt >= base + 14) busy++;
            const span = this.lastAck - row.t;
            if (span >= ms) {
                return n >= 8 && n * 1000 < 52 * span && busy * 5 >= 4 * (n + 1);
            }
            n++;
        }
        return false;
    }

    // A full-rate stream can recover well before the normal probe timer.
    // Compare against the pre-congestion path, not the new, possibly
    // saturated baseline. Never infer spare capacity from an idle scene.
    atOriginalDelay() {
        const t = this.now(), a = this.recent;
        if (!this.originalBase || this.resetFloor || this.good < 25 ||
            a.length < 25 || t - this.lastAck > 35) return false;
        const first = a.length - 25;
        const span = this.lastAck - a[first].t;
        if (span < 350 || span > 490 || a[first].t < this.lastChange) return false;
        let bytes = 0, late = 0;
        for (let i = first; i < a.length; i++) {
            const {encoded, rtt, bytes:size} = a[i];
            if (!encoded || rtt > this.originalBase + 24) return false;
            if (rtt > this.originalBase + 12 && ++late > 2) return false;
            if (i > first) bytes += size;
        }
        return bytes * 8000 >= this.bps * span * .80;
    }

    mayReturn() {
        if (!this.originalBase || this.atOriginalDelay()) return true;
        // Ordinary, slow probing must still work on a 24/30 FPS desktop
        // or a mostly static scene. It never grants a fast tier increase.
        if (this.resetFloor || this.good < 8 || this.recent.length < 8 ||
            this.rtt > this.originalBase + 9 || this.now() - this.lastAck > 120) return false;
        return this.recent.slice(-8).every(row =>
            row.encoded && row.rtt <= this.originalBase + 12);
    }

    probeRestored() {
        const t = this.now();
        if (this.index < 5 || this.index >= 11 || t - this.lastChange < 600 ||
            !this.atOriginalDelay()) return false;
        // Removing a measured cap is itself a probe. Do not combine it
        // with a tier increase or release more credit.
        const capped = this.budget !== Infinity;
        if (capped && levels[this.index][0] * 1000 > this.bps * 1.4) return false;
        this.budget = Infinity;
        this.change(capped ? 0 : 1, t);
        this.probes++;
        return true;
    }

    // A route can lose capacity after the long-window estimate was taken.
    // Recheck once, just before encoding the admitted transition picture.
    // Require two separate, consistent deliveries with an overall rise in
    // delay. A withheld upstream credit can shorten the final RTT.
    // A single late key frame, a slow source or batched ACKs are insufficient.
    refineHandoff() {
        const t = this.now();
        if (!this.resetFloor || this.acks < 8 || this.recent.length < 3 ||
            t - this.lastAck > 100) return false;
        const [a, b, c] = this.recent.slice(-3);
        const first = b.t - a.t, second = c.t - b.t;
        if (a.encoded || b.encoded || c.encoded || first < 25 || second < 25 ||
            first + second < 110 || first + second > 470 ||
            c.rtt - a.rtt < 24 || Math.min(b.rtt, c.rtt) < this.base + 55) return false;
        const x = b.bytes * 8 / first, y = c.bytes * 8 / second;
        if (Math.max(x, y) > 1.35 * Math.min(x, y)) return false;
        const budget = (b.bytes + c.bytes) * 8 / (first + second) * .86;
        let index = this.index;
        while (index > 0 && levels[index][0] > budget) index--;
        if (index === this.index) return false;
        this.change(index - this.index, t);
        return true;
    }

    // Only the first fresh frame after input can borrow one pacing interval.
    // It cannot bypass byte, age or outstanding-frame safety limits.
    input() {
        const t = this.now();
        this.inputAt = t;
        this.inputDeadline = t + 105;
    }

    wait(captured, buffered = 0, handoff = false) {
        const t = this.now();
        const age = this.oldest ? t - this.oldest.sent : 0;
        if (age > this.base + 145 && t - this.lastChange >= 570) {
            this.change(-1, t);
        }
        if (age > 12000) throw new Error('feedback-timeout');
        // Only an independent transition picture can follow the last raw
        // unit before its ACK. Require fresh progress and bound that tail
        // by age AND bytes. No extra flight or byte credit is created.
        const draining = handoff && this.acks >= 8 && this.flight.size === 1 &&
            !this.oldest.encoded && this.bytes <= 24576 && t - this.lastAck <= 64 &&
            age <= this.base + 205;
        if (this.flight.size >= this.limit || this.bytes >= this.byteLimit ||
            (!draining && age > this.base + 65) || buffered > 16384) return 20;
        if (t < this.inputDeadline) {
            if (captured >= this.inputAt) return Math.max(0, this.lastSend + 8 - t);
            if (t < this.inputAt + 18) return Math.min(18, this.inputAt + 18 - t);
        }
        return Math.max(0, this.next - t);
    }

    sent(bytes, encoded = false) {
        if (this.flight.size >= 6) throw new Error('window');
        const t = this.now();
        const id = (BigInt(marker) << 32n) | BigInt(++this.seq >>> 0);
        this.flight.set(id, {sent:t, bytes, encoded});
        this.bytes += bytes;
        this.peak = Math.max(this.peak, this.flight.size);
        this.peakBytes = Math.max(this.peakBytes, this.bytes);
        this.inputDeadline = 0;
        this.lastSend = t;
        this.next = t + Math.max(1000 / this.fps - 3, Math.min(160, bytes * 8000 / this.bps - 3));
        return id;
    }
}
