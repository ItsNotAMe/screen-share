import { test } from 'node:test';
import assert from 'node:assert/strict';
import { build } from 'esbuild';
import { Miniflare } from 'miniflare';
import { validateServerEvent } from '../src/v2/protocol.ts';

async function roomFixture(t) {
  // A private fixture can advance disconnected membership expiry without
  // sleeping for 90 seconds. No test route is exposed by the public worker.
  const bundle = await build({ stdin:{resolveDir:process.cwd(),contents:`
    export { default, V2Room, V2Directory, V2Control } from './src/v2/worker.ts';
    import { SharedRoom as Base } from './src/shared/room.ts';
    export class SharedRoom extends Base {
      saves = 0;
      async save(state) { ++this.saves; return super.save(state); }
      async fetch(request) {
        if (new URL(request.url).pathname === '/test/saves') return Response.json(this.saves);
        if (new URL(request.url).pathname !== '/test/expire-disconnected') return super.fetch(request);
        await this.lane.run(async () => {
          const state = await this.ctx.storage.get('room');
          for (const member of state.members) if (!member.room) member.expires=0;
          await this.ctx.storage.put('room',state);
        });
        await this.alarm(); return new Response(null,{status:204});
      }
    }`}, bundle:true, write:false, format:'esm', target:'es2022' });
  const mf = new Miniflare({ modules:true, script:bundle.outputFiles[0].text, compatibilityDate:'2026-05-21',
    durableObjects:Object.fromEntries(Object.entries({ V2_ROOMS:'V2Room', V2_CONTROL:'V2Control',
      V2_DIRECTORY:'V2Directory', SHARED_ROOMS:'SharedRoom' }).map(([k,className]) => [k,{className,useSQLite:true}])) });
  t.after(() => mf.dispose());
  const request = (path, body, headers={}) => mf.dispatchFetch('https://test'+path, {method:body?'POST':'GET',
    headers:{'CF-Connecting-IP':'192.0.2.2',...(body?{'Content-Type':'application/json'}:{}),...headers},
    body:body?JSON.stringify(body):undefined});
  const create = async () => (await request('/v3/rooms',{v:2,nickname:'Alice',password:'friends',
    policy:{name:'Friends',visibility:'public',viewerLimit:2}})).json();
  const a = await create(), path = '/v3/rooms/'+a.roomId;
  const auth = member => ({ Upgrade:'websocket', Authorization:'Bearer '+member.token });
  const wait = async predicate => {
    const deadline = Date.now()+4500;
    while (!await predicate()) { if (Date.now()>deadline) throw new Error('Missing room transition: '+predicate); await new Promise(r=>setTimeout(r,10)); }
  };
  const open = async (who,route='events',previews=true) => {
    const res = await request(path+'/'+route,undefined,{...auth(who),
      ...(route==='events' && previews ? {'X-ScreenShare-Previews':'1'} : {})}); assert.equal(res.status,101);
    const socket=res.webSocket, events=[];
    socket.addEventListener('message',e=>events.push(JSON.parse(e.data))); socket.accept();
    t.after(()=>{try{socket.close();}catch{}});
    await wait(()=>events.length>0);
    if(route!=='events') assert.ok(validateServerEvent(new TextEncoder().encode(JSON.stringify(events[0]))).ok);
    return { events, last:()=>events.at(-1), send:message=>socket.send(JSON.stringify(message)), socket };
  };
  const join = (nickname,password='friends') => request(path+'/join',{v:2,nickname,password});
  return {mf,request,create,a,path,auth,wait,open,join};
}

const hostNames = {'X-ScreenShare-Directory-Features':'host-nickname'};
const listing = async (request, headers=hostNames) =>
  (await (await request('/v3/rooms',undefined,headers)).json()).payload.rooms;

