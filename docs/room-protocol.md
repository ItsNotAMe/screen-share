# Room protocol and ownership

The CLI and classic rooms use v2. Updated Windows clients can also use the
shared-room service. Implementation and contract tests live in `backend/room`,
`signaling-worker/src` and `tests`.

## Shared room ownership and connections

A shared room has one Durable Object for membership, moderation, and signaling.
The creator initially moderates. Leaving or expiring transfers moderation to a
remaining connected member, with admission order breaking ties. If all remaining
members are offline, the next participant to connect takes over. The final
departure closes the room and retires its directory entry and capacity lease.
Classic and shared rooms count against the same service cap. The updated
directory also receives classic room publications. Older clients continue to
subscribe to the classic directory.

Admission uses HTTPS and the existing bounded, password-checked request.
The `sr_` room ID in an invite is public. Each member receives a separate random
256-bit bearer token. The service stores its digest. The client holds the token
in memory and sends it in the authorization header on the configured service’s
WSS origin. A room link cannot choose a server. The admission role identifies
which request created the membership. Current moderator authority comes from
the server’s room state. Room policy writes compare the observed policy revision.

The room socket carries the roster. Media sockets bind an authenticated member
to one publisher, stream incarnation, and selection sequence. Each publisher has
one outgoing session, with peers added only for current subscribers. Each watcher
gets one incoming session, including when both people watch each other. A
replaced socket or delayed selection cannot reinstate an older subscription.
The server validates the sender, destination, direction, connection generation,
and message budgets before forwarding WebRTC signaling. The client verifies
the publisher identity in the media roster. Media and remote input use the
existing encrypted WebRTC transports. The signaling service remains trusted
for participant identity and exchanging WebRTC fingerprints.

The optional voice mesh is independent of both media roles. A compatible
service announces `voiceLimit: 8` and each connected member's `voice`
seat in the roster. A missing capability hides the feature. The client
sends `{type: "voice", join: true}` only after an explicit join. A zero
seat means disconnected. A positive seat is unique to that join on that
room socket. Leaving voice, removal, or replacing the socket retires it.
The UI requires a fresh join after room reconnection and always starts muted.
Local listening volume and mute follow the room member across voice rejoins
and temporary disconnects. A departed member's settings are discarded.
Changing the Windows default microphone during capture mutes voice. Unmute
or press push-to-talk again to use the new microphone.
While the mic is open, the local echo canceller uses room voice playback,
the watched stream after volume and mute, and shared-source audio. These
references stay on the device and are never mixed into outgoing voice.

For each pair of live seats the lower seat offers a direct audio-only
WebRTC connection with a negotiated state channel. The room socket routes
one `voice.sdp` per direction per exchange, including gathered candidates. The service
checks the sender's authenticated socket and both current seats and retains
only seat numbers and retry timestamps for duplicate suppression. It never relays
audio. Mute changes use a single byte on the peer channel, and speaking
activity is measured at the receiver. No screen subscription, viewer count
or input permission is associated with voice.

Clients advertise `retry: true` on voice join. Only when both live seats
advertise `voiceRetry` in the roster can a failed link request `voice.retry`.
The service sends both endpoints a new round number. Descriptions from an
older round are ignored. Each client retries once, then needs 30 seconds
of healthy audio transport to retry again. The service independently limits
retries to one per pair per 30 seconds. State stays on the two sockets.
Other links and microphone settings stay intact. A lost room connection
still retires the voice seat and requires a fresh muted join.

Updated clients opt in to still previews on the room socket with
`X-ScreenShare-Previews: 1`. The publisher keeps one image of its current source
in memory and sends it to each new or reconnected participant. Images use bounded
RGB pixels (at most 96 × 64). The service can read these stills. It forwards them
only from the current publisher to opted-in room connections, without storing
pixels or including them in directory listings. Preview delivery creates no media
subscription or input permission.

