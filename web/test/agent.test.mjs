import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { mkdtemp, writeFile, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { createInterface } from 'node:readline';
import { test } from 'node:test';
import assert from 'node:assert/strict';

const binary = process.env.WORKBENCH_AGENT;
const id = '12345678-1234-1234-1234-123456789abc';

test('uses the original profile store and reports unavailable operations', { skip: !binary, timeout: 10000 }, async t => {
  const temp = await mkdtemp(join(tmpdir(), 'workbench-web-test-'));
  t.after(() => rm(temp, { recursive: true, force: true }));
  const library = join(temp, 'library.json');
  await writeFile(library, JSON.stringify({ schemaVersion: 1, profiles: [{ id, name: '验收客体' }] }));
  const child = spawn(binary, ['--library', library], { stdio: ['pipe', 'pipe', 'inherit'] });
  const exit = once(child, 'exit');
  t.after(() => child.kill());
  const lines = createInterface({ input: child.stdout })[Symbol.asyncIterator]();
  async function ask(request, method, fields = {}) {
    child.stdin.write(JSON.stringify({ request, method, ...fields }) + '\n');
    for (;;) {
      const { value, done } = await lines.next();
      assert.equal(done, false, 'agent exited before replying');
      const msg = JSON.parse(value);
      if (msg.request === request) return msg;
    }
  }

  const reply = await ask(1, 'list');
  assert.equal(reply.result[0].id, id);
  assert.equal(reply.result[0].name, '验收客体');
  assert.equal(reply.result[0].state, 'Stopped');
  assert.deepEqual(reply.result[0].actions, ['start']);
  assert.equal((await ask(2, 'console', { vmId: id })).status, 409);
  assert.equal((await ask(3, 'action', { vmId: id, action: 'pause' })).status, 409);
  assert.equal((await ask(4, 'action', { vmId: id, action: 'arbitrary' })).status, 404);
  assert.deepEqual((await ask(5, 'log', { vmId: id })).result, { text: '', seq: 0 });
  assert.equal((await ask(6, 'action', { vmId: id, action: 'force-stop' })).status, 409);
  child.stdin.end();
  assert.deepEqual(await exit, [0, null]);
});