test('public directory pushes the current moderator on rename and succession', async t => {
  const {a,open,join,wait,request}=await roomFixture(t);
  const host=await open(a);
  await wait(async()=> (await listing(request)).length===1);
  const response=await request('/v3/directory/events',undefined,{Upgrade:'websocket',...hostNames});
  assert.equal(response.status,101);
  const events=[], socket=response.webSocket;
  socket.addEventListener('message',e=>events.push(JSON.parse(e.data)));
  socket.accept(); t.after(()=>socket.close());
  await wait(()=>events.length);
  assert.equal(events[0].payload.rooms[0].hostNickname,'Alice');
  assert.equal(Object.hasOwn((await listing(request,{}))[0],'hostNickname'),false);
  const member=await (await join('Blair')).json(), next=await open(member);
  await wait(()=>events.at(-1).payload.room?.viewerCount===1);
  assert.equal(events.at(-1).payload.room.hostNickname,'Alice');
  host.send({type:'rename',name:'Alice Cooper'});
  await wait(()=>events.at(-1).payload.room?.hostNickname==='Alice Cooper');
  host.send({type:'leave'});
  await wait(()=>next.last().moderator===member.peerId && events.at(-1).payload.room?.hostNickname==='Blair');
  assert.equal((await listing(request))[0].hostNickname,'Blair');
  next.send({type:'settings',name:'Friends',public:false,limit:3,revision:1});
  await wait(()=>events.at(-1).payload.op==='remove');
  assert.deepEqual(await listing(request),[]);
});

test('voice setup, leave and rejoin do not rewrite room storage', async t => {
  const {mf,a,wait,open,join}=await roomFixture(t);
  const ar=await open(a), b=await (await join('Blair')).json(), br=await open(b);
  const ns=await mf.getDurableObjectNamespace('SHARED_ROOMS');
  const saves=async ()=>(await ns.get(ns.idFromName(a.roomId)).fetch('https://internal/test/saves')).json();
  const baseline=await saves();
  assert.ok(baseline>0);
  const seat=who=>ar.last().members.find(m=>m.id===who.peerId)?.voice;
  ar.send({type:'voice',join:true});
  br.send({type:'voice',join:true});
  await wait(()=>seat(a) && seat(b));
  const first=seat(b);
  ar.send({type:'voice.sdp',from:seat(a),to:first,sdp:'offer'});
  await wait(()=>br.last().sdp==='offer');
  br.send({type:'voice',join:false});
  await wait(()=>seat(b)===0);
  br.send({type:'voice',join:true});
  await wait(()=>seat(b) && seat(b)!==first);
  assert.equal(await saves(),baseline);
  // A normal room change must preserve the socket's join and publish it to late arrivals.
  const late=await open(await (await join('Casey')).json());
  assert.equal(late.last().members.find(m=>m.id===b.peerId).voice,seat(b));
});

test('voice only introduces current opted-in seats and never revives an old join', async t => {
  const {a,wait,open,join}=await roomFixture(t);
  const ar=await open(a), b=await (await join('Blair')).json(), br=await open(b);
  const cr=await open(await (await join('Casey')).json());
  const seat=(room,who)=>room.events.findLast(e=>e.type==='room').members.find(m=>m.id===who.peerId)?.voice;
  assert.equal(cr.last().voiceLimit,8);
  assert.ok(cr.last().members.every(m=>!m.voice));
  ar.send({type:'voice',join:true});
  br.send({type:'voice',join:true});
  await wait(()=>seat(ar,a) && seat(ar,b));
  const intro={type:'voice.sdp',from:seat(ar,a),to:seat(ar,b),sdp:'introduction'};
  cr.send({...intro,sdp:'impersonation'});
  ar.send({...intro,sdp:'x'.repeat(25000)});
  ar.send(intro);
  ar.send({...intro,sdp:'duplicate'});
  await wait(()=>br.events.some(e=>e.sdp==='introduction'));
  br.send({type:'voice',join:false});
  await wait(()=>!seat(ar,b));
  ar.send({...intro,sdp:'left'});
  br.send({type:'voice',join:true});
  await wait(()=>seat(ar,b) && seat(ar,b)!==intro.to);
  ar.send({...intro,sdp:'stale'});
  ar.send({...intro,to:seat(ar,b),sdp:'current'});
  await wait(()=>br.events.some(e=>e.sdp==='current'));
  assert.deepEqual(br.events.filter(e=>e.sdp).map(e=>e.sdp),['introduction','current']);
  assert.ok(!cr.events.some(e=>e.sdp));
  const replacement=await open(b);
  assert.equal(seat(replacement,b),0);
  assert.equal(seat(replacement,a),intro.from);
  assert.ok(replacement.last().members.every(m=>m.viewers===0 && !m.stream));
});

