import { spawn } from 'node:child_process';
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';
import { createServer } from 'vite';

const require = createRequire(import.meta.url);
const desktopFile = fileURLToPath(new URL('../', import.meta.url));
const server = await createServer({ server: { host: '127.0.0.1', port: 5180 } });
await server.listen();
server.printUrls();
try {
  const desktop = spawn(require('electron'), [desktopFile], {
    stdio: 'inherit',
    env: { ...process.env, GHOSTGATES_DEV_URL: server.resolvedUrls.local[0] },
  });
  const stop = () => desktop.kill();
  process.once('SIGINT', stop);
  process.once('SIGTERM', stop);
  process.exitCode = await new Promise((resolve, reject) => {
    desktop.once('error', reject);
    desktop.once('exit', code => resolve(code ?? 0));
  });
} finally {
  await server.close();
}