Stream switches tear down old input grants. Moderator status grants no mouse,
keyboard or controller permission. Removing a member retires both media roles
and their token. A room socket may reconnect for 90 seconds. A dropped publisher
may resume the same stream for 35 seconds before the next expiry sweep. The
service keeps existing subscribers during this short outage. Fresh connections
recreate media peers and require fresh input approval.

## Game mouse input

The encrypted input protocol retains SIN version 2 and adds kinds 10
(RelativePointer), 11 (RelativeButton) and 12 (RelativeWheel). Existing kind bytes
and payloads remain unchanged. All three carry the captured source generation
as a big-endian uint64. RelativePointer adds two finite float32 motion counts in
[-32767,32767]; RelativeButton adds a button byte (0..4) and a boolean byte;
RelativeWheel adds two int16 wheel deltas in [-1200,1200]. Both endpoints need
these kinds for Game mouse; older clients discard unknown kinds.

RelativePointer uses an independent slot on the unordered state lane. Queued
counts add, saturating at the motion bounds, instead of replacing previous motion;
different source generations never combine. Expired host samples are discarded.
Buttons and wheels use the reliable lane. Permission epochs, sequence validation,
source identity, exclusive mouse ownership, watchdog and release rules apply to
relative input exactly as they do to absolute input. Backpressure drops motion
instead of building a delayed camera backlog. No Worker deployment is needed.

## Ownership and threading

The input watchdog separates authorization from held state. A 300 ms input gap
calls the sink's Pause operation on the input owner, preserving granted
capabilities and device allocation after successful neutralization. The host
sends the existing Permission message with unchanged capabilities and a higher
permission epoch. Pre-gap queued input is discarded; clients clear cached state
and recreate epoch-bound readers. Heartbeats alone do not resume a paused sink;
fresh input under the renewed epoch does. No message/schema version changes are
required. Revoke during neutralization wins over late completion.
Viewer withdrawal pending during renewal is forwarded under the new epoch;
renewal cannot cancel the viewer's Release action. A sink that
cannot neutralize safely falls back to full revocation/release. Backend failure,
disconnect, source changes and reliable-channel backpressure retain revocation.
A queued zero-capability release acknowledgement is retained ahead of a newer
explicit host grant so a quick release/regrant can complete in order.

Native RoomSocket snapshot events include an optional accepted revision together
with the immutable state payload and transport generation. Use that revision for
expectedRevision mutations; non-snapshot events carry no state revision. Never
query changing network-thread state from a UI/signaling consumer to recover it.

The session coordinator owns session/viewer generations and cancellation on one
control executor. It consumes immutable room snapshots and directs one WebRTC
PeerConnection per viewer. It does not parse JSON or run codec loops.

The room transport owns Qt Network/WebSockets on a dedicated networking event
loop. Wire decoding and revision tracking run there; validated immutable results
are queued to the coordinator. Stop disconnects callbacks and invalidates the
subscription generation before closing sockets. An already queued callback carries
its original generation and cannot update the replacement subscription.

Windows capture/audio, codecs and presentation remain separate from room transport.
Input goes over encrypted WebRTC data channels, not the Worker or status timer.
Video uses bounded latest-frame queues and WebRTC congestion control; manual
resolution is fixed and manual bitrate is a ceiling. This separation is essential
to the gaming latency targets, which still require external measurement.

## Client commands (implemented validation)

All messages are UTF-8 JSON objects with exact keys `v:2`, `type`, and `payload`.
Room sockets also require `roomId`. Directory sockets permit only `state.resync`
without `roomId`. Unknown fields and types are rejected, including client-supplied
`fromPeerId`, `revision`, tokens and role fields. Identifiers use 1–128 ASCII
letters, digits, underscores or hyphens. Revisions are integers 0–9007199254740991.

| Type | Additional envelope keys | Exact payload |
|---|---|---|
| profile.update | requestId | nickname, expectedRevision |
| room.update | requestId | expectedRevision and at least one of name, visibility, viewerLimit |
| peer.disconnect | requestId | peerId |
| peer.leave | requestId | empty object |
| signal.offer / signal.answer | connectionId, toPeerId | sdp |
| signal.candidate | connectionId, toPeerId | candidate, sdpMid, sdpMLineIndex; optional usernameFragment |
| signal.restart_request | connectionId, toPeerId | empty object |
| state.resync | none | empty object |