test('both callers can request the same bounded voice retry without restarting other links', async t => {
  const {mf, a, wait, open, join} = await roomFixture(t);
  const ar = await open(a), b = await (await join('Blair')).json(), br = await open(b);
  const c = await (await join('Casey')).json(), cr = await open(c);
  for (const socket of [ar, br]) socket.send({type:'voice', join:true, retry:true});
  cr.send({type:'voice', join:true}); // Previous client does not support retries.
  await wait(() => ar.last().members.every(m => m.voice));
  const roster = ar.last().members;
  const seat = who => roster.find(m => m.id === who.peerId).voice;
  const ab = {from:seat(a), to:seat(b)}, ba = {from:seat(b), to:seat(a)};
  const ac = {from:seat(a), to:seat(c)};
  const ns = await mf.getDurableObjectNamespace('SHARED_ROOMS');
  const saves = async () => (await ns.get(ns.idFromName(a.roomId)).fetch('https://internal/test/saves')).json();
  const initial = await saves();
  ar.send({...ab, type:'voice.sdp', sdp:'lost offer'});
  ar.send({...ac, type:'voice.sdp', sdp:'other'});
  await wait(() => br.last().sdp && cr.last().sdp);
  cr.send({...ab, type:'voice.retry'});
  ar.send({...ac, type:'voice.retry'});
  ar.send({...ab, type:'voice.retry'});
  br.send({...ba, type:'voice.retry'});
  await wait(() => ar.last().type === 'voice.retry' && br.last().type === 'voice.retry');
  const round = ar.last().round;
  assert.ok(round > 0 && round === br.last().round);
  br.send({...ba, type:'voice.sdp', sdp:'late answer'});
  ar.send({...ab, type:'voice.sdp', round, sdp:'fresh offer'});
  ar.send({...ab, type:'voice.retry', round});
  ar.send({...ab, type:'voice.sdp', round, sdp:'duplicate'});
  br.send({...ba, type:'voice.sdp', round, sdp:'fresh answer'});
  await wait(() => ar.last().sdp === 'fresh answer' && br.last().sdp === 'fresh offer');
  for (const socket of [ar, br]) assert.equal(socket.events.filter(e => e.type === 'voice.retry').length, 1);
  assert.deepEqual(ar.events.filter(e => e.sdp).map(e => e.sdp), ['fresh answer']);
  assert.deepEqual(br.events.filter(e => e.sdp).map(e => e.sdp), ['lost offer','fresh offer']);
  assert.equal(cr.last().sdp, 'other');
  assert.equal(await saves(), initial);
  // The first offer may not make it to the service. A new voice seat
  // starts fresh and the retired pair can no longer request a restart.
  br.send({type:'voice', join:false});
  await wait(() => ar.last().type === 'room' && !ar.last().members.find(m => m.id === b.peerId).voice);
  br.send({type:'voice', join:true, retry:true});
  await wait(() => ar.last().members.find(m => m.id === b.peerId).voice);
  const replacement = ar.last().members.find(m => m.id === b.peerId).voice;
  ar.send({...ab, type:'voice.retry'});
  ar.send({...ab, to:replacement, type:'voice.retry'});
  await wait(() => br.last().type === 'voice.retry' && br.last().to === replacement);
  assert.equal(ar.events.filter(e => e.type === 'voice.retry').length, 2);
});

test('voice capacity is independent of room capacity and frees on removal', async t => {
  const {a,wait,open,join}=await roomFixture(t);
  const host=await open(a);
  host.send({type:'settings',revision:1,name:'Friends',public:true,limit:9});
  await wait(()=>host.last().limit===9);
  host.send({type:'voice',join:true});
  const guests=[];
  for(let i=0;i<8;++i) {
    const guest=await (await join('Friend '+i)).json();
    guests.push(guest);
    const room=await open(guest);
    room.send({type:'voice',join:true});
    if(i<7) await wait(()=>host.last().members.filter(m=>m.voice).length===i+2);
    else {
      await wait(()=>room.last().type==='voice.full');
      assert.equal(host.last().members.length,9);
      host.send({type:'remove',peer:guests[0].peerId});
      await wait(()=>room.last().members?.length===8);
      room.send({type:'voice',join:true});
      await wait(()=>room.last().members.every(m=>m.voice));
    }
  }
});

