import { once, EventEmitter } from 'node:events';
import { createServer } from 'node:net';
import { test } from 'node:test';
import assert from 'node:assert/strict';
import WebSocket from 'ws';
import { createWorkbenchServer } from '../server.mjs';

const id = '12345678-1234-1234-1234-123456789abc';

test('lists VMs, restricts actions to this origin, streams events and bridges RFB', async t => {
  const target = createServer(client => {
    client.setEncoding('utf8');
    client.write('RFB 003.008\n');
    client.on('data', data => client.write('echo:' + data));
  });
  target.listen(0, '127.0.0.1');
  await once(target, 'listening');
  t.after(() => target.close());

  const actions = [];
  const foundVm = { id, name: 'Windows', state: 'Running', actions: ['pause', 'force-stop'], console: true };
  const agent = Object.assign(new EventEmitter(), {
    async request(method, args) {
      if (method === 'list') return [foundVm];
      if (args.vmId !== id) throw Object.assign(new Error('找不到虚拟机。'), { status: 404 });
      if (method === 'console') return target.address().port;
      if (method === 'log') return { text: 'booted', seq: 1 };
      actions.push(args);
      return { accepted: true };
    }
  });
  const app = createWorkbenchServer(agent);
  app.listen(0, '127.0.0.1');
  await once(app, 'listening');
  t.after(() => app.close());
  const address = '127.0.0.1:' + app.address().port;
  const origin = 'http://' + address;
  const action = origin + '/api/vms/' + id + '/actions/pause';
  assert.deepEqual(await (await fetch(origin + '/api/vms')).json(), [foundVm]);
  assert.equal((await fetch(action, { method: 'POST', headers: { Origin: 'http://other.test' } })).status, 403);
  assert.equal((await fetch(action, { method: 'POST', headers: { Origin: origin } })).status, 202);
  const force = origin + '/api/vms/' + id + '/actions/force-stop';
  assert.equal((await fetch(force, { method: 'POST', headers: { Origin: 'http://other.test' } })).status, 403);
  assert.equal((await fetch(force, { method: 'POST', headers: { Origin: origin } })).status, 202);
  assert.deepEqual(actions, [{ vmId: id, action: 'pause' }, { vmId: id, action: 'force-stop' }]);
  assert.equal((await fetch(origin + '/api/vms/' + id + '/log')).status, 200);
  assert.equal((await fetch(origin + '/api/vms/' + id + '/actions/qmp', { method: 'POST', headers: { Origin: origin } })).status, 404);

  const abort = new AbortController();
  t.after(() => abort.abort());
  const stream = await fetch(origin + '/api/events', { signal: abort.signal });
  assert.equal(stream.headers.get('content-type'), 'text/event-stream; charset=utf-8');
  const reader = stream.body.getReader();
  agent.emit('event', { event: 'log', vmId: id, seq: 2, text: 'QMP STOP' });
  let event = '';
  while (!event.includes('QMP STOP')) {
    const chunk = await reader.read();
    assert.equal(chunk.done, false);
    event += Buffer.from(chunk.value).toString();
  }
  assert.match(event, /event: log/);
  abort.abort();

  const url = 'ws://' + address + '/api/vms/' + id + '/console';
  const invalid = new WebSocket(url, { origin: 'http://other.test' });
  assert.match((await once(invalid, 'error'))[0].message, /403/);
  const client = new WebSocket(url, { origin });
  t.after(() => client.terminate());
  assert.equal((await once(client, 'message'))[0].toString(), 'RFB 003.008\n');
  client.send(Buffer.from('key'));
  assert.equal((await once(client, 'message'))[0].toString(), 'echo:key');
  client.close();
  await once(client, 'close');
});
