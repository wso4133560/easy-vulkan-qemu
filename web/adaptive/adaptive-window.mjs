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
        this.resetFloor = false;
        this.lastFloor = now();
        this.recoveryUntil = -Infinity;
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

    feedback(b) {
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
        this.recent.push({t, bytes:row.bytes, rtt});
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
            if (delivered < this.bps * .985) {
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
                   t - this.lastChange >= 1250) {
            this.change(1, t);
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
        this.resetFloor = true;
        this.recoveryUntil = -Infinity;
        this.change(index - this.index, t);
        this.next = t;
    }

    // Only the first fresh frame after input can borrow one pacing interval.
    // It cannot bypass byte, age or outstanding-frame safety limits.
    input() {
        const t = this.now();
        this.inputAt = t;
        this.inputDeadline = t + 105;
    }

    wait(captured, buffered = 0) {
        const t = this.now();
        const age = this.oldest ? t - this.oldest.sent : 0;
        if (age > this.base + 145 && t - this.lastChange >= 570) {
            this.change(-1, t);
        }
        if (age > 12000) throw new Error('feedback-timeout');
        if (this.flight.size >= this.limit || this.bytes >= this.byteLimit ||
            age > this.base + 65 || buffered > 16384) return 20;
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