for (const departure of ['leave','disconnect']) test('streams survive creator '+departure, {timeout:45000}, async t => {
  const {mf,request,create,a,path,auth,wait,open,join}=await roomFixture(t);
  const ar = await open(a);
  if (departure==='leave') {
    const admission=await request('/v2/rooms',{v:2,nickname:'Host',password:'',policy:{name:'Classic',visibility:'public',viewerLimit:2}});
    assert.equal(admission.status,201); const classic=await admission.json();
    const res=await request('/v2/rooms/'+classic.roomId+'/events',undefined,auth(classic));
    assert.equal(res.status,101); const ws=res.webSocket; ws.accept(); t.after(()=>{try{ws.close();}catch{}});
    const listed=async version=>(await (await request('/'+version+'/rooms')).json()).payload.rooms.map(room=>room.roomId);
    await wait(async()=>{const rooms=await listed('v3');return rooms.includes(a.roomId) && rooms.includes(classic.roomId);});
    assert.deepEqual(await listed('v2'),[classic.roomId]);
  }
  assert.equal((await join('B','wrong')).status,403);
  const b=await (await join('Blair')).json(), br=await open(b,'events',false);
  const c=await (await join('Casey')).json(), cr=await open(c);
  const settings = {type:'settings',name:'Friday games',public:true,limit:3,revision:1};
  cr.send(settings);
  await wait(()=>cr.events.some(m=>m.type==='settings.conflict'));
  ar.send(settings);
  await wait(()=>cr.last().name==='Friday games' && cr.last().policyRevision===2);
  ar.send({...settings,name:'Old edit'});
  await wait(()=>ar.events.some(m=>m.type==='settings.conflict'));
  br.send({type:'rename',name:'Blair and friends'});
  await wait(()=>cr.last().members.some(m=>m.name==='Blair and friends'));
  assert.equal((await join('Full')).status,409);
  const external=await create();
  assert.equal((await request(path+'/events',undefined,auth(external))).status,403);
  const aId='a'.repeat(32), bId='b'.repeat(32);
  const aMedia='media/'+a.peerId+'/'+aId+'/1', bMedia='media/'+b.peerId+'/'+bId+'/2';
  assert.equal((await request(path+'/'+aMedia,undefined,auth(b))).status,409);
  let ap=await open(a,aMedia);
  const bp=await open(b,bMedia);
  await wait(()=>cr.last().members.filter(m=>m.live).length===2);
  const viewers=(id)=>cr.last().members.find(m=>m.id===id)?.viewers;
  assert.equal(viewers(a.peerId),0);assert.equal(viewers(b.peerId),0);
  assert.equal(ap.last().payload.members.length,1);
  const seats=cr.last().members;
  assert.equal(seats.find(m=>m.id===b.peerId).previewSeat,0);
  const still={type:'preview',stream:aId,width:2,height:1,rgb:'AAAA////',seats:seats.map(m=>m.previewSeat)};
  ar.send(still);await wait(()=>cr.events.some(e=>e.type==='preview' && e.peer===a.peerId && e.rgb===still.rgb));
  assert.ok(!br.events.some(e=>e.type==='preview'));
  assert.equal(ap.last().payload.members.length,1);
  cr.send({...still,rgb:'////////'}); // A non-publisher cannot supply a thumbnail.
  cr.send({type:'rename',name:'Casey'});
  await wait(()=>cr.last().type==='room');
  assert.ok(!ar.events.some(e=>e.type==='preview' && e.rgb==='////////'));
  const bw=await open(b,aMedia), cw=await open(c,aMedia);
  await wait(()=>ap.last().payload.members.length===3);
  await wait(()=>viewers(a.peerId)===2 && viewers(b.peerId)===0);
  assert.ok(!cr.last().members.some(m=>'watch' in m || 'watching' in m || 'audience' in m));
  ap.socket.close();
  await wait(()=>cw.last().payload?.status==='reconnecting');
  ap=await open(a,aMedia);
  await wait(()=>cw.last().payload?.status==='open' && ap.last().payload.members.length===3);
  const offer=(id,to,connectionId)=>({v:2,roomId:id,type:'signal.offer',toPeerId:to,connectionId,payload:{sdp:'fixture'}});
  ap.send(offer(aId,c.peerId,'first'));
  await wait(()=>cw.events.some(m=>m.type==='signal.offer' && m.fromPeerId===a.peerId));
  const cNew=await open(c,bMedia);
  assert.equal((await request(path+'/'+aMedia,undefined,auth(c))).status,409);
  await wait(()=>ap.last().payload.members.length===2 && bp.last().payload.members.length===2);
  await wait(()=>viewers(a.peerId)===1 && viewers(b.peerId)===1);
  ap.send(offer(aId,c.peerId,'retired'));
  bp.send(offer(bId,c.peerId,'second'));
  await wait(()=>cNew.events.some(m=>m.type==='signal.offer'&&m.connectionId==='second'));
  assert.ok(!cNew.events.some(m=>m.connectionId==='retired'));
  const rebound=await open(b);
  assert.equal(rebound.last().members.find(m=>m.id===b.peerId).stream,bId);
  if (departure==='leave') ar.send({type:'leave'});
  else {
    ar.socket.close();
    await wait(()=>cr.last().members.some(m=>m.id===a.peerId && !m.connected));
    assert.equal(cr.last().moderator,a.peerId);
    const recovered=await open(a);
    assert.equal(recovered.last().moderator,a.peerId);
    recovered.socket.close();
    await wait(()=>cr.last().members.some(m=>m.id===a.peerId && !m.connected));
    const ns=await mf.getDurableObjectNamespace('SHARED_ROOMS');
    assert.equal((await ns.get(ns.idFromName(a.roomId)).fetch('https://internal/test/expire-disconnected')).status,204);
  }
  await wait(()=>cr.last().members.length===2 && cr.last().moderator===b.peerId);
  await wait(async()=> (await listing(request)).find(row=>row.roomId===a.roomId)?.hostNickname==='Blair and friends');
  await wait(()=>bw.events.some(m=>m.type==='room.closed'));
  assert.equal(cr.last().members.find(m=>m.id===b.peerId).stream,bId);
  cNew.send({v:2,type:'signal.answer',roomId:bId,toPeerId:b.peerId,connectionId:'second',payload:{sdp:'fixture'}});
  await wait(()=>bp.events.some(m=>m.type==='signal.answer' && m.fromPeerId===c.peerId));
  assert.equal((await request(path+'/events',undefined,auth(a))).status,403);
  rebound.send({type:'remove',peer:c.peerId});
  await wait(()=>cr.events.some(m=>m.type==='closed'&&m.reason==='kicked') && bp.last().payload.members.length===1);
  await wait(()=>rebound.last().members.find(m=>m.id===b.peerId)?.viewers===0);
  assert.equal((await request(path+'/'+bMedia,undefined,auth(c))).status,403);
  rebound.send({type:'leave'});
  await wait(()=>bp.events.some(m=>m.type==='room.closed'));
  assert.ok([404,409].includes((await join('Late')).status));
});

