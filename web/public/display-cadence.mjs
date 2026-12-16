// Opt-in adapter for noVNC 1.7.0. Keep decoding, RFB requests and the
// authoritative backbuffer synchronous. Defer only a redundant *visible*
// full-frame flip. Neither VideoFrame ownership nor the render queue changes.
const installed = new WeakMap();

export function attachCadence(client, win = globalThis) {
  const d = client._display;
  if (!d?._backbuffer || !d._targetCtx?.canvas || !d._viewportLoc ||
      !['drawImage', '_damage', 'flip', 'pending', 'resize'].every(k => typeof d[k] === 'function') ||
      typeof win.VideoFrame !== 'function' || typeof win.requestAnimationFrame !== 'function' ||
      typeof win.cancelAnimationFrame !== 'function' || !win.document) return null;
  if (installed.has(d)) return installed.get(d);

  const { drawImage, _damage: damage, flip, resize } = d;
  const now = () => win.performance.now();
  const stats = { full: 0, immediate: 0, queued: 0, released: 0, replaced: 0,
    fallback: 0, expired: 0, cancelled: 0, maxMs: 0, totalMs: 0 };
  const waits = new Uint32Array(81); // half-ms buckets, last one includes all >= 40 ms
  let full = false, request = null, alarm = null, waiting = null, closed = false;
  const inView = () => {
    const { x, y, w, h } = d._viewportLoc;
    const canvas = d._targetCtx.canvas;
    return !x && !y && w > 0 && h > 0 && w === d._backbuffer.width &&
      h === d._backbuffer.height && canvas.width === w && canvas.height === h;
  };

  function cancel() {
    if (request !== null) win.cancelAnimationFrame(request);
    if (alarm !== null) win.clearTimeout(alarm);
    request = alarm = null;
  }
  function release() {
    cancel();
    if (closed || waiting === null) return;
    const delay = now() - waiting;
    waiting = null;
    if (!inView()) { stats.cancelled++; return; }
    stats.totalMs += delay;
    stats.maxMs = Math.max(stats.maxMs, delay);
    waits[Math.min(80, Math.ceil(delay * 2))]++;
    stats.released++;
    // The queued update already completed its noVNC render pass. Any later
    // damage invalidates this permission before a partial image can escape.
    flip.call(d, true);
    if (!win.document.hidden) request = win.requestAnimationFrame(release);
  }
  function abandon() {
    if (waiting !== null) stats.cancelled++;
    waiting = null;
    full = false;
    cancel();
  }
  function visibility() {
    if (win.document.hidden) release();
  }
  const hooks = {
    _damage(...args) {
      if (waiting !== null) { stats.replaced++; waiting = null; }
      full = false;
      return damage.apply(this, args);
    },
    drawImage(image, ...args) {
      const result = drawImage.call(this, image, ...args);
      const [sx, sy, sw, sh, x, y, w, h] = args;
      full = image instanceof win.VideoFrame && args.length === 8 &&
        sx === 0 && sy === 0 && x === 0 && y === 0 && sw === w && sh === h &&
        w === d._backbuffer.width && h === d._backbuffer.height;
      return result;
    },
    flip(fromQueue) {
      if (!fromQueue && this.pending()) return flip.call(this, fromQueue);
      if (!full || !inView() || win.document.hidden) {
        stats.fallback++;
        abandon();
        return flip.call(this, fromQueue);
      }
      full = false;
      stats.full++;
      if (request === null) {
        stats.immediate++;
        const result = flip.call(this, fromQueue);
        request = win.requestAnimationFrame(release);
        return result;
      }
      // Only the newest complete backbuffer is pending. Replacing its
      // contents does not postpone the existing watchdog.
      waiting = now();
      stats.queued++;
      if (alarm === null) alarm = win.setTimeout(() => {
        if (waiting !== null) stats.expired++;
        release();
      }, 34);
    },
    resize(...args) {
      if (waiting !== null) release();
      abandon();
      return resize.apply(this, args);
    },
  };
  const previous = Object.fromEntries(Object.keys(hooks).map(k => [k, Object.getOwnPropertyDescriptor(d, k)]));
  function dispose() {
    if (closed) return;
    closed = true;
    abandon();
    for (const [k, fn] of Object.entries(hooks)) {
      if (d[k] !== fn) continue;
      if (previous[k]) Object.defineProperty(d, k, previous[k]);
      else delete d[k];
    }
    win.document.removeEventListener('visibilitychange', visibility);
    client.removeEventListener('disconnect', dispose);
    installed.delete(d);
  }
  function snapshot() {
    let count = 0, index = 0;
    while (index < 80 && (count += waits[index]) < stats.released * 0.95) index++;
    return { ...stats, p95Ms: index / 2, pending: Number(waiting !== null) };
  }
  const controller = { dispose, snapshot };
  Object.assign(d, hooks);
  installed.set(d, controller);
  win.document.addEventListener('visibilitychange', visibility);
  client.addEventListener('disconnect', dispose);
  return controller;
}