Room visibility is `public` or `unlisted`; viewerLimit is 1–63. Lowering the
limit does not evict existing members. Password rotation is not a room update.

Names are NFC-normalized and trimmed using the explicit Unicode White_Space set
in both implementations. After trimming, reject C0/C1 controls, Arabic letter
mark, left/right direction marks, bidi overrides/embeddings/isolates and BOM.
Unpaired UTF-16 surrogates are invalid. Nicknames require 1–32 code points and
at most 128 UTF-8 bytes; room names use 1–64 and 256 respectively. Raw names
are bounded at 1024 bytes. Surrounding whitespace, including tabs/newlines,
is removed before control rejection. Emoji/ZWJ, duplicate names and markup-like
text are allowed; the UI must render names as plain text. Names never authorize.

Reject frames over 64 KiB before parsing; non-signaling commands also have a
16 KiB raw-frame limit. SDP is nonempty, at most 60 KiB, without NUL. Candidate
strings are at most 4096 bytes; empty means end-of-candidates. sdpMid is null
or 1–64 bytes; sdpMLineIndex is null or 0–31; usernameFragment is absent, null
or 1–256 bytes. All candidate text fields reject NUL. Schema validation does not establish valid SDP/ICE semantics.
Errors are `too_large`, `invalid_json`, `invalid_envelope`, `invalid_payload`;
never echo submitted secrets or SDP in errors/logs. Duplicate JSON keys follow
the parsers' last-value behavior; this boundary does not claim to reject them.

## Server output (implemented validation)

Server event validation is a separate entry point; it never permits sender identity
in a client command. All events require exact `v:2`, `type`, `payload` keys. Room
scope adds `roomId`; directory scope forbids it. Only state snapshot/delta events
carry an envelope revision. Names arriving from the server must already be
canonical (NFC, trimmed and validated); the client rejects rather than repairs them.

| Type | Additional envelope keys | Exact payload |
|---|---|---|
| state.snapshot (room) | revision | selfPeerId, policy, status, members |
| state.snapshot (directory) | revision | rooms |
| state.delta (room) | revision | One room change below |
| state.delta (directory) | revision | op: upsert + room, or op: remove + roomId |
| command.result | requestId | status: ok; or status: conflict + currentRevision; or status: error + code |
| room.closed | none | reason |
| signal.offer/answer/candidate/restart_request | connectionId, fromPeerId, toPeerId | Same payload as matching client command |

Nested objects have exact keys:

- Policy: `name`, `visibility` (public/unlisted), `viewerLimit` (1–63),
  `passwordProtected` (boolean).
- Member: `peerId`, `nickname`, `role` (host/viewer), `status`
  (connected/reconnecting). A room snapshot has 1–64 unique members, exactly one
  host and a selfPeerId present in the roster. Room status is open/reconnecting;
  it must agree with the host's connected/reconnecting status. Occupancy may exceed
  a lowered viewer limit without evicting existing members.
- Directory room summary: `roomId`, `name`, `viewerCount` (0–63), `viewerLimit`
  (1–63), `passwordProtected`, `status` (open/full/reconnecting), `summaryVersion`,
  `leaseExpiresAt` (Unix epoch milliseconds). Both version and expiry are safe
  nonnegative integers. Unless reconnecting, full means count >= limit and open
  means count < limit. A snapshot has at most 500 unique rooms.

Room deltas each carry one atomic operation:

- `{op: "policy", policy}` replaces the complete policy.
- `{op: "member.upsert", member}` adds/replaces one member, preserving existing role.
- `{op: "member.remove", peerId}` removes a viewer other than the receiver itself.
- `{op: "host.status", status}` changes room status and host member status together.

