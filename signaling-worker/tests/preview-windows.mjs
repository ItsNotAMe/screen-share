import net from 'node:net';
import { spawn } from 'node:child_process';
import { createHash } from 'node:crypto';
import { homedir } from 'node:os';

// Every double-click for this checkout asks the same local process to open
// another participant. The service lives until the last participant exits.
export async function openPreviewLauncher(executable) {
  const id = createHash('sha256').update(homedir() + '\n' + executable.toLowerCase()).digest('hex').slice(0, 24);
  const pipe = '\\\\.\\pipe\\screenshare-preview-' + id;
  let ready;
  const originReady = new Promise(resolve => { ready = resolve; });
  let finish;
  const finished = new Promise(resolve => { finish = resolve; });
  const children = new Set();
  let exitCode = 0;
  function open(origin) {
    const child = spawn(executable, [origin], { windowsHide: false, stdio: 'ignore' });
    children.add(child);
    child.once('error', error => { console.error(error.message); exitCode = 1; });
    child.once('close', code => {
      children.delete(child);
      if (code !== 0) exitCode = 1;
      if (children.size === 0) server.close(() => finish(exitCode));
    });
    return child;
  }
  const server = net.createServer(async socket => {
    socket.on('error', () => {});
    const origin = await originReady;
    if (socket.destroyed || !origin) return socket.end();
    const child = open(origin);
    child.once('spawn', () => socket.end('opened'));
    child.once('error', () => socket.end('failed'));
  });
  try {
    await new Promise((resolve, reject) => { server.once('error', reject); server.listen(pipe, resolve); });
  } catch (error) {
    if (!['EADDRINUSE', 'EACCES'].includes(error.code)) throw error;
    await new Promise((resolve, reject) => {
      const client = net.connect(pipe);
      let response = '';
      client.on('data', bytes => { response += bytes; });
      client.once('error', reject);
      client.once('end', () => response === 'opened' ? resolve() : reject(new Error('Could not open another preview window')));
    });
    return null;
  }
  return {
    async run(origin) {
      open(origin);
      ready(origin);
      return await finished;
    },
    close() { ready(null); if (server.listening) server.close(); }
  };
}