test('a preview addressed before reconnect cannot reach the replacement connection', async t => {
  const {a,open,join,wait}=await roomFixture(t);
  const publisher=await open(a);
  const stream='a'.repeat(32);
  await open(a,'media/'+a.peerId+'/'+stream+'/1');
  const b=await (await join('Blair')).json();
  const first=await open(b);
  const seat=room=>room.last().members.find(m=>m.id===b.peerId).previewSeat;
  const previous=seat(first);
  const replacement=await open(b);
  const current=seat(replacement);
  assert.ok(previous && current && previous!==current);
  const preview={type:'preview',stream,width:1,height:1};
  publisher.send({...preview,rgb:'/wAA',seats:[previous]});
  publisher.send({...preview,rgb:'AP8A',seats:[current]});
  await wait(()=>replacement.events.some(e=>e.type==='preview' && e.rgb==='AP8A'));
  assert.deepEqual(replacement.events.filter(e=>e.type==='preview').map(e=>e.rgb),['AP8A']);
});

test('the same invite admits a removed publisher as a fresh member while the other viewer stays connected', async t => {
  const {a,open,join,wait,request,path,auth}=await roomFixture(t);
  const host=await open(a), removed=await (await join('Blair')).json(), oldRoom=await open(removed);
  const remaining=await (await join('Casey')).json(), remainingRoom=await open(remaining);
  const shared='a'.repeat(32), retired='b'.repeat(32);
  const media='media/'+a.peerId+'/'+shared+'/1', oldMedia='media/'+removed.peerId+'/'+retired+'/1';
  const publisher=await open(a,media), viewer=await open(remaining,media);
  await open(removed,oldMedia);await open(removed,media);
  const members=()=>remainingRoom.events.filter(e=>e.type==='room').at(-1).members;
  const viewers=()=>members().find(m=>m.id===a.peerId)?.viewers;
  await wait(()=>viewers()===2);
  host.send({type:'remove',peer:removed.peerId});
  await wait(()=>oldRoom.events.some(e=>e.type==='closed' && e.reason==='kicked') && viewers()===1);
  assert.equal((await join('Blair','wrong')).status,403);
  const admission=await join('Blair');assert.equal(admission.status,200);
  const fresh=await admission.json();assert.notEqual(fresh.peerId,removed.peerId);assert.notEqual(fresh.token,removed.token);
  await open(fresh);
  await wait(()=>members().some(m=>m.id===fresh.peerId));
  assert.equal(viewers(),1);
  assert.deepEqual(members().filter(m=>m.name==='Blair').map(m=>[m.id,m.live,m.stream,m.viewers]),[[fresh.peerId,false,'',0]]);
  for(const route of ['events',media,oldMedia])assert.equal((await request(path+'/'+route,undefined,auth(removed))).status,403);
  assert.equal((await request(path+'/'+oldMedia,undefined,auth(fresh))).status,409);
  await open(fresh,media);await wait(()=>viewers()===2);
  assert.equal(viewer.socket.readyState,1);
  await wait(()=>publisher.last().payload.members.some(m=>m.peerId===fresh.peerId));
  assert.deepEqual(publisher.last().payload.members.map(m=>m.peerId).sort(),[a.peerId,remaining.peerId,fresh.peerId].sort());
});