Reattaching an existing member first broadcasts reconnecting, then connected
(or host status open), in consecutive revisions. This transition is required
even if the old socket's close callback has not arrived. Clients must retire the
old media peer before recreating it under the same room identity; an ICE restart
alone cannot restore its closed control and telemetry channels. Old socket
generations are excluded before either transition is published.

A host departure closes subscriptions; it never elects another host. Send
`room.closed` to the departing/kicked viewer rather than removing its own identity
from its roster. Closed reasons are host_left, host_expired, kicked, server_shutdown.
Result error codes are forbidden, not_found, invalid_state, rate_limited,
invalid_command. Results and signals never consume state revisions. Signals must
have different sender and target IDs; authenticated target/role/generation checks
still belong to the dispatcher.

Directory snapshots permit 256 KiB; other metadata events permit 16 KiB; signals
permit 64 KiB. Enforce serialized output bounds before publication/admission, not
only when decoding. Use 128-bit random base64url room/peer IDs (22 characters) for
server-generated identities so maximum rosters fit the metadata budget. The wire
identifier ceiling remains 128 characters for compatibility with request and
connection IDs. Do not broadcast credentials, addresses or rosters in summaries.

## Native state application (implemented pure cache)

`StateSubscription` binds to one subscription generation and, for rooms, expected
room/self identity. It rejects old callbacks before parsing. A validated snapshot
replaces state only after ordering and identity checks. Each delta is applied to
an isolated copy; the resulting snapshot must pass all schema, roster and size
invariants before both payload and revision commit. Consumers receive a Qt value
copy, not a mutable reference to accepted state.

Missing removals, role changes, invalid host/self removal, capacity overflow and
non-increasing summary versions produce one resync and preserve the last accepted
state. Later deltas are suppressed until a valid snapshot arrives. Host status is
updated atomically with room status. Close/stop clears state and invalidates old
callbacks. A malformed current event returns Invalid without changing state; the
future transport must close/recover that socket instead of repeatedly processing
bad events. Signals/results return Ignore from this state-only cache and must be
routed separately after target/connection-generation validation.

## Admission

Native `RoomAdmission` executes one request at a time on networking and returns
a typed future. The contract for the new service is:

- Create: `POST /v2/rooms`, exact body `{v:2,nickname,password,policy}`;
  policy has `name`, `visibility`, `viewerLimit`.
- Join: `POST /v2/rooms/:id/join`, exact body `{v:2,nickname,password}`.
- Names use the same canonicalization as socket commands. Password is an exact
  unnormalized UTF-8 string, empty for no password, maximum 128 bytes, without
  ASCII control characters/DEL or invalid Unicode. This preserves the existing
  native byte ceiling; the v2 service must use the same UTF-8 bound.
- Success is HTTP 201 for create or 200 for join, JSON with exact keys
  `{v:2,roomId,peerId,role,token}`. Role is host for create/viewer for join.
  Token is canonical unpadded base64url of 32 cryptographically random bytes
  (43 characters). The client validates shape, not entropy. Join binds roomId.
- Defined rejections have exact `{v:2,error}`: 400 invalid_request, 403 forbidden,
  404 not_found, 409 full/closed, 429 rate_limited. Do not echo secrets.
- Responses require application/json, are capped at 16 KiB, and expire after
  10 seconds. Redirects are never followed. Cookie load/save, authentication
  reuse and HTTP caching are disabled. Remote origins require HTTPS.
- Invalid/ambiguous responses, unknown failures, 5xx and timeouts are Unconfirmed.
  Cancellation is also marked outcomeUnconfirmed. Neither is automatically
  retried by application code; aborting does not undo a server transaction.
- Success produces a RoomSocket config on the same origin with HTTPS→WSS,
  bound room/peer/token and expectedRole. Socket snapshots cannot silently change
  that role. Callers must discard stale admission results and attach promptly.

See [testing](testing.md) for native HTTP and local Worker checks. The default
UI and CLI use this admission flow with the v2 Worker.

