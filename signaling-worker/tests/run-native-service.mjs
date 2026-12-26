// Explicit loopback-only fixture. Production Worker HTTPS enforcement is intact;
// this test adapter supplies the edge HTTPS URL/IP normally supplied by Cloudflare.
import { build } from 'esbuild';
import { Miniflare } from 'miniflare';
import { spawn } from 'node:child_process';
import { mkdir, readFile, writeFile } from 'node:fs/promises';
import { appendFileSync } from 'node:fs';
import { createHash, randomUUID } from 'node:crypto';
import { dirname, resolve, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { openPreviewLauncher } from './preview-windows.mjs';

const workerRoot = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const executable = resolve(process.argv[2] ?? '');
const fault = process.argv[5] ?? '';
const preview = fault === 'shared-room-preview';
const hostHandoff = fault === 'shared-host-handoff';
const testSharedRecovery = hostHandoff || fault === 'shared-rooms' || fault === 'shared-rooms-capture' || fault === 'room-performance';
const previewLauncher = preview ? await openPreviewLauncher(executable) : null;
if (preview && !previewLauncher) process.exit(0);
const impairment = process.argv[4] === 'network-impairment';
if (impairment ? !['collapse', 'loss2', 'loss5', 'reorder', 'duplicate', 'processes'].includes(fault) :
    fault && !preview && !testSharedRecovery && !['viewer-removal', 'mutation-ack-delay', 'controllers', 'desktop-input', 'fullscreen-escape', 'native-resolution', 'source-switch', 'delayed-viewer', 'socket-reconnect'].includes(fault)) throw new Error('Unknown native service scenario');
if (!process.argv[2] || !process.argv[3]) throw new Error('Usage: node run-native-service.mjs <RoomServiceTests.exe> <artifact-root>');
const artifact = join(resolve(process.argv[3]), 'native-service-' + randomUUID());
await mkdir(artifact, { recursive: true });
let mf, child, timer;
const report = { schema: 1, passed: false, timedOut: false, executableSha256: createHash('sha256').update(await readFile(executable)).digest('hex'),
  limitations: ['Loopback plaintext test adapter; remote TLS is not exercised', process.argv[4] === 'windows-media' ? 'Generated-window WGC capture and synthetic audio; no physical input' : process.argv[4] === 'media' || impairment ? 'Synthetic capture/audio; no physical devices or input' : 'Signaling payloads are synthetic; no media or physical input', 'No hibernation or NAT acceptance'], elapsedMs: 0 };
const started = Date.now();
report.fault = fault || null;
let log = '';
let stdout = '';
try {
  const bundle = await build({ stdin: { resolveDir: workerRoot, contents: `
    import worker from './src/v2/worker.ts';
    import { V2Room as BaseRoom } from './src/v2/worker.ts';
    export { V2Control, V2Directory } from './src/v2/worker.ts';
    ${testSharedRecovery ? `
    import { SharedRoom as BaseSharedRoom } from './src/shared/room.ts';
    import { tokenHash } from './src/v2/admission.ts';
    export class SharedRoom extends BaseSharedRoom {
      delayed = new Map();
      async fetch(request) {
        const [,test,peer,mode] = new URL(request.url).pathname.split('/');
        if (test === 'drop' && mode === 'voice') {
          this.loseNextVoice = peer;
          return new Response(null,{status:204});
        }
        if (test === 'drop') {
          const lanes = ['all','expire'].includes(mode) ? ['room','publish','watch'] : [mode==='outage'?'room':mode];
          const sockets = lanes.map(lane=>[lane,this.ctx.getWebSockets(lane+':'+peer).find(s=>s.readyState===1)]);
          if (sockets.some(([,ws])=>!ws)) return new Response(null,{status:404});
          if(mode==='outage' || mode==='expire'){
            const state=await this.ctx.storage.get('room');
            this.outage={hash:state.members.find(m=>m.id===peer).hash,until:Date.now()+(mode==='outage'?38000:150000)};
          }
          for (const [lane,ws] of sockets) {
            if (mode === 'all' && lane === 'publish') this.delayed.set(peer,ws);
            ws.close(1001,'simulated_link_loss');
          }
          return new Response(null,{status:204});
        }
        if(this.outage && test==='events' && Date.now()<this.outage.until &&
            await tokenHash(request.headers.get('Authorization')?.slice(7) ?? '')===this.outage.hash)
          return new Response(null,{status:503});
        const result = await super.fetch(request);
        const previous = this.delayed.get(peer);
        if (test === 'media' && previous && result.status === 101 &&
            this.ctx.getWebSockets('publish:' + peer).some(s=>s.readyState===1 && s!==previous)) {
          this.delayed.delete(peer);
          await super.webSocketClose(previous);
        }
        return result;
      }
      async webSocketMessage(ws, raw) {
        if (this.loseNextVoice && this.loseNextVoice === ws.deserializeAttachment().id && raw.includes('voice.sdp')) {
          // Consume the one permitted introduction but lose its payload.
          // A second ordinary offer cannot bypass duplicate suppression.
          const msg = JSON.parse(raw);
          if (msg.type === 'voice.sdp') {
            this.loseNextVoice = undefined;
            raw = JSON.stringify({...msg, sdp:''});
          }
        }
        return super.webSocketMessage(ws,raw);
      }
      async webSocketClose(ws) {
        if (this.delayed.get(ws.deserializeAttachment().id) !== ws) await super.webSocketClose(ws);
      }
    }` : "export { SharedRoom } from './src/v2/worker.ts';"}
    ${fault === 'mutation-ack-delay' ? `
    // Test-only override: persist normally and push all state/media immediately,
    // but deliver the first acknowledgement after the client's real 10s deadline.
    export class V2Room extends BaseRoom {
      constructor(ctx, env) { super(ctx, env); this.testContext = ctx; }
      send(ws, value) {
        const delay = value.type === 'command.result' ?
          (value.requestId === 'mutation_1' ? 12000 : value.requestId === 'mutation_2' ? 4000 : 0) : 0;
        if (!delay) return super.send(ws, value);
        this.testContext.waitUntil(new Promise(resolve => setTimeout(() => { super.send(ws, value); resolve(); }, delay)));
      }
    }` : fault === 'socket-reconnect' ? `
    // Drop a native client's socket while delaying its server-side close
    // notification. Its automatic reattachment must retire the remote peer.
    export class V2Room extends BaseRoom {
      constructor(ctx, env) { super(ctx, env); this.testContext = ctx; this.retired = new WeakSet(); this.refusedUpgrades = 0; }
      async fetch(request) {
        const url = new URL(request.url);
        // The other members are already attached. Simulate an unavailable
        // signaling endpoint for the dropped client's first three retries.
        if (url.pathname === '/events' && this.refusedUpgrades > 0) {
          --this.refusedUpgrades;
          return new Response(null, { status: 503 });
        }
        if (url.pathname !== '/test/reconnect') return super.fetch(request);
        const sockets = this.testContext.getWebSockets(url.searchParams.get('peer')).filter(ws => ws.readyState === 1);
        if (sockets.length !== 1) return new Response(null, { status: 409 });
        if (url.searchParams.get('outage') === '1') this.refusedUpgrades = 3;
        this.retired.add(sockets[0]); sockets[0].close(1001, 'test_reconnect');
        return new Response(null, { status: 204 });
      }
      async disconnected(ws) { if (!this.retired.has(ws)) return super.disconnected(ws); }
    }` : 'export { BaseRoom as V2Room };'}
    export default { fetch(request, env, ctx) {
      const url = new URL(request.url);
      if (url.hostname !== '127.0.0.1') return new Response(null, { status: 403 });
      ${testSharedRecovery ? `
      const drop = url.pathname.match(/^\\/test\\/shared-drop\\/([A-Za-z0-9_-]+)\\/([A-Za-z0-9_-]+)\\/(room|watch|publish|all|outage|expire|voice)$/);
      if(drop && request.method==='POST')return env.SHARED_ROOMS.get(env.SHARED_ROOMS.idFromName(drop[1]))
        .fetch('https://internal/drop/'+drop[2]+'/'+drop[3]);
      ` : ''}
      ${fault === 'socket-reconnect' ? `
      const reconnect = url.pathname.match(/^\\/test\\/reconnect\\/([A-Za-z0-9_-]+)\\/([A-Za-z0-9_-]+)$/);
      if (reconnect) {
        const room = env.V2_ROOMS.get(env.V2_ROOMS.idFromName(reconnect[1]));
        const outage = url.searchParams.get('outage') === '1' ? '1' : '0';
        return room.fetch('https://internal/test/reconnect?peer=' + reconnect[2] + '&outage=' + outage);
      }
      ` : ''}
      url.protocol = 'https:';
      const headers = new Headers(request.headers); headers.set('CF-Connecting-IP', '127.0.0.1');
      return worker.fetch(new Request(url, { method: request.method, headers, body: request.body }), env, ctx);
    } };
  ` }, bundle: true, write: false, format: 'esm', target: 'es2022' });
  report.workerBundleSha256 = createHash('sha256').update(bundle.outputFiles[0].text).digest('hex');
  mf = new Miniflare({ modules: true, script: bundle.outputFiles[0].text, host: '127.0.0.1', port: 0, compatibilityDate: '2026-05-21', durableObjects: {
    ...(preview || testSharedRecovery ? { SHARED_ROOMS: { className:'SharedRoom', useSQLite:true } } : {}),
    V2_ROOMS: { className: 'V2Room', useSQLite: true }, V2_CONTROL: { className: 'V2Control', useSQLite: true }, V2_DIRECTORY: { className: 'V2Directory', useSQLite: true } } });
  const origin = (await mf.ready).origin;
  const extra = process.argv.slice(6);
  if (extra.some(value => !impairment || fault === 'processes' || !['--fast-audio-experiment', '--event-logs'].includes(value)) || new Set(extra).size !== extra.length)
    throw new Error('Unknown or duplicate impairment option');
  const nativeExtra = extra.flatMap(value => value === '--event-logs' ? [value, join(artifact, 'rtc-events')] : [value]);
  if (preview) {
    console.log('Open the same launcher again to join as another participant. Keep this console open while testing.');
    report.exitCode = await previewLauncher.run(origin);
  } else {
    child = spawn(executable, [origin, ...(fault ? [fault] : []), ...nativeExtra], { windowsHide: true, stdio: ['ignore', 'pipe', 'pipe'] });
    child.stdout.on('data', chunk => { stdout += chunk.toString(); });
    for (const stream of [child.stdout, child.stderr]) stream.on('data', chunk => {
      log += chunk.toString();
      if (impairment) appendFileSync(join(artifact, 'progress.log'), chunk);
      if (log.length > 1024 * 1024) { report.logLimitExceeded = true; child.kill(); }
    });
    const networkBenchmark = fault === 'room-performance' &&
      (process.env.SCREENSHARE_BENCH_UPLINK === '1' || process.env.SCREENSHARE_BENCH_NETWORK === '1');
    const timeoutMs = hostHandoff ? 220000 : impairment ? 90000 : networkBenchmark ? 105000 : testSharedRecovery ? 80000 : 60000;
    timer = setTimeout(() => { report.timedOut = true; child.kill(); }, timeoutMs);
    report.exitCode = await new Promise((resolve, reject) => { child.on('error', reject); child.on('close', resolve); });
  }
  clearTimeout(timer);
  report.passed = report.exitCode === 0 && !report.timedOut && !report.logLimitExceeded;
  if (report.passed && !preview) report.metrics = JSON.parse(impairment ? stdout.trim() : log.trim());
} catch (error) { report.passed = false; report.error = error.message; }
finally {
  previewLauncher?.close();
  clearTimeout(timer);
  if (child && child.exitCode === null) child.kill();
  if (mf) await mf.dispose();
  report.elapsedMs = Date.now() - started;
  await writeFile(join(artifact, 'native.log'), log);
  await writeFile(join(artifact, 'result.json'), JSON.stringify(report, null, 2));
}
console.log(JSON.stringify({ passed: report.passed, artifact, elapsedMs: report.elapsedMs }));
if (!report.passed) { console.error(log || report.error); process.exitCode = 1; }
