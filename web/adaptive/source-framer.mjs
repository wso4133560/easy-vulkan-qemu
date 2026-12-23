// The upstream is the private, pinned RFB 3.8 server. Only a single full
// AVC rectangle may be replaced. Never infer message boundaries from TCP reads.
const maxFrame = 16 * 1024 * 1024;
const maximum = maxFrame + 65536;
function checked(n, max = maximum) {
    if (n > max) throw new Error('oversize');
    return n;
}

export class SourceFramer {
    constructor(deliver) {
        this.deliver = deliver;
        this.state = 0;
        this.inbox = Buffer.alloc(0);
        this.need = 12;
        this.width = this.height = 0;
    }

    push(block) {
        if (this.inbox.length + block.length > maximum + 131072) throw new Error('inbox');
        this.inbox = this.inbox.length ? Buffer.concat([this.inbox, block]) : block;
        while (this.inbox.length >= this.need) {
            const b = this.inbox;
            const message = this.describe(b);
            if (!message || !message.length) return;
            this.inbox = b.subarray(message.length);
            this.need = 1;
            this.deliver(message, b.subarray(0, message.length));
        }
    }

    describe(b) {
        const wait = n => { this.need = checked(n); };
        const take = length => b.length < length ? wait(length) : {length};
        if (this.state < 4) {
            let length = [12, 2, 4, 24][this.state];
            if (b.length < length) return wait(length);
            if (this.state === 0 && b.toString('ascii', 0, 12) !== 'RFB 003.008\n') throw new Error('version');
            if (this.state === 1 && b.readUInt16BE(0) !== 0x101) throw new Error('security');
            if (this.state === 2 && b.readUInt32BE(0)) throw new Error('auth');
            if (this.state === 3) {
                if (b[4] !== 32) throw new Error('pixel-format');
                length += checked(b.readUInt32BE(20), 65536);
                if (b.length < length) return wait(length);
                this.width = b.readUInt16BE(0);
                this.height = b.readUInt16BE(2);
            }
            this.state++;
            return {length, handshake:true};
        }
        if (b[0] === 2 || b[0] === 150) return {length:1};
        if (b[0] === 3) {
            if (b.length < 8) return wait(8);
            return take(8 + checked(Math.abs(b.readInt32BE(4)), maxFrame));
        }
        if (b[0] === 248) {
            if (b.length < 9) return wait(9);
            const len = checked(b[8], 64);
            if (b.length < 9 + len) return wait(9 + len);
            return {length:9 + len, ticket:len === 8 && b.readUInt32BE(4) === 0x80000001 ?
                    b.readBigUInt64BE(9) : undefined};
        }
        if (b[0] !== 0) throw new Error('server-message-' + b[0]);
        if (b.length < 4) return wait(4);
        const count = b.readUInt16BE(2);
        let off = 4, size = null, video = null;
        for (let i = 0; i < count; i++) {
            if (i >= 1024) throw new Error('rectangles');
            if (b.length < off + 12) return wait(off + 12);
            const x = b.readUInt16BE(off), y = b.readUInt16BE(off + 2);
            const w = b.readUInt16BE(off + 4), h = b.readUInt16BE(off + 6);
            const enc = b.readInt32BE(off + 8);
            off += 12;
            if (enc === -224) break;
            switch (enc) {
            case 50: {
                if (b.length < off + 8) return wait(off + 8);
                const n = checked(b.readUInt32BE(off), maxFrame);
                const flags = b.readUInt32BE(off + 4);
                if (count !== 1 || x || y || w !== this.width || h !== this.height ||
                    w < 160 || h < 96 || w > 4096 || h > 2160 || (w | h) & 1 || n < 4 || flags > 3) {
                    throw new Error('partial-avc');
                }
                video = {width:w, height:h, flags};
                off += n + 8;
                break;
            }
            case -258: case -316: break;
            case -223: case -308:
                size = [w, h];
                if (enc === -308) {
                    if (b.length < off + 4) return wait(off + 4);
                    off += 4 + b[off] * 16;
                }
                break;
            case -261: off++; break;
            case -239: off += (4 * w + Math.ceil(w / 8)) * h; break;
            case -307:
                if (b.length < off + 4) return wait(off + 4);
                off += 4 + checked(b.readUInt32BE(off), 65536);
                break;
            case 0x574d5664:
                if (b.length < off + 2) return wait(off + 2);
                if (b[off] > 1) throw new Error('cursor');
                off += 2 + w * h * (b[off] === 0 ? 8 : 4);
                break;
            default: throw new Error('encoding-' + enc);
            }
            if (b.length < off) return wait(off);
        }
        if (size) [this.width, this.height] = size;
        return {length:off, video, size};
    }
}

export function update(w, h, bytes, reset) {
    const header = Buffer.alloc(24);
    header.writeUInt16BE(1, 2);
    header.writeUInt16BE(w, 8);
    header.writeUInt16BE(h, 10);
    header.writeUInt32BE(50, 12);
    header.writeUInt32BE(bytes, 16);
    header.writeUInt32BE(reset ? 2 : 0, 20);
    return header;
}

// Retain only one independently decodable, compressed prefix in this
// connection's memory. Never keep a slice of a larger coalesced RFB read.
export class AccessUnitHistory {
    constructor(bytes = 4 << 20) {
        this.capacity = Math.min(4 << 20, Math.max(0, bytes));
        this.clear();
    }
    clear() {
        this.frames = [];
        this.bytes = 0;
    }
    remember(data, key) {
        if (key) this.clear();
        else if (!this.frames.length) return;
        if (this.frames.length >= 120 || this.bytes + data.length > this.capacity) {
            this.clear();
            return;
        }
        const payload = Buffer.allocUnsafeSlow(data.length);
        data.copy(payload);
        this.frames.push(payload);
        this.bytes += payload.length;
    }
    take() {
        const frames = this.frames;
        this.clear();
        return frames;
    }
}
