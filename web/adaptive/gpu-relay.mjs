import {spawn} from 'node:child_process';
import {fileURLToPath} from 'node:url';

// One ordered, bounded control stream per adaptive session. Worker failure
// invalidates the entire prediction chain, never splice the source P-frames.
export class GpuRelay {
    constructor(fail, binary = fileURLToPath(new URL('./cuda-relay', import.meta.url))) {
        this.pending = [];
        this.buffer = Buffer.alloc(0);
        this.closed = false;
        const child = this.child = spawn(binary, [], {stdio:['pipe', 'pipe', 'pipe']});
        const stop = () => { if (!this.closed) fail('worker'); };
        child.stderr.on('data', buf => {
            const code = /^relay line=\d+ status=-?\d+/.exec(buf.toString('ascii'));
            if (code) console.error('adaptive', code[0]);
        });
        child.once('exit', stop);
        child.once('error', stop);
        child.stdin.on('error', stop);
        child.stdout.on('error', stop);
        child.stdout.on('data', b => {
            if (this.closed) return;
            try {
                this.buffer = this.buffer.length ? Buffer.concat([this.buffer, b]) : b;
                while (!this.closed && this.buffer.length >= 12) {
                    const data = this.buffer;
                    const n = data.readUInt32BE(4);
                    const head = this.pending[0];
                    if (!head || data.readUInt32BE(0) !== head.op || n > (16 << 20) ||
                        (head.op === 2 ? n === 0 : n !== 0)) throw new Error('worker-output');
                    if (data.length < n + 12) return;
                    this.pending.shift();
                    clearTimeout(head.timer);
                    this.buffer = data.subarray(12 + n);
                    head.done(data.subarray(12, 12 + n), data.readUInt32BE(8) === 1);
                }
            } catch { stop(); }
        });
    }

    submit(op, n, w, h, data, done) {
        if (this.closed || this.pending.length >= 5) throw new Error('worker-depth');
        const header = Buffer.alloc(16);
        [op, n, w, h].forEach((v, i) => header.writeUInt32BE(v, 4 * i));
        const timer = setTimeout(() => { if (!this.closed) this.child.kill('SIGKILL'); }, 4000);
        this.pending.push({op:op === 3 ? 1 : op, timer, done});
        this.child.stdin.write(header);
        if (data) this.child.stdin.write(data);
    }

    decode(data, info, done) {
        this.submit(info.reset ? 3 : 1, data.length, info.width, info.height, data, done);
    }
    encode(bps, done, key = false) { this.submit(2, bps, key ? 1 : 0, 0, null, done); }
    close() {
        if (this.closed) return;
        this.closed = true;
        for (const row of this.pending) clearTimeout(row.timer);
        this.pending.length = 0;
        this.child.stdin.end();
        this.child.stdout.resume();
        const pid = this.child.pid;
        if (pid && this.child.exitCode == null) {
            const timer = setTimeout(() => this.child.kill('SIGKILL'), 1500);
            timer.unref();
            this.child.once('exit', () => clearTimeout(timer));
        }
    }
}
