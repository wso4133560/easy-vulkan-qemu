import { test } from 'node:test';
import assert from 'node:assert/strict';
import { attachCadence } from '../public/display-cadence.mjs';

function fixture() {
  class VideoFrame {}
  const rAF = new Map(), timers = new Map(), shown = [];
  let id = 0, now = 0, dirty = false, value = 0;
  const document = new EventTarget();
  const win = {
    VideoFrame, document, performance: { now: () => now },
    requestAnimationFrame(f) { rAF.set(++id, f); return id; },
    cancelAnimationFrame(i) { rAF.delete(i); },
    setTimeout(f, delay) { assert.equal(delay, 34); timers.set(++id, f); return id; },
    clearTimeout(i) { timers.delete(i); },
  };
  const tick = (ms = 16, queue = rAF) => {
    now += ms;
    for (const [i, f] of [...queue]) { queue.delete(i); f(); }
  };
  const client = new EventTarget();
  class Display {
    _backbuffer = { width: 8, height: 6 };
    _targetCtx = { canvas: { width: 8, height: 6 } };
    _viewportLoc = { x: 0, y: 0, w: 8, h: 6 };
    _damage() { dirty = true; }
    drawImage(img) { value = img.id; this._damage(); }
    pending() { return Boolean(this.busy); }
    flip(fromQueue) {
      if (this.pending() && !fromQueue) { this.enqueued = true; return; }
      if (dirty) shown.push(value);
      dirty = false;
    }
    resize(w, h) {
      this._backbuffer = { width: w, height: h };
      this._targetCtx.canvas = { width: w, height: h };
      this._viewportLoc = { x: 0, y: 0, w, h };
    }
  }
  const d = client._display = new Display();
  const ctl = attachCadence(client, win);
  function video(n) {
    const { width, height } = d._backbuffer;
    d.drawImage(Object.assign(new VideoFrame(), { id: n }), 0, 0, width, height, 0, 0, width, height);
    d.flip();
  }
  return { video, d, client, shown, tick, rAF, timers, ctl, document, win, Display };
}

test('send first immediately, bound a burst, show the final frame once', () => {
  const { video, tick, rAF, timers, shown, ctl } = fixture();
  video(1);
  for (let n = 2; n <= 40; n++) video(n);
  assert.deepEqual(shown, [1]);
  assert.deepEqual([rAF.size, timers.size], [1, 1]);
  tick(); tick();
  assert.deepEqual(shown, [1, 40]);
  assert.deepEqual([rAF.size, timers.size], [0, 0]);
  assert.equal(ctl.snapshot().replaced, 38);
  assert.equal(ctl.snapshot().p95Ms, 16);
});

test('a stopped animation clock cannot strand the desktop', () => {
  const { video, tick, timers, shown, ctl } = fixture();
  video(1); video(2);
  tick(34, timers); tick();
  assert.deepEqual(shown, [1, 2]);
  assert.equal(ctl.snapshot().expired, 1);
});

test('do not expose uncommitted damage, mixed rectangles, or a cropped viewport', () => {
  const { d, video, tick, shown } = fixture();
  video(1); video(2);
  d._damage(1, 1, 2, 2);
  tick();
  assert.deepEqual(shown, [1]);
  d.flip();
  d._viewportLoc.w = 7;
  video(3); video(4);
  d.drawImage({ id: 5 }, 2, 1);
  d.flip(); tick();
  assert.deepEqual(shown, [1, 2, 3, 4, 5]);
});

test('native queued flip stays ordered, resizes invalidate delayed work', () => {
  const { d, video, tick, shown, rAF, timers } = fixture();
  d.busy = true;
  video(1);
  assert.ok(d.enqueued);
  assert.deepEqual(shown, []);
  d.flip(true); d.busy = false;
  video(2);
  d.resize(12, 8);
  assert.equal(rAF.size + timers.size, 0);
  video(3); tick();
  assert.deepEqual(shown, [1, 2, 3]);
});

test('hidden tabs flush, disconnect restores methods and drops late work', () => {
  const { client, win, Display, d, video, tick, shown, document, ctl, timers, rAF } = fixture();
  assert.equal(attachCadence(client, win), ctl);
  video(1); video(2);
  document.hidden = true;
  document.dispatchEvent(new Event('visibilitychange'));
  video(3);
  document.hidden = false;
  video(4); video(5);
  client.dispatchEvent(new Event('disconnect'));
  tick(); tick(40, timers);
  assert.deepEqual(shown, [1, 2, 3, 4]);
  assert.equal(rAF.size + timers.size, 0);
  assert.equal(d.flip, Display.prototype.flip);
  assert.notEqual(attachCadence(client, win), ctl);
  video(6);
  assert.deepEqual(shown, [1, 2, 3, 4, 6]);
});

test('unsupported display or browser leaves the instance untouched', () => {
  const { client, ctl, win, d } = fixture();
  ctl.dispose();
  assert.equal(attachCadence({}, win), null);
  assert.equal(attachCadence(client, { ...win, VideoFrame: undefined }), null);
  assert.equal(Object.hasOwn(d, 'flip'), false);
});

test('the module is served as JavaScript, loaded only on opt-in', async t => {
  const { EventEmitter, once } = await import('node:events');
  const { createWorkbenchServer } = await import('../server.mjs');
  const server = createWorkbenchServer(new EventEmitter());
  server.listen(0, '127.0.0.1');
  await once(server, 'listening');
  t.after(() => server.close());
  const origin = 'http://127.0.0.1:' + server.address().port;
  const script = await fetch(origin + '/display-cadence.mjs');
  assert.equal(script.status, 200);
  assert.match(script.headers.get('Content-Type'), /^text\/javascript/);
  assert.match(await script.text(), /export function attachCadence/);
  const app = await (await fetch(origin + '/app.mjs')).text();
  assert.match(app, /get\('cadence'\) === '1'\s*\? \(await import\('\/display-cadence.mjs'\)/);
  assert.equal(app.match(/cadence\?\.\(client\)/g)?.length, 1);
});
