import { createServer } from 'node:http';
import { request } from 'node:https';
import { checkServerIdentity } from 'node:tls';
import { execFileSync } from 'node:child_process';
import { mkdtemp, readFile, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { once } from 'node:events';
import { test } from 'node:test';
import assert from 'node:assert/strict';
import WebSocket, { WebSocketServer } from 'ws';
import { createLanGateway } from '../lan.mjs';

test('LAN gateway allows its subnet without credentials and enforces same-origin operations', async t => {
  const upstream = createServer((req, res) => {
    assert.match(req.headers.host, /^127\.0\.0\.1:/);
    assert.equal(req.headers.authorization, undefined);
    if (req.method === 'POST') assert.equal(req.headers.origin, 'http://' + req.headers.host);
    res.setHeader('Content-Security-Policy', "default-src 'none'; connect-src 'self' ws://" + req.headers.host);
    res.end('upstream');
  });
  const sockets = new WebSocketServer({ server: upstream });
  sockets.on('connection', peer => peer.send('RFB'));
  upstream.listen(0, '127.0.0.1');
  await once(upstream, 'listening');
  const dir = await mkdtemp(join(tmpdir(), 'workbench-lan-'));
  t.after(() => rm(dir, { recursive: true, force: true }));
  const certPath = join(dir, 'cert.pem');
  const keyPath = join(dir, 'key.pem');
  execFileSync('openssl', ['req', '-x509', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:prime256v1',
    '-nodes', '-days', '1', '-subj', '/CN=127.0.0.2', '-addext', 'subjectAltName=IP:127.0.0.2',
    '-keyout', keyPath, '-out', certPath], { stdio: 'ignore' });
  const [cert, key] = await Promise.all([readFile(certPath), readFile(keyPath)]);
  function get(url, { method = 'GET', headers = {}, localAddress } = {}) {
    return new Promise((resolve, reject) => {
      const client = request(url, { method, headers, ca: cert, localAddress, checkServerIdentity: (_, peer) => checkServerIdentity('127.0.0.2', peer) }, async res => {
        let body = '';
        for await (const chunk of res) body += chunk;
        resolve({ status: res.statusCode, headers: res.headers, body });
      });
      client.on('error', reject);
      client.end();
    });
  }
  const app = createLanGateway({ listen: '127.0.0.2', upstreamPort: upstream.address().port,
    subnet: '127.0.0.0/24', tls: { cert, key } });
  app.listen(0, '127.0.0.2');
  t.after(() => { app.close(); sockets.close(); upstream.close(); });
  await once(app, 'listening');
  const url = 'https://127.0.0.2:' + app.address().port;
  const page = await get(url);
  assert.equal(page.status, 200);
  assert.equal(page.body, 'upstream');
  assert.equal((await get(url, { localAddress: '127.0.1.1' })).status, 403);
  assert.equal((await get(url, { headers: { Host: 'wrong.test' } })).status, 403);
  assert.equal(page.headers['www-authenticate'], undefined);
  assert.ok(page.headers['content-security-policy'].includes('wss://' + app.address().address));
  assert.equal((await get(url, { method: 'POST', headers: { Origin: url } })).status, 200);
  assert.equal((await get(url, { method: 'POST', headers: { Origin: 'https://untrusted.test' } })).status, 403);
  assert.equal((await get(url, { method: 'POST' })).status, 403);

  const ws = url.replace('https:', 'wss:') + '/api/vms/test/console';
  const foreignWs = new WebSocket(ws, { origin: 'https://untrusted.test', ca: cert });
  assert.match((await once(foreignWs, 'error'))[0].message, /403/);
  const client = new WebSocket(ws, { origin: url, ca: cert });
  t.after(() => client.terminate());
  assert.equal((await once(client, 'message'))[0].toString(), 'RFB');
  client.close();
  await once(client, 'close');
});
