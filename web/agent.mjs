import { spawn } from 'node:child_process';
import { EventEmitter } from 'node:events';
import { createInterface } from 'node:readline';

export class WorkbenchAgent extends EventEmitter {
  #process;
  #pending = new Map();
  #sequence = 0;
  #closed = false;

  constructor(binary, library) {
    super();
    this.#process = spawn(binary, ['--library', library], { stdio: ['pipe', 'pipe', 'inherit'] });
    const lines = createInterface({ input: this.#process.stdout });
    lines.on('line', line => {
      const message = JSON.parse(line);
      if (message.event) {
        this.emit('event', message);
        return;
      }
      const pending = this.#pending.get(message.request);
      if (!pending) return;
      this.#pending.delete(message.request);
      clearTimeout(pending.timer);
      if (message.error) pending.reject(Object.assign(new Error(message.error), { status: message.status }));
      else pending.resolve(message.result);
    });
    const closed = () => {
      if (this.#closed) return;
      this.#closed = true;
      for (const pending of this.#pending.values()) {
        clearTimeout(pending.timer);
        pending.reject(this.#unavailable());
      }
      this.#pending.clear();
      this.emit('event', { event: 'agent-offline' });
    };
    this.#process.on('error', closed);
    this.#process.on('exit', closed);
    this.#process.stdin.on('error', closed);
  }

  #unavailable() {
    return Object.assign(new Error('QEMU 会话代理不可用。'), { status: 503 });
  }

  request(method, fields = {}) {
    if (this.#closed) return Promise.reject(this.#unavailable());
    const request = ++this.#sequence;
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        this.#pending.delete(request);
        reject(Object.assign(new Error('等待 QEMU 会话代理超时。'), { status: 504 }));
      }, 5000).unref();
      this.#pending.set(request, { resolve, reject, timer });
      this.#process.stdin.write(JSON.stringify({ request, method, ...fields }) + '\n');
    });
  }

  close() {
    this.#process.stdin.end();
  }
}
