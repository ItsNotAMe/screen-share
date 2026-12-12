import { AdmissionError, constantEqual, failure, json, passwordVerifier, randomId, readAdmission, tokenHash, validToken, verifyPassword } from '../v2/admission';
import type { Policy, Verifier } from '../v2/admission';
import { BackgroundOutbox, SerializedState } from '../v2/background-outbox';
import type { Publication } from '../v2/directory';
import { normalizeName, validateClientCommand } from '../v2/protocol';
import { authorizeSignal, type SignalSession } from '../v2/signaling';
import type { RoomEnv } from '../v2/room';

type Lane = 'room' | 'publish' | 'watch';
type Binding = { serial: number; stream: string; publisher: string; previews?: boolean };
// A direct mesh adds one connection per other participant. Keep this independent
// of the room size and never reserve voice capacity for spectators.
const VOICE_LIMIT = 8;
// Keep socket serials in the low 32 bits and use the remaining safe integer
// bits for rejoins on that socket. Never recycle an earlier introduction.
const VOICE_STRIDE = 2 ** 32;
type Member = {
  id: string; name: string; hash: string; expires: number; entered: boolean;
  room?: Binding; publish?: Binding; watch?: Binding; resumeUntil?: number;
  selections?: Partial<Record<'publish' | 'watch', { sequence: number; publisher: string; stream: string; retired?: boolean }>>;
};
type State = {
  id: string; policy: Policy; verifier?: Verifier; members: Member[]; moderator: string;
  revision: number; policyRevision: number; nextRenew: number; directoryRevision: number; directorySignature?: string;
  publication?: Publication; nextPublish: number;
};
type Attachment = { id: string; lane: Lane; serial: number; opened: number; minute?: number; count?: number; bytes?: number;
  voice?: number; joins?: number; introduced?: number[]; voiceRetry?: boolean; rounds?: [number, number][] };
type Job = { id: string; action: 'renew' | 'release' } | { id: string; action: 'publish'; value: Publication };
const encoder = new TextEncoder();
const GRACE = 90000;
function send(ws: WebSocket, data: unknown) {
  try { ws.send(JSON.stringify(data)); } catch { close(ws, 'delivery_failed'); }
}
function close(ws: WebSocket, reason: string) { try { ws.close(1000, reason); } catch {} }

