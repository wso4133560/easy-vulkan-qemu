import { once } from 'node:events';
import { parseArgs } from 'node:util';
import { WorkbenchAgent } from './agent.mjs';
import { createWorkbenchServer } from './server.mjs';

const { values } = parseArgs({
  options: {
    agent: { type: 'string' },
    library: { type: 'string' },
    port: { type: 'string', default: '8765' }
  }
});
const port = Number(values.port);
if (!values.agent || !values.library || !Number.isInteger(port) || port < 1 || port > 65535) {
  console.error('用法：node cli.mjs --agent <代理可执行文件> --library <配置库 JSON> [--port 8765]');
  process.exit(2);
}
const agent = new WorkbenchAgent(values.agent, values.library);
const server = createWorkbenchServer(agent);
try {
  await agent.request('list');
  server.listen(port, '127.0.0.1');
  await once(server, 'listening');
} catch (error) {
  agent.close();
  console.error(error.message);
  process.exitCode = 1;
}
if (server.listening) console.log(`QEMU Workbench http://127.0.0.1:${port}`);