test('when no successor is online, the first member back can manage the room', async t => {
  const {a,open,join,wait,request}=await roomFixture(t);
  const host=await open(a);
  // A pending admission is not a participant. Its ID is absent from every client roster.
  const pending=await (await join('Pending')).json();
  const member=await (await join('Blair')).json(), blair=await open(member);
  blair.socket.close();
  await wait(()=>host.last().members.some(m=>m.id===member.peerId && !m.connected));
  host.send({type:'leave'});await wait(()=>host.last().type==='closed');
  await wait(async()=>{const [room]=await listing(request);return room?.viewerCount===1 && !Object.hasOwn(room,'hostNickname');});
  const back=await open(member);
  await wait(async()=> (await listing(request))[0]?.hostNickname==='Blair');
  assert.equal(back.last().moderator,member.peerId);
  const late=await open(pending);
  assert.equal(late.last().moderator,member.peerId);
  back.send({type:'settings',name:'Still open',public:true,limit:3,revision:1});
  await wait(()=>late.last().name==='Still open');
});

test('host succession skips an earlier offline member who returns later', async t => {
  const {a,open,join,wait}=await roomFixture(t);
  const host=await open(a);
  const b=await (await join('Blair')).json(), blair=await open(b);
  const c=await (await join('Casey')).json(), casey=await open(c);
  blair.socket.close();await wait(()=>casey.last().members.some(m=>m.id===b.peerId && !m.connected));
  host.send({type:'leave'});await wait(()=>casey.last().moderator===c.peerId);
  const back=await open(b);
  assert.equal(back.last().moderator,c.peerId);
  casey.send({type:'leave'});await wait(()=>back.last().moderator===b.peerId);
});