POST create/join returns server-generated peer ID and 256-bit membership token
over HTTPS. Store only the token hash server-side, retain the token only in client
memory and use authorization headers for socket attachment. Provisional membership
expires after 30 seconds if unattached; publish only after host attachment. Never
automatically retry ambiguous create/join requests. Validate membership, role,
current socket generation, target and connection generation before every action.
Deduplicate mutation request IDs in a bounded cache per active socket. Expected
revision conflicts fail rather than overwriting newer state. Apply per-socket
command limits and at most 64 candidates per generation, plus bounded candidate
queues; byte validators alone do not prevent floods.

## Subscription ordering (implemented pure policy)

The Worker signaling dispatcher now treats connectionId as an offer/answer/ICE
generation: the host must choose a fresh ID for each offer, including ICE restart.
The underlying PeerConnection can remain the same. Both peers send candidates only
after their local description message has been sent (offer for host, answer for
viewer). Socket replacement invalidates the prior generation; the next exchange
requires a fresh host offer. The native media adapter must supply this mapping.

Only host-to-viewer offers, viewer-to-host answers/restart requests, and candidates
between that pair are relayed. Unknown/offline targets, stale IDs, duplicate answers,
wrong roles and more than 64 candidates per sender/generation close the sender's
socket. A rolling minute permits four offers per viewer (initial plus three recovery
attempts). Each viewer membership retains at most 1024 used-ID digests; exhausting
this hard bound requires leave/readmission. IDs are never evicted to permit reuse.
Signaling records contain counters/identity/digests, never SDP or candidate contents.
The server does not parse SDP or establish ICE validity; the media layer must do so.

Metadata retains its 120-message/minute socket budget. Signaling has independent
fixed-minute count/byte budgets: host 4096 messages/16 MiB, viewer 256 messages/1 MiB.
These are development defaults requiring load/cost validation. Delivery is direct,
without retries or room revision changes; a WebSocket send is not acknowledgement
that the remote media layer applied the description. Runtime outbound buffering
and admission fanout still need production queue-pressure validation.

Use independent `RevisionTracker` instances for room and directory. Every start
or stop advances the local callback generation; start clears state while awaiting
the server's authoritative snapshot. Reject old generations even if their revision
is newer. Apply only consecutive deltas. Ignore old/duplicate deltas. A gap (or
delta before snapshot) emits one resync decision, then suppresses deltas until
an authoritative snapshot arrives. Reject a snapshot below the accepted revision
within the same generation; an equal snapshot clears a pending gap. A reconnect
may accept any authoritative snapshot revision in its new generation.

The transport must serialize send and tracking decisions and reconnect if a resync
cannot be sent or the connection times out. Do not retry resync on every delta.
No tracker operation performs I/O. Close the directory subscription when hidden;
explicit refresh may GET a snapshot, but there is no periodic HTTP fallback.

## Low-request service design

The native transport's exact auto-response pair is `v2:ping` / `v2:pong`.
Configure room and directory objects with this pair. Pings occur at 29–31 seconds;
handshake/snapshot/resync deadlines are 10 seconds. Outgoing Qt buffered bytes are
capped at 256 KiB; pressure causes reconnect. These are implementation defaults,
not service-cost or latency claims.

Use hibernating sockets with fixed automatic ping/pong responses (30-second ping,
10-second timeout), 1/2/4/8/16/30-second reconnect backoff with jitter, and a room
alarm every 30 seconds checking 90-second membership expiry. Old socket closure
must not remove a replacement. Unexpected host disconnect blocks new joins while
reconnecting; expiry closes the room without host election.

Directory summaries contain room ID/name, occupancy/limit, password-required flag,
joinability/status, summary version and lease expiry. Never include member rosters,
tokens, SDP or addresses. Publish only public rooms; renew a 180-second lease every
60 seconds without broadcasting lease-only changes. Listing reads the directory
only, with zero per-room verification. Persist pending summary/removal versions
transactionally in the room and retry cross-object failure from alarms. Keep
closure tombstone work until removal succeeds; lease expiry is the last fallback.
Admission/reservation failure must fail closed. Measure actual free-tier usage in
the deployed runtime before claiming the plan's request/storage headroom.
