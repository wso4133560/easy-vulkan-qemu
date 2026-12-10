import { once } from 'node:events';
import { readFile } from 'node:fs/promises';
import { parseArgs } from 'node:util';
import { createLanGateway } from './lan.mjs';

try {
  const { values } = parseArgs({ options: {
    listen: { type: 'string' }, subnet: { type: 'string' },
    cert: { type: 'string' }, key: { type: 'string' },
    port: { type: 'string', default: '8765' }, 'upstream-port': { type: 'string', default: '8765' }
  } });
  const port = +values.port;
  const upstreamPort = +values['upstream-port'];
  if (!values.listen || !values.subnet || !values.cert || !values.key
      || [port, upstreamPort].some(value => !Number.isInteger(value) || value < 1 || value > 65535)) {
    throw new Error('用法：node web/lan-cli.mjs --listen <宿主 IPv4> --subnet <网段 CIDR> --cert <TLS 证书> --key <TLS 私钥> [--port 8765] [--upstream-port 8765]');
  }
  const [cert, key] = await Promise.all([readFile(values.cert), readFile(values.key)]);
  const server = createLanGateway({
    listen: values.listen, subnet: values.subnet, upstreamPort, tls: { cert, key }
  });
  server.listen(port, values.listen);
  await once(server, 'listening');
  console.log('QEMU Workbench LAN https://' + values.listen + ':' + port);
} catch (error) {
  console.error(error.message);
  process.exitCode = 1;
}
