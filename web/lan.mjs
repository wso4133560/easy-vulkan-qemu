import { request } from 'node:http';
import { createServer } from 'node:https';
import { BlockList, isIPv4 } from 'node:net';

export function createLanGateway({ listen, upstreamPort, subnet, tls }) {
  const [network, prefix, extra] = subnet.split('/');
  if (!isIPv4(listen) || listen === '0.0.0.0' || !isIPv4(network)
      || !/^(?:[1-9]|[12][0-9]|3[0-2])$/.test(prefix) || extra !== undefined || !tls?.key || !tls.cert) {
    throw new Error('请提供指定的 IPv4 监听地址、局域网子网和访问密码。');
  }
  const clients = new BlockList();
  clients.addSubnet(network, +prefix, 'ipv4');
  if (!clients.check(listen, 'ipv4')) throw new Error('监听地址必须位于指定子网。');
  const backend = '127.0.0.1:' + upstreamPort;

  function address() { return listen + ':' + server.address().port; }

  function allowed(req, sameOrigin) {
    const origin = 'https://' + address();
    return clients.check(req.socket.remoteAddress, 'ipv4') && req.headers.host === address()
      && req.url?.startsWith('/') && !req.url.startsWith('//')
      && (req.headers.origin ? req.headers.origin === origin : !sameOrigin);
  }

  function forward(req, callback) {
    const headers = { ...req.headers, host: backend };
    delete headers.authorization;
    delete headers.cookie;
    if (headers.origin) headers.origin = 'http://' + backend;
    return request({ host: '127.0.0.1', port: upstreamPort, path: req.url, method: req.method, headers }, callback);
  }

  const server = createServer({ ...tls, headersTimeout: 10000, requestTimeout: 15000 }, (req, res) => {
    if (!allowed(req, req.method !== 'GET' && req.method !== 'HEAD')) {
      res.writeHead(403).end('Forbidden');
      return;
    }
    const upstream = forward(req, incoming => {
      const headers = incoming.headers;
      if (headers['content-security-policy']) {
        headers['content-security-policy'] = headers['content-security-policy'].replace('ws://' + backend, 'wss://' + address());
      }
      res.writeHead(incoming.statusCode, headers);
      incoming.pipe(res);
    });
    upstream.on('error', () => {
      if (res.headersSent) res.destroy();
      else res.writeHead(502).end('Workbench is unavailable.');
    });
    res.once('close', () => upstream.destroy());
    req.pipe(upstream);
  });

  server.on('upgrade', (req, socket, head) => {
    const reject = (status, reason) => {
      socket.end('HTTP/1.1 ' + status + ' ' + reason + '\r\nConnection: close\r\nContent-Length: 0\r\n\r\n');
    };
    if (!allowed(req, true)) return reject(403, 'Forbidden');
    const upstream = forward(req, incoming => {
      incoming.resume();
      reject(incoming.statusCode, incoming.statusMessage);
    });
    upstream.on('error', () => reject(502, 'Bad Gateway'));
    socket.on('error', () => upstream.destroy());
    upstream.on('upgrade', (response, target, data) => {
      if (socket.destroyed) {
        target.destroy();
        return;
      }
      const headers = ['HTTP/1.1 101 Switching Protocols'];
      for (let i = 0; i < response.rawHeaders.length; i += 2) {
        headers.push(response.rawHeaders[i] + ': ' + response.rawHeaders[i + 1]);
      }
      socket.write(headers.join('\r\n') + '\r\n\r\n');
      if (data.length) socket.write(data);
      if (head.length) target.write(head);
      target.on('error', () => socket.destroy());
      target.on('close', () => socket.destroy());
      socket.on('close', () => target.destroy());
      socket.pipe(target).pipe(socket);
    });
    socket.once('close', () => upstream.destroy());
    upstream.end();
  });
  return server;
}
