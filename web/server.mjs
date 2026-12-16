import { createServer } from 'node:http';
import { connect } from 'node:net';
import { readFile } from 'node:fs/promises';
import { createWebSocketStream, WebSocketServer } from 'ws';

const appRoot = new URL('./public/', import.meta.url);
const novncRoot = new URL('./node_modules/@novnc/novnc/', import.meta.url);
const actions = new Set(['start', 'pause', 'resume', 'shutdown', 'force-stop']);
const route = /^\/api\/vms\/([a-f0-9-]{36})\/(log|console|actions\/([a-z-]+))$/;
const contentTypes = {
  '.html': 'text/html; charset=utf-8',
  '.mjs': 'text/javascript; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8'
};

function sendJson(res, status, data) {
  res.writeHead(status, { 'Content-Type': 'application/json; charset=utf-8' });
  res.end(JSON.stringify(data));
}

function rejection(socket, status, reason) {
  socket.end(`HTTP/1.1 ${status} ${reason}\r\nConnection: close\r\nContent-Length: 0\r\n\r\n`);
}

function endpoint(req, port) {
  if (req.headers.host !== `127.0.0.1:${port}` || !req.url?.startsWith('/') || req.url.startsWith('//')) {
    return null;
  }
  return req.url.split('?')[0];
}

function staticFile(path) {
  if (path === '/') return new URL('index.html', appRoot);
  if (path === '/app.mjs' || path === '/styles.css' || path === '/display-cadence.mjs') return new URL(path.slice(1), appRoot);
  if (/^\/novnc\/(?:core|vendor)\/(?:[a-zA-Z0-9_-]+\/)*[a-zA-Z0-9_.-]+\.js$/.test(path)) {
    return new URL(path.slice('/novnc/'.length), novncRoot);
  }
  return null;
}

function bridge(ws, port) {
  const tcp = connect({ host: '127.0.0.1', port });
  const stream = createWebSocketStream(ws);
  tcp.setTimeout(10000, () => tcp.destroy());
  tcp.once('connect', () => tcp.setTimeout(0));
  tcp.on('error', () => stream.destroy());
  tcp.on('close', () => stream.end());
  stream.on('error', () => tcp.destroy());
  stream.on('close', () => tcp.destroy());
  stream.pipe(tcp).pipe(stream);
}

export function createWorkbenchServer(agent) {
  const events = new Set();
  const sockets = new WebSocketServer({ noServer: true, maxPayload: 1024 * 1024 });
  const heartbeat = setInterval(() => {
    for (const res of events) if (!res.write(': keepalive\n\n')) res.destroy();
  }, 15000).unref();

  function publish(message) {
    const chunk = `event: ${message.event}\ndata: ${JSON.stringify(message)}\n\n`;
    for (const res of events) if (!res.write(chunk)) res.destroy();
  }

  agent.on('event', publish);
  const server = createServer({ requestTimeout: 15000, headersTimeout: 10000 }, async (req, res) => {
    const port = server.address().port;
    const path = endpoint(req, port);
    res.setHeader('Cache-Control', 'no-store');
    res.setHeader('X-Content-Type-Options', 'nosniff');
    res.setHeader('Referrer-Policy', 'no-referrer');
    res.setHeader('Content-Security-Policy', `default-src 'none'; script-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self' data:; connect-src 'self' ws://127.0.0.1:${port}; frame-ancestors 'none'; base-uri 'none'`);
    if (!path || (req.headers.origin && req.headers.origin !== `http://127.0.0.1:${port}`)) {
      sendJson(res, 403, { error: '请从本机工作台访问。' });
      return;
    }
    try {
      const match = path.match(route);
      if (req.method === 'GET') {
        if (path === '/api/vms') {
          sendJson(res, 200, await agent.request('list'));
          return;
        }
        if (path === '/api/events') {
          if (events.size >= 16) {
            sendJson(res, 503, { error: '连接过多，请关闭多余的工作台标签页。' });
            return;
          }
          res.writeHead(200, { 'Content-Type': 'text/event-stream; charset=utf-8' });
          res.write(': ready\n\n');
          events.add(res);
          res.once('close', () => events.delete(res));
          return;
        }
        if (match?.[2] === 'log') {
          sendJson(res, 200, await agent.request('log', { vmId: match[1] }));
          return;
        }
        const file = staticFile(path);
        if (file) {
          const body = await readFile(file);
          res.writeHead(200, { 'Content-Type': contentTypes[file.pathname.slice(file.pathname.lastIndexOf('.'))] });
          res.end(body);
          return;
        }
      }
      if (req.method === 'POST' && match && actions.has(match[3])) {
        if (req.headers.origin !== `http://127.0.0.1:${port}`) {
          sendJson(res, 403, { error: '电源操作要求同源请求。' });
          return;
        }
        req.resume();
        sendJson(res, 202, await agent.request('action', { vmId: match[1], action: match[3] }));
        return;
      }
      sendJson(res, 404, { error: '找不到请求的资源。' });
    } catch (error) {
      const status = error.status ?? (error.code === 'ENOENT' ? 404 : 500);
      if (status === 500) console.error(error);
      sendJson(res, status, { error: status === 500 ? '工作台请求失败。' : error.code === 'ENOENT' ? '资源不存在。' : error.message });
    }
  });

  server.on('upgrade', async (req, socket, head) => {
    const port = server.address().port;
    const path = endpoint(req, port);
    if (!path || req.headers.origin !== `http://127.0.0.1:${port}`) {
      rejection(socket, 403, 'Forbidden');
      return;
    }
    const match = path.match(route);
    if (match?.[2] !== 'console') {
      rejection(socket, 404, 'Not Found');
      return;
    }
    if (sockets.clients.size >= 8) {
      rejection(socket, 503, 'Service Unavailable');
      return;
    }
    const closeOnError = () => socket.destroy();
    socket.once('error', closeOnError);
    try {
      const targetPort = await agent.request('console', { vmId: match[1] });
      if (socket.destroyed) return;
      if (!Number.isInteger(targetPort) || targetPort < 1 || targetPort > 65535) {
        rejection(socket, 409, 'Conflict');
        return;
      }
      sockets.handleUpgrade(req, socket, head, ws => {
        socket.off('error', closeOnError);
        bridge(ws, targetPort);
      });
    } catch (error) {
      if (socket.destroyed) return;
      if (error.status === 404) rejection(socket, 404, 'Not Found');
      else rejection(socket, 409, 'Conflict');
    }
  });

  server.once('close', () => {
    agent.off('event', publish);
    clearInterval(heartbeat);
    sockets.close();
  });
  return server;
}