// One authority owns membership and both independent media roles. Each media
// socket sees the native single-publisher protocol projected onto its own stream.
export class SharedRoom {
  private lane = new SerializedState();
  private outbox: BackgroundOutbox<Job>;
  constructor(private ctx: DurableObjectState, private env: RoomEnv) {
    ctx.setWebSocketAutoResponse(new WebSocketRequestResponsePair('v2:ping', 'v2:pong'));
    this.outbox = new BackgroundOutbox(work => ctx.waitUntil(work), () => this.nextJob(), job => this.deliver(job));
  }
  private run<T>(work: () => Promise<T>) {
    return this.ctx.blockConcurrencyWhile(() => this.lane.run(work)).finally(() => this.outbox.start());
  }
  private connection(m: Member, lane: Lane) {
    const binding = m[lane];
    if (!binding) return undefined;
    for (const ws of this.ctx.getWebSockets(lane + ':' + m.id)) {
      if (ws.readyState !== 1) continue;
      const attachment = ws.deserializeAttachment() as Attachment;
      if (attachment.serial === binding.serial) return {ws, attachment};
    }
  }
  private socket(m: Member, lane: Lane) {
    return this.connection(m, lane)?.ws;
  }
  private roomSockets(s: State) {
    const sockets = new Map<string, {ws: WebSocket; attachment: Attachment}>();
    for (const m of s.members) {
      const current = this.connection(m, 'room');
      if (current) sockets.set(m.id, current);
    }
    return sockets;
  }
  private async save(s: State) {
    const entered = s.members.filter(m => m.entered);
    const room = s.policy.visibility === 'public' && entered.length ? {
      roomId: s.id, name: s.policy.name,
      // Match the roster even when the first member is offline or no successor is online.
      hostNickname: entered.find(m => m.id === s.moderator)?.name,
      viewerCount: s.members.length - 1, viewerLimit: s.policy.viewerLimit,
      passwordProtected: !!s.verifier, status: s.members.length > s.policy.viewerLimit ? 'full' as const : 'open' as const
    } : null;
    const signature = JSON.stringify(room);
    if (signature !== s.directorySignature || (room && Date.now() >= s.nextPublish && !s.publication)) {
      if (signature !== s.directorySignature) ++s.directoryRevision;
      s.directorySignature = signature;
      s.publication = { roomId: s.id, room, version: s.directoryRevision, leaseExpiresAt: Date.now() + 180000 };
    }
    await this.ctx.storage.put('room', s);
    const alarm = await this.ctx.storage.getAlarm();
    if (alarm === null || alarm <= Date.now() || alarm > Date.now() + 30000) await this.ctx.storage.setAlarm(Date.now() + 30000);
    this.outbox.request();
  }
  private nextJob(): Promise<Job | undefined> {
    return this.lane.run(async () => {
      const s = await this.ctx.storage.get<State>('room');
      if (!s) return;
      if (s.members.length && Date.now() >= s.nextRenew) return { id: s.id, action: 'renew' };
      if (s.publication) return { id: s.id, action: 'publish', value: { ...s.publication, leaseExpiresAt: Date.now() + 180000 } };
      if (!s.members.length) return { id: s.id, action: 'release' };
    });
  }
  private async deliver(job: Job) {
    const ns = job.action === 'publish' ? this.env.V2_DIRECTORY : this.env.V2_CONTROL;
    const result = await ns.get(ns.idFromName(job.action === 'publish' ? 'shared-directory' : 'capacity')).fetch(
      'https://internal/' + job.action, { method: 'POST', body: job.action === 'publish' ? JSON.stringify(job.value) : job.id,
        signal: AbortSignal.timeout(5000) });
    const expired = job.action === 'renew' && result.status === 409;
    if (!result.ok && !expired) return false;
    await this.lane.run(async () => {
      const s = await this.ctx.storage.get<State>('room');
      if (!s) return;
      if (expired) {
        for (const member of [...s.members]) await this.remove(s, member, 'server_shutdown');
        await this.save(s);
      } else if (job.action === 'release') {
        if (!s.members.length) { await this.ctx.storage.deleteAll(); await this.ctx.storage.deleteAlarm(); }
      } else {
        if (job.action === 'renew') s.nextRenew = Date.now() + 60000;
        if (job.action === 'publish' && s.publication?.version === job.value.version) {
          delete s.publication; s.nextPublish = Date.now() + 60000;
        }
        await this.ctx.storage.put('room', s);
      }
    });
    return true;
  }
  private roster(s: State, sockets = this.roomSockets(s)) {
    const members = s.members.filter(m => m.entered).map(m => ({ id: m.id, name: m.name,
      connected: sockets.has(m.id), stream: m.publish?.stream ?? '', live: !!this.socket(m, 'publish'), viewers: 0,
      voice: sockets.get(m.id)?.attachment.voice ?? 0,
      voiceRetry: sockets.get(m.id)?.attachment.voiceRetry || undefined,
      previewSeat: m.room?.previews ? m.room.serial : 0, previewPublication: m.publish?.serial ?? 0 }));
    // Share only totals across the room. Viewer identities are already sent privately to their publisher.
    const publishers = new Map(members.map(m => [m.id, m]));
    for (const watcher of s.members) {
      const watch = watcher.watch;
      if (!watch) continue;
      const owner = publishers.get(watch.publisher);
      if (owner && owner.stream === watch.stream && this.socket(watcher, 'watch')) ++owner.viewers;
    }
    for (const [self, {ws}] of sockets) {
      send(ws, { v: 3, type: 'room', roomId: s.id, self, voiceLimit: VOICE_LIMIT, moderator: s.moderator, name: s.policy.name,
        public: s.policy.visibility === 'public', limit: s.policy.viewerLimit + 1, policyRevision: s.policyRevision, members });
    }
  }
  private media(s: State, publisher: string) {
    const owner = s.members.find(m => m.id === publisher);
    if (!owner?.publish) return;
    const stream = owner.publish.stream;
    const host = this.socket(owner, 'publish');
    const watchers = s.members.filter(m => m.watch?.publisher === publisher && m.watch.stream === stream && this.socket(m, 'watch'));
    const hostRow = { peerId: owner.id, nickname: owner.name, role: 'host', status: host ? 'connected' : 'reconnecting' };
    const row = (m: Member) => ({ peerId: m.id, nickname: m.name, role: 'viewer', status: 'connected' });
    const snapshot = (ws: WebSocket, self: string, members: unknown[]) => send(ws, {
      v: 2, type: 'state.snapshot', roomId: stream, revision: s.revision, payload: {
        selfPeerId: self, policy: { ...s.policy, passwordProtected: !!s.verifier },
        status: host ? 'open' : 'reconnecting', members } });
    if (host) snapshot(host, owner.id, [hostRow, ...watchers.map(row)]);
    for (const m of watchers) snapshot(this.socket(m, 'watch')!, m.id, [hostRow, row(m)]);
  }
  private detach(m: Member, lane: Lane, reason?: string) {
    const ws = this.socket(m, lane);
    if (ws) {
      if (reason) send(ws, lane === 'room' ? { v: 3, type: 'closed', reason } :
        { v: 2, type: 'room.closed', roomId: m[lane]!.stream, payload: { reason } });
      close(ws, reason ?? 'replaced');
    }
    delete m[lane];
  }
  private async endWatch(s: State, m: Member, reason?: string) {
    if (!m.watch) return;
    const publisher = m.watch.publisher;
    if (reason && m.selections?.watch?.publisher === publisher && m.selections.watch.stream === m.watch.stream)
      m.selections.watch.retired = true;
    this.detach(m, 'watch', reason);
    await this.ctx.storage.delete('signal:' + m.id);
    ++s.revision; this.media(s, publisher);
  }
  private async endShare(s: State, m: Member, reason: string) {
    if (!m.publish) return;
    if (m.selections?.publish?.stream === m.publish.stream) m.selections.publish.retired = true;
    this.detach(m, 'publish', reason); delete m.resumeUntil;
    for (const w of s.members) if (w.watch?.publisher === m.id) await this.endWatch(s, w, 'host_left');
  }
  private async remove(s: State, m: Member, reason: string) {
    await this.endShare(s, m, reason);
    await this.endWatch(s, m, reason);
    this.detach(m, 'room', reason);
    s.members = s.members.filter(other => other !== m);
    if (m.entered && !s.members.some(other => other.entered)) s.members = [];
    if (m.id === s.moderator) s.moderator = s.members.find(other => this.socket(other, 'room'))?.id ?? '';
  }
  async fetch(request: Request): Promise<Response> {
    try { return await this.run(async () => { try {
      const path = new URL(request.url).pathname;
      let s = await this.ctx.storage.get<State>('room');
      if (path === '/create' || path === '/join') {
        const create = path === '/create';
        const input = await readAdmission(request, create);
        if (create) {
          if (s) throw new AdmissionError(409, 'closed');
          s = { id: request.headers.get('X-Room-Id')!, policy: input.policy!, verifier: await passwordVerifier(input.password),
            members: [], moderator: '', revision: 0, policyRevision: 1, nextRenew: Date.now() + 60000, nextPublish: 0, directoryRevision: 0 };
        } else {
          if (!s) throw new AdmissionError(404, 'not_found');
          if (!s.members.some(m => m.entered && (this.socket(m, 'room') || m.expires > Date.now()))) throw new AdmissionError(409, 'closed');
          if (!await verifyPassword(input.password, s.verifier)) throw new AdmissionError(403, 'forbidden');
          if (s.members.filter(m => m.entered || m.expires > Date.now()).length >= s.policy.viewerLimit + 1) throw new AdmissionError(409, 'full');
          s.members = s.members.filter(m => m.entered || m.expires > Date.now());
        }
        const token = randomId(32), id = randomId();
        s.members.push({ id, name: input.nickname, hash: await tokenHash(token), expires: Date.now() + 30000, entered: false });
        if (create) s.moderator = id;
        await this.save(s);
        return json({ v: 2, roomId: s.id, peerId: id, role: create ? 'host' : 'viewer', token }, create ? 201 : 200);
      }
      const token = request.headers.get('Authorization')?.match(/^Bearer (\S+)$/)?.[1] ?? '';
      if (!s || !validToken(token)) throw new AdmissionError(403, 'forbidden');
      const hash = await tokenHash(token);
      const m = s.members.find(member => constantEqual(member.hash, hash));
      if (!m || (!this.socket(m, 'room') && m.expires <= Date.now())) throw new AdmissionError(403, 'forbidden');
      const [, , publisher = '', stream = '', counter = ''] = path.split('/');
      const lane: Lane = path === '/events' ? 'room' : publisher === m.id ? 'publish' : 'watch';
      if (lane !== 'room' && !this.socket(m, 'room')) throw new AdmissionError(403, 'forbidden');
      if (lane !== 'room') {
        const sequence = Number(counter);
        const previous = m.selections?.[lane];
        if (previous && (sequence < previous.sequence || (sequence === previous.sequence &&
            (previous.retired || previous.stream !== stream || previous.publisher !== publisher)))) throw new AdmissionError(409, 'closed');
        (m.selections ??= {})[lane] = { sequence, publisher, stream };
      }
      if (lane === 'publish' && m.publish && m.publish.stream !== stream) await this.endShare(s, m, 'host_left');
      if (lane === 'watch') {
        const owner = s.members.find(other => other.id === publisher);
        if (!owner || owner.publish?.stream !== stream || !this.socket(owner, 'publish')) throw new AdmissionError(409, 'closed');
        await this.endWatch(s, m);
      }
      // Expose the disconnect before replacing a media socket. This retires old
      // transports and grants even when the previous close callback arrives late.
      if (lane === 'publish' && m.publish && m.resumeUntil === undefined) {
        // A closed socket can disappear from getWebSockets before its close
        // callback publishes the outage. Retire that generation in either case.
        const previous = this.socket(m, lane);
        m.publish.serial = ++s.revision;
        if (previous) close(previous, 'replaced');
        this.media(s, m.id);
      }
      const old = this.socket(m, lane);
      const pair = new WebSocketPair();
      m[lane] = { serial: ++s.revision, publisher, stream };
      if (lane === 'room') m.room!.previews=request.headers.get('X-ScreenShare-Previews')==='1';
      this.ctx.acceptWebSocket(pair[1], [lane + ':' + m.id]);
      pair[1].serializeAttachment({ id: m.id, lane, serial: s.revision, opened: Date.now() } satisfies Attachment);
      if (old) close(old, 'replaced');
      if (lane === 'room') {
        m.entered = true; m.expires = Date.now() + GRACE;
        // Only a departure vacates the role. A temporary disconnect keeps it reserved.
        if (!s.moderator) s.moderator = m.id;
      }
      if (lane === 'publish') delete m.resumeUntil;
      await this.save(s);
      this.roster(s);
      if (lane !== 'room') this.media(s, publisher);
      return new Response(null, { status: 101, webSocket: pair[0] });
    } catch (error) { return failure(error); } }); } catch (error) { return failure(error); }
  }
  async webSocketMessage(ws: WebSocket, raw: string | ArrayBuffer) {
    await this.run(async () => {
      const a = ws.deserializeAttachment() as Attachment;
      const s = await this.ctx.storage.get<State>('room');
      const m = s?.members.find(member => member.id === a.id);
      const binding = m?.[a.lane];
      if (!s || !m || binding?.serial !== a.serial) { close(ws, 'stale'); return; }
      if (typeof raw !== 'string' || raw.length > 65536) { close(ws, 'invalid_command'); return; }
      const bytes = encoder.encode(raw);
      const minute = Math.floor(Date.now() / 60000);
      if (a.minute !== minute) { a.count = 0; a.bytes = 0; a.minute = minute; }
      a.count = (a.count ?? 0) + 1; a.bytes = (a.bytes ?? 0) + bytes.length;
      if (a.count > (a.lane === 'publish' ? 4096 : 256) || a.bytes > (a.lane === 'publish' ? 16 : 1) * 1024 * 1024) {
        close(ws, 'rate_limited'); return;
      }
      ws.serializeAttachment(a);
      if (a.lane === 'room') {
        let command;
        try { command = JSON.parse(raw); } catch { close(ws, 'invalid_command'); return; }
        if (command?.type === 'voice' && typeof command.join === 'boolean') {
          if (command.join === !!a.voice) return;
          const sockets = this.roomSockets(s);
          if (!sockets.has(m.id)) return;
          const next = (a.joins ?? 0) * VOICE_STRIDE + a.serial;
          if (command.join && (a.serial >= VOICE_STRIDE || !Number.isSafeInteger(next) ||
              [...sockets.values()].filter(c => c.attachment.voice).length >= VOICE_LIMIT)) {
            send(ws, {v:3, type:'voice.full'}); return;
          }
          // Attachments survive hibernation and expire with this socket. No
          // room storage write, directory refresh or alarm is needed for voice.
          a.voice = command.join ? next : 0;
          a.voiceRetry = command.join && command.retry === true;
          if (command.join) a.joins = (a.joins ?? 0) + 1;
          delete a.introduced;
          delete a.rounds;
          ws.serializeAttachment(a);
          sockets.set(m.id, {ws, attachment:a});
          this.roster(s, sockets);
          return;
        }
        if (command?.type === 'voice.sdp' || command?.type === 'voice.retry') {
          if (!a.voice || a.voice !== command.from || !Number.isSafeInteger(command.to) ||
              command.to <= 0 || command.to === command.from || bytes.length > 24576) return;
          const other = s.members.find(member => member.room?.serial === command.to % VOICE_STRIDE);
          const dest = other && this.connection(other, 'room');
          if (!dest || dest.attachment.voice !== command.to) return;
          const round = a.rounds?.find(([seat]) => seat === command.to)?.[1] ?? 0;
          if ((command.round ?? 0) !== round) return;
          if (command.type === 'voice.retry') {
            // Serialize simultaneous requests into a single fresh exchange for
            // this pair. Never renew a seat, disturb a third peer or save SDP.
            const now = Date.now();
            // Even the initial offer may have been lost before reaching us.
            if (!a.voiceRetry || !dest.attachment.voiceRetry || now - round < 30000) return;
            const live = new Set([...this.roomSockets(s).values()].map(c => c.attachment.voice));
            const restart = (socket: WebSocket, attachment: Attachment, remote: number) => {
              attachment.rounds = (attachment.rounds ?? []).filter(([seat]) => seat !== remote && live.has(seat));
              attachment.rounds.push([remote, now]);
              attachment.introduced = attachment.introduced?.filter(seat => seat !== remote);
              socket.serializeAttachment(attachment);
              send(socket, {v:3, type:'voice.retry', from:remote, to:attachment.voice, round:now});
            };
            restart(ws, a, command.to);
            restart(dest.ws, dest.attachment, a.voice);
            return;
          }
          // Only introductions use the roster socket. No audio, ICE trickle,
          // microphone activity or volume changes go through the service.
          if (typeof command.sdp !== 'string' || a.introduced?.includes(command.to)) return;
          // Each direction gets just one description per exchange.
          // Keep the bounded list of seat numbers on the socket, never the SDP.
          a.introduced = (a.introduced ?? []).filter(seat => seat % VOICE_STRIDE !== dest.attachment.serial &&
            s.members.some(member => member.room?.serial === seat % VOICE_STRIDE));
          a.introduced.push(command.to);
          ws.serializeAttachment(a);
          send(dest.ws, {v:3, type:'voice.sdp', from:a.voice, to:command.to, round, sdp:command.sdp});
          return;
        }
        if (command?.type === 'preview' && m.room?.previews) {
          // Room-only, transient stills. Sender identity and destination sockets
          // come from current bindings. No image enters storage or the directory.
          if (!m.publish || m.publish.stream !== command.stream || !this.socket(m,'publish')) return;
          const {width:w,height:h,rgb,seats}=command;
          if (!Number.isInteger(w) || !Number.isInteger(h) || w<0 || h<0 || w>96 || h>64 ||
              (!w)!==(!h) || typeof rgb!=='string' || rgb.length!==4*w*h || !/^[A-Za-z0-9+/]*$/.test(rgb) ||
              !Array.isArray(seats) || seats.length>64 || !seats.every(Number.isSafeInteger)) return;
          const to=new Set(seats);
          for(const other of s.members) if(other!==m && other.room?.previews && to.has(other.room.serial)){
            const dest=this.socket(other,'room');
            if(dest)send(dest,{v:3,type:'preview',peer:m.id,stream:m.publish.stream,width:w,height:h,rgb});
          }
          return;
        }
        if (command?.type === 'leave' && Object.keys(command).length === 1) await this.remove(s, m, 'host_left');
        else if (command?.type === 'remove' && Object.keys(command).length === 2 && m.id === s.moderator && command.peer !== m.id) {
          const target = s.members.find(other => other.id === command.peer);
          if (target) await this.remove(s, target, 'kicked');
        } else if (command?.type === 'rename' && Object.keys(command).length === 2 && normalizeName(command.name)) {
          m.name = normalizeName(command.name)!;
          ++s.revision;
          if (m.publish) this.media(s, m.id);
          if (m.watch) this.media(s, m.watch.publisher);
        } else if (command?.type === 'settings' && Object.keys(command).length === 5 && normalizeName(command.name,64,256) &&
            typeof command.public === 'boolean' && Number.isInteger(command.limit) && command.limit >= 2 && command.limit <= 64) {
          if (s.moderator !== m.id || command.revision !== s.policyRevision) {
            send(ws,{v:3,type:'settings.conflict'}); this.roster(s); return;
          }
          s.policy = {name:normalizeName(command.name,64,256)!,visibility:command.public?'public':'unlisted',viewerLimit:command.limit-1};
          ++s.policyRevision;
        } else { close(ws, 'invalid_command'); return; }
        ++s.revision; await this.save(s); this.roster(s); return;
      }
      const result = validateClientCommand(bytes);
      if (!result.ok || result.message.roomId !== binding.stream) { close(ws, 'invalid_command'); return; }
      const msg = result.message;
      if (msg.type === 'state.resync') { this.media(s, binding.publisher); return; }
      if (msg.type === 'peer.leave') {
        send(ws, { v: 2, type: 'command.result', roomId: binding.stream, requestId: msg.requestId, payload: { status: 'ok' } });
        const selection = m.selections?.[a.lane];
        if (selection) selection.retired = true;
        if (a.lane === 'publish') await this.endShare(s, m, 'host_left'); else await this.endWatch(s, m);
        ++s.revision; await this.save(s); this.roster(s); return;
      }
      if (!String(msg.type).startsWith('signal.')) {
        send(ws, { v: 2, type: 'command.result', roomId: binding.stream, requestId: msg.requestId,
          payload: { status: 'error', code: 'forbidden' } }); return;
      }
      const host = a.lane === 'publish' ? m : s.members.find(other => other.id === msg.toPeerId);
      const viewer = a.lane === 'watch' ? m : s.members.find(other => other.id === msg.toPeerId);
      if (!host?.publish || !viewer?.watch || host.id !== binding.publisher || viewer.watch.publisher !== host.id ||
          viewer.watch.stream !== binding.stream || host.publish.stream !== binding.stream) return;
      const dest = a.lane === 'publish' ? this.socket(viewer, 'watch') : this.socket(host, 'publish');
      if (!dest) return;
      const h = { peerId: host.id, role: 'host', generation: host.publish.serial };
      const v = { peerId: viewer.id, role: 'viewer', generation: viewer.watch.serial };
      const key = 'signal:' + viewer.id;
      const decision = authorizeSignal(msg, a.lane === 'publish' ? h : v, a.lane === 'publish' ? v : h,
        await this.ctx.storage.get<SignalSession>(key), await tokenHash(String(msg.connectionId)), Date.now());
      if (!decision.ok) { if (decision.reason !== 'stale_connection') close(ws, decision.reason); return; }
      await this.ctx.storage.put(key, decision.session);
      send(dest, { ...msg, fromPeerId: m.id });
    });
  }
  async webSocketClose(ws: WebSocket) {
    await this.run(async () => {
      const a = ws.deserializeAttachment() as Attachment;
      const s = await this.ctx.storage.get<State>('room');
      const m = s?.members.find(member => member.id === a.id);
      if (!s || !m || m[a.lane]?.serial !== a.serial) return;
      if (a.lane === 'watch') await this.endWatch(s, m);
      if (a.lane === 'room') { delete m.room; m.expires = Date.now() + GRACE; }
      if (a.lane === 'publish') { m.resumeUntil = Date.now() + 35000; ++s.revision; this.media(s, m.id); }
      ++s.revision; await this.save(s); this.roster(s);
    });
  }
  async webSocketError(ws: WebSocket) { close(ws, 'transport_error'); await this.webSocketClose(ws); }
  async alarm() {
    await this.run(async () => {
      const s = await this.ctx.storage.get<State>('room');
      if (!s) return;
      let changed = false;
      for (const m of [...s.members]) {
        const ws = this.socket(m, 'room');
        if (ws) {
          const last = this.ctx.getWebSocketAutoResponseTimestamp(ws)?.getTime() ?? (ws.deserializeAttachment() as Attachment).opened;
          m.expires = last + GRACE;
        }
        if (m.expires <= Date.now()) { await this.remove(s, m, 'host_expired'); changed = true; }
        else {
          for (const lane of ['publish','watch'] as const) {
            const media = this.socket(m,lane);
            if (!media) continue;
            const last = this.ctx.getWebSocketAutoResponseTimestamp(media)?.getTime() ?? (media.deserializeAttachment() as Attachment).opened;
            if (last + GRACE > Date.now()) continue;
            if (lane === 'watch') await this.endWatch(s,m,'host_expired');
            else await this.endShare(s,m,'host_expired');
            changed = true;
          }
          if (m.resumeUntil && m.resumeUntil <= Date.now()) { await this.endShare(s, m, 'host_expired'); changed = true; }
        }
      }
      ++s.revision; await this.save(s); if (changed) this.roster(s);
    });
  }
}
