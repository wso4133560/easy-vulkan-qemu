// One private test socket. Use the real workbench console bridge and noVNC files.
// Run with Node 22 from a checkout with web dependencies installed.
import { randomUUID } from 'node:crypto';
import { EventEmitter, once } from 'node:events';
import { mkdir, readFile, stat, writeFile } from 'node:fs/promises';
import { appendFileSync, writeFileSync, existsSync } from 'node:fs';
import { createRequire } from 'node:module';
import { connect, createServer } from 'node:net';
import { join } from 'node:path';
import { createWorkbenchServer } from '../../../web/server.mjs';

const { WebSocketServer } = createRequire(new URL('../../../web/package.json', import.meta.url))('ws');
const [socket, out, rawPort = '0', mode = '', ...rest] = process.argv.slice(2);
const timing = mode !== '';
const port = Number(rawPort);
if (!out || rest.length || !['', '--timing', '--batch'].includes(mode)
    || !Number.isInteger(port) || port < 0 || (port && port < 1024) || port > 65535
    || !(await stat(socket)).isSocket()) throw new Error('expected SOCKET NEW_OUTPUT [LOOPBACK_PORT [--timing|--batch]]');
await mkdir(out);
const host = '127.0.0.1';
const now = () => process.hrtime.bigint() / 1000n;
const id = randomUUID();
const source = await readFile(new URL('canvas.html', import.meta.url), 'utf8');
if (!source.includes("location.host+'/display'")) throw new Error('unknown canvas client');
let html = source.replace("location.host+'/display'", "location.host+'/api/vms/" + id + "/console'");
if (timing) {
  const marker = 'const timing = null;';
  if (!html.includes(marker)) throw new Error('missing timing hook');
  const hook = await readFile(new URL('rfb_timing.js', import.meta.url), 'utf8');
  html = html.replace(marker, () => hook +
    'const timing = startRfbTiming(displayUrl, lab, us, offset, () => shown, report, ' +
    String(mode === '--batch') + ');');
}
const file = name => join(out, name);
const log = (name, row) => appendFileSync(file(name), row + '\n');
await writeFile(file('wire.csv'), 'start_us,end_us,bytes\n');

// The workbench agent returns a loopback TCP port. Adapt the lab's Unix
// socket here without changing the real WebSocket bridge or its checks.
let connected = false;
const tunnel = createServer(client => {
  if (connected) return client.destroy();
  connected = true;
  const vnc = connect({ path: socket });
  vnc.on('error', error => { log('client.log', 'error VNC ' + error.code); client.destroy(); });
  client.on('error', () => vnc.destroy());
  vnc.on('close', () => client.destroy());
  client.on('close', () => vnc.destroy());
  vnc.on('data', data => {
    const t = now();
    log('wire.csv', [t, t, data.length].join(','));
  });
  if (timing) client.on('data', bytes => log('request.csv', [now(), bytes.length].join(',')));
  client.pipe(vnc).pipe(client);
});
tunnel.listen(0, host);
await once(tunnel, 'listening');
const agent = new EventEmitter();
agent.request = async (method, args) => {
  if (method === 'console' && args.vmId === id && !connected) return tunnel.address().port;
  throw Object.assign(new Error('no control actions in observer'), { status: 404 });
};
const server = createWorkbenchServer(agent);
const samples = new WebSocketServer({ noServer: true, maxPayload: timing ? 2 * 1024 * 1024 : 36904, perMessageDeflate: false });
const [request] = server.listeners('request');
const [upgrade] = server.listeners('upgrade');
server.off('request', request);
server.off('upgrade', upgrade);
const endpoint = () => host + ':' + server.address().port;
const origin = () => 'http://' + endpoint();
let sampling = false;
server.on('request', (req, res) => {
  if (!['/bench', '/clock', '/status'].includes(req.url)) return request.call(server, req, res);
  const fail = code => { res.writeHead(code); res.end(); };
  if (req.headers.host !== endpoint() || (req.headers.origin && req.headers.origin !== origin())) return fail(403);
  res.setHeader('Cache-Control', 'no-store');
  if (req.method === 'GET' && req.url === '/bench') {
    res.setHeader('Content-Type', 'text/html; charset=utf-8');
    res.setHeader('X-Frame-Options', 'DENY');
    return res.end(html);
  }
  if (req.method === 'GET' && req.url === '/clock') return res.end(String(now()));
  if (req.method !== 'POST' || req.url !== '/status' || req.headers.origin !== origin()) return fail(403);
  const n = Number(req.headers['content-length']);
  if (!Number.isInteger(n) || n < 1 || n > 512) return fail(400);
  let line = '';
  req.setEncoding('utf8').on('data', s => { line += s; }).once('end', () => {
    if (line.startsWith('connected ')) {
      if (!connected || !sampling) return fail(400);
      writeFileSync(file('ready'), line, { flag: 'wx' });
    }
    log('client.log', String(now()) + ' ' + line);
    res.end('ok');
  });
});
server.on('upgrade', (req, stream, head) => {
  if (req.url !== '/samples') return upgrade.call(server, req, stream, head);
  if (sampling || req.headers.host !== endpoint() || req.headers.origin !== origin()) return stream.destroy();
  samples.handleUpgrade(req, stream, head, ws => {
    sampling = true;
    let count = 0;
    const finish = timing && collectTiming(ws, () => count);
    ws.on('error', () => log('client.log', 'error sample stream'));
    ws.on('message', (b, binary) => {
      if (!binary && finish) {
        try { finish(b); } catch {
          log('client.log', 'error timing packet');
          ws.terminate();
        }
        return;
      }
      if (!binary || b.length !== 36904 || ++count > 12000) {
        log('client.log', 'error sample format or overflow');
        return ws.terminate();
      }
      appendFileSync(file('desktop-web.bin'), b);
    });
  });
});
server.listen(port, host);
await once(server, 'listening');
console.log('BENCH_READY ' + origin());
setTimeout(() => process.exit(1), 180000).unref();

// Timing mode uses a local marker file for completion. The remote
// browser can only return lengths/timestamps, never request VM actions.
function collectTiming(ws, uploaded) {
  let requested = false;
  const timer = setInterval(() => {
    if (requested || !existsSync(file('finish'))) return;
    clearInterval(timer);
    requested = true;
    if (ws.readyState === ws.OPEN) ws.send('finish');
  }, 100);
  ws.once('close', () => clearInterval(timer));
  return bytes => {
    if (!requested) throw new Error('early timing packet');
    const q = JSON.parse(bytes.toString('utf8'));
    const valid = (a, limit) => Array.isArray(a) && a.length <= limit &&
      a.every(p => Array.isArray(p) && p.length === 2 && p.every(n => Number.isSafeInteger(n) && n >= 0));
    if (q.overflow !== false || q.shown !== uploaded() || !q.shown ||
        !valid(q.sent, 20000) || !q.sent.length || !valid(q.received, 20000) || !q.received.length ||
        !valid(q.busy, 4000) || typeof q.longTasks !== 'boolean' ||
        q.batched !== (mode === '--batch')) throw new Error('invalid timing data');
    const {received, sent, busy, shown, batched, longTasks} = q;
    writeFileSync(file('received.json'), JSON.stringify({received, sent, busy, shown, batched, longTasks}), {flag:'wx'});
    writeFileSync(file('done'), String(shown), {flag:'wx'});
  };
}

