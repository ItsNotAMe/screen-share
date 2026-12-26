# ScreenShare usage

The modular room backend is the default. Open `ScreenShareUi.exe` to create or
join a room. No backend switch is needed. The default service is the isolated v2
Worker with a ten-room cap; `--signal-server HTTPS_ORIGIN` selects another
compatible deployment.

Normal desktop launches remember the window's size, position and maximized state.
Fullscreen viewing and minimization are temporary. Off-screen saved placement is
adjusted for the available display using [Qt's geometry restoration](https://doc.qt.io/qt-6.10/restoring-geometry.html).
Invalid layout settings fall back to the normal startup layout.

When the host ends a classic room, viewers return Home with a brief explanation. A room
that expires after the host disconnects or closes with the service has its own
notice. Leaving a room yourself stays quiet.

Join errors explain whether a room is full, closed or missing, or requests were
rate limited. Your invite stays in the form so you can correct it or retry.
An unconfirmed outcome asks you to wait before trying again. Room creation
distinguishes a full service from a room's viewer limit.
Session windows retain these specific failure explanations through status
refreshes. If an active room loses its service connection or its audio/video
fails, the message explains the failure and how the host or viewer can retry.

While joining, the form shows progress and offers **Cancel** in place of Paste.
Cancel preserves the invite so you can edit it or try again. Choosing Home also
cancels the pending attempt and waits for cleanup before returning. The invite
and other room actions stay locked until that attempt finishes.

Create checks the room name and password before starting a session, keeps invalid
input for editing and focuses the field that needs attention. Room names allow
1–64 Unicode characters after normalization and trimming. Long passwords may
need fewer non-English letters or symbols to fit the service limit. The Join
password dialog explains invalid input in place without restarting the attempt.

Home and Join show each room's viewer count and limit (for example, **2 / 4**).
Full rooms show **Full**; a reconnecting host or unavailable directory shows
**Wait…**. Hover over the disabled action for the reason. The action returns to
**Join** automatically when the room list confirms that joining is available.

## App settings

Open **Settings** in the title bar. Selecting the profile icon opens **General**
with the name selected for editing. **Audio** includes voice chat visibility,
the microphone, voice and stream outputs, and playback defaults. Changes
save automatically on this PC.

**Install updates automatically on exit** is on by default in **General**.
ScreenShare downloads updates outside rooms and checks the signed manifest
and package before installing. Closing the app leaves it closed. If the app
was interrupted after an update was prepared, the next launch can finish it.
Windows may ask for administrator approval for installed copies.
Turn off automatic updates to use only the update icon beside Profile.
In a room, clicking the icon schedules an update for when you choose Leave.
Click again to cancel that schedule.

**Sharing** sets the preset, resolution, frame rate, bitrate limit and initial
audio checkbox for the next screen you share in a shared room. You can override
audio in the source picker. To adjust a running stream, use the bottom room gear.

### Global shortcuts

Open **Settings → Shortcuts** and select **Set shortcut**. Press Ctrl or Alt
with a letter or digit, or a function key from F1 to F11. Shift can be added.
Esc cancels. Use × to remove a binding. Duplicate, reserved or unavailable
combinations leave the old assignment intact.

All five shortcuts start unassigned. They work while you are in a shared room,
including when another application is active. They are suspended while recording
a new binding. Room commands are ignored while a viewer has keyboard control of
your share. The existing emergency revoke and player unlock shortcuts stay separate.

- **Toggle microphone** mutes or unmutes after you join voice. The room's
  push-to-talk mode prevents toggling the mic open.
- **Push to talk** temporarily opens a muted voice mic while the keys are held.
  It works with either mic mode and leaves an already-open mic alone.
- **Mute stream audio** toggles the stream you hear, including in PiP.
- **Picture-in-picture** moves the selected stream into or out of the player.
- **Share or stop sharing** opens the source picker or stops your current share.
  You always confirm what to share.

## Command line

The CLI creates and joins single-host v2 rooms. Use the Windows UI to choose a
stream in a shared room.

```powershell
ScreenShare --create-room --name "My room" --nickname Host --display 0
ScreenShare --join-room ROOM_ID --nickname Viewer
ScreenShare --join-room screenshare://room/v2/ROOM_ID --decoder software
ScreenShare --create-room --private --password-file room-password.txt
ScreenShare --help
```

Create/join are mutually exclusive. Hosts choose display or window capture,
audio source, preset, resolution, FPS and bitrate. Viewers choose decoder,
playback device, mute/volume and preview. `--seconds N` bounds a CLI session;
Ctrl+C requests orderly shutdown. Configuration-file automation remains available
as `ScreenShare --room-v2 CONFIG.json`.

The source picker in Create room and Change source can search display/window
titles. Search is case insensitive and stays in place when changing tabs or
refreshing. Clear search restores the available sources. With no matches, sharing
is disabled; Enter from search moves to the matching cards without sharing.
The picker uses three columns at normal widths and two at compact widths so
more choices fit while previews and titles remain readable.

If capture fails or its recovery cannot complete, the room and audio connections
stay open. The host sees **Capture unavailable** and can use **Change source** to
resume sharing. Viewers see that the host needs to choose a source. Held input
is released, and new control grants wait until capture resumes. Grant controls
again after choosing the replacement; everyone keeps the same room connection.

See [CLI configuration and options](cli.md) for complete schemas and ranges.
Shared source audio is the default: window sharing captures the selected app's
audio and its child processes; display sharing captures system audio. It follows
source changes and mute/unmute. Windows isolates app processes rather than
individual windows, so other windows or tabs in the same app may be audible.
For apps that render sound in helpers (including Miyomu's WebView2 player),
shared source audio follows the app's render sessions and targets their smallest
common process subtree. It refreshes as playback starts or helpers restart and
does not include sessions belonging to another app.
Shared-source capture retries temporary startup/read failures automatically,
with delays capped at five seconds. Video continues during recovery. An
unavailable app stays silent; recovery never substitutes unrelated system audio.
Changing the selected source bypasses the previous source's retry delay, and
muting or stopping ends recovery for the old source.
App audio needs Windows build 20348 or later (including Windows 11). If capture
fails, video continues with silence. Choose System audio to share all apps instead.

Host system audio and microphone capture follow Windows' default device when
no specific device is selected. Changing the default speakers or microphone
reroutes capture during the room without rejoining or changing the audio
selection. A specific device stays selected, and app capture stays with its
selected process. System audio and Microphone automatically retry activation or
capture failures with a delay capped at five seconds. A specific device remains
pinned: capture resumes when that device becomes available, without selecting a
different microphone or speakers. Video continues with silence during recovery.
Retry starts another attempt immediately; muting or changing the audio source
cancels recovery of the old source. Explicit app-process capture retains its
manual retry action; shared-source mode uses its validated app/window recovery.

Hosts can mute audio or choose a different audio source while a room is empty.
Mute audio applies to current and future viewers; Share audio restores the last
source. While muted, the host summary shows Audio muted. An idle source selection
is saved without opening an audio device. Capture starts with that selection when
a viewer connects; an unavailable source stays silent and reports the failure.

With current clients at both ends, viewers see an explanation when the host
pauses video, minimizes the shared window, loses the source or recovers capture.
The old picture clears during these states. A resuming message remains until a
new frame is presented. Audio and room controls remain available.
Held keys and buttons are released, and remote input pauses until fresh video
arrives. Host permissions are kept. Click the video again to recapture Game mouse.
The Controls hint explains when remote control is waiting for video or paused
after a focus/mode change. Click the video to resume a focus/mode pause; the
video-wait hint clears after fresh video arrives. Shortcut reminders stay visible.

The desktop viewer also pauses remote control after two seconds without a fresh
presented frame, even while the room remains connected. Held mouse buttons and
keys are released, the controller sends neutral input, and the video area shows
**Video interrupted**. Mouse/keyboard/controller permissions remain granted.
Fresh presentation restores availability without rejoining; Game mouse needs a
new click to capture again. Audio and room controls can continue during the gap.
Queued/decoded frames and redraws of an old picture do not count as fresh video.

Viewer playback follows Windows' default output when **Default** is selected,
including switching to a new default headset or speakers during a room. If the
output is temporarily unavailable, playback retries automatically while video
and the room continue. Volume and mute are preserved. An explicitly selected
device stays selected and is retried without substituting another output. You
can still choose a different device or use **Retry playback** immediately.

Shared audio negotiates stereo between current versions. At 100% viewer volume,
the app applies no playback attenuation. System capture from 5.1/7.1 outputs
preserves front-channel levels, mixes center/surround at -3 dB and omits LFE.
Only mixes that would clip are reduced to fit PCM16. Windows mixer levels and
output-device settings still affect the loudness heard by the viewer.

Passwords use a UTF-8 file rather than command-line text. Links carry a room ID,
not credentials or an arbitrary server address.

## Controls and diagnostics

### Shared rooms

On a service with shared rooms enabled, **Create room** opens the room with
capture off. Select **Share screen** at the left of the bottom toolbar to
share a display or window. An idle viewer automatically watches the only
available remote share. With several screens, select someone’s tile to watch.
Select the checked tile to stop. The room respects that choice while those
same streams remain available. When the tiles no longer fit, a single screen picker takes
their place. **Copy invite link** is on the right.

While sharing, select **Your screen** to edit the source or audio. The square
button beside it stops sharing. Select the **You** tile to view your own screen.
Choose another window or display and select **Save changes** to
replace your outgoing source while everyone stays connected. Cancelling keeps
your source and its input permissions. Switching requires fresh input grants.
You can keep watching someone else throughout. The bottom settings gear shows
**Playback** for the screen you watch and **Sharing** for your outgoing video
and audio. The room host also sees **Room** for the name, public listing, and
people limit, even before anyone starts sharing. A single available section
opens directly. The top-bar **Settings** still opens app-wide preferences.
Use the chevron beside the online count to show or hide the member list. **Live**
under a name means that person is sharing a screen. The list stays open or
closed as you resize the window or switch streams.

In **Playback**, choose a **Quality limit** for the video you receive.
**Auto** follows the sharer's settings. Choose **2160p (4K)**, **1440p**,
**1080p**, **720p** or **480p** to limit both resolution and video bitrate
for your stream. Other viewers keep their own limits. The sharer's individual
bitrate cap and shared upload budget still apply.

| Quality limit | Video ceiling at 60 FPS | Video ceiling at 30 FPS |
| --- | ---: | ---: |
| 2160p (4K) | 40 Mbps | 30 Mbps |
| 1440p | 16 Mbps | 12 Mbps |
| 1080p | 9 Mbps | 6.75 Mbps |
| 720p | 4 Mbps | 3 Mbps |
| 480p | 2 Mbps | 1.5 Mbps |

In Gaming mode with automatic bitrate, a struggling stream can temporarily
drop to 720p when it falls behind and sends more video than its connection
can sustain. A lower viewer limit still applies. The app restores the chosen
quality once bandwidth recovers. The selection in Playback stays the same.
Quality mode and manual bitrate keep their existing behavior.

These ceilings apply to the video encoder. Audio and network overhead add
traffic, and short bursts can exceed the ceiling. The list updates with
the sharer's resolution.
If your choice becomes unavailable, Auto takes over until that choice returns
or you pick another limit. Your preference follows you between screens in the
same room. Temporary network slowdowns can reduce video quality without changing
the list. Older sharers and shares below 480p leave only Auto available.

Each tile shows a still of the shared window or display, including shares you
haven’t watched. Switching the shared source replaces its still. When you join
or reconnect, the sharing app captures a fresh preview for you. This protection
depends on the sharer’s version. A sharer running v1.1.0 can send a preview
captured before you joined.

The room service relays the image without storing it. Receiving a preview does
not start playback or add you to the viewer count. A monitor icon appears until
an image is available. Older publishers may only show a preview after you watch them.

Turn on **Settings → Audio → Room notification sounds** for Windows sounds
when someone joins or leaves the room, starts watching your share or requests
control. Sounds are off by default and work independently of voice chat.
Joining and immediately watching produces one alert.

The eye on each stream shows how many room members are watching. Select
the eye count on **Your screen** to see their names, including while you watch
someone else. Previewing your own screen never adds you to its audience.
Room members see totals. Only the sharer receives the viewer list for that stream.

### Optional voice chat

On a shared room service with voice support, **Join voice** in the room
header shows how many people are in voice. Joining the room never joins
voice. Choose **Join voice** to listen, even if nobody is sharing a screen.
You always start muted. Click **Muted** to use your selected microphone,
then **Mic on** to mute and close it. A ring highlights each person
speaking, including you.

In **Settings → Audio**, **Voice output** follows the Windows default
communications device. **Stream output** follows the regular playback device.
Choose either output independently, even during a call. Changing your
microphone mutes you until you unmute again.

Use headphones and choose **Test mic** to hear yourself live through your
voice output. The test uses the same processing and Opus codec as a call.
Nothing is saved or sent to the room. Change **Noise suppression** as you
speak to compare **Off**, **Low** (the default), **Moderate**, **High** and
**Very high**. The selection is saved and applies immediately in calls.
Echo cancellation stays on even with noise suppression off.

During the test you and the other people in voice are muted for each other.
**Stop** or leave Audio settings to restore the previous voice levels and
mic state. Push to talk requires a fresh press. Changing the microphone or
losing a test device ends the test and leaves you muted. If you're sharing a
separate microphone or system output, switch to shared source audio or turn
shared audio off first.

Open **Voice** to adjust each person's volume from 0% to 200% without changing
stream volume. Start at 100%, raise a quiet voice above 100%, or set it to 0%
to mute that person for yourself. For push to talk, check **Push to talk**,
then hold the mic button or hold Space while that button has focus. Releasing
the button or moving focus away mutes you. This shortcut is local to the
button so it doesn't intercept keys in a shared game.

The red phone leaves voice without interrupting your stream, controls or
room membership. A room connection loss also leaves voice. Rejoin explicitly
when the room reconnects. To hide it altogether, turn off **Show voice chat
in rooms** under the top **Settings → Audio**. This leaves any current
voice chat and saves the preference on this PC.

Use **Shared source audio** or **No shared audio** while talking. This keeps
the voice conversation out of the stream. A microphone selected separately
as a stream source sends to screen viewers independently of voice chat.
Headphones are recommended, especially when listening to game audio.

Up to eight people can join voice at once. Voice uses direct WebRTC
connections and the existing room socket for setup. No TURN relay is used.
If a network blocks a direct connection, you can still use the room.

### Picture-in-picture

While watching someone else's screen in a shared room, click the small inset
rectangle beside **Fullscreen**. The room minimizes and the same video stays
on top. Your own share continues. Remote input pauses while the player floats.

Drag the video to move it or drag an edge or corner to resize it. ScreenShare
remembers the floating size and position on this PC. Move the pointer over
the video to show the volume controls. Double-click or press **Ctrl+Alt+Shift+F**
to toggle fullscreen. **Esc** leaves fullscreen and returns to the floating player.

The pointer button enables **Click-through** so clicks reach the app beneath
the player. Press **Ctrl+Alt+Shift+P** to unlock it, or restore ScreenShare
from the taskbar. Click-through starts off every time.

Choose **Back to room** to keep watching in the room. **×** stops watching
that stream and keeps you in the room.

### Shared room controls

While watching, click the [input controls chevron](design/08-shared-room-inputs.png) attached to the selected screen tile (or
beside the screen picker in a narrow window). Choose **Mouse**, **Keyboard**,
or **Controller** to request access. Select a pending input to cancel the
request or an active input to release it. You can turn on **Game mouse** at
any time. The cursor only locks after the sharer grants mouse access and you
click the video. Press **Shift+F1** to unlock the cursor and keep your controls.
Click the video once to lock it again. The controls menu also lists
**Ctrl+Alt+Shift+Q** to release all controls and **Ctrl+Alt+Shift+F** for fullscreen.
The volume slider stays in the room toolbar.

When someone requests control, the sharer can **Allow** or **Deny** it while
watching another screen. To give or revoke control directly, click the eye
beside **Your screen**, [choose the viewer by name](design/09-shared-room-viewer-access.png), then choose the input.
Click outside the menu or press **Escape** to close it.

If room members share a nickname, match the short tag beside the name in
the request or viewer list with the tag in **People** before giving control.
The tag identifies that room membership only.

[See two people sharing](design/05-shared-room.png), [view the same room as
its host](design/06-shared-room-host.png), or [see the host’s settings drawer](design/07-shared-room-settings.png).

The **Host** badge identifies who manages the room. Only that person sees
the member menu with **Remove from room…**, which asks for confirmation.
The creator initially holds this role. When the host leaves, the earliest admitted
member still connected takes over. If everyone else is offline, the next person
to connect takes over. A temporary disconnect reserves the host's place for
90 seconds. Other participants can keep sharing and using their existing controls
during this time and through a handoff. When the last member leaves, the room
closes. Switching streams releases the old stream's input permissions. The new
publisher decides whether to grant access to their own PC.

Shared-source display audio on Windows build 20348 and later captures audio
from other apps and excludes ScreenShare playback so reciprocal streams do
not echo into each other. Window sharing retains its app-only audio. Explicit
system-device capture includes all audio on that device. On older Windows
builds, choose System audio for a display. When sharing and watching together
in that mode, route incoming playback to a separate output to avoid sharing it.

Shared invites use `screenshare://room/v3/sr_…`. Older services continue to
offer **Create & start sharing** for single-host rooms. Current Windows clients
can also join a classic invite or discover an existing public classic room.

### Single-host room controls

The host can grant mouse, keyboard and controller permissions independently,
with or without a viewer request. Room admission does not grant input. The host
can revoke each permission; the panic shortcut is Ctrl+Alt+Shift+F12. In the UI,
viewers click an input indicator to request it, click a pending indicator to
cancel that request, or click a granted indicator to release just that control.
Other permissions and requests remain in place. Ctrl+Alt+Shift+Q releases all
controls. Individual release needs a host that supports it; with an older host,
the viewer explains when the host needs updating instead of releasing unrelated
controls. Releasing the last control and the release-all shortcut remain compatible.
Focus loss releases held input and pauses forwarding without cancelling grants.
Temporary input gaps neutralize held controls while keeping the host's grants;
fresh updates resume control automatically. Disconnect and source changes still
cancel grants. Keyboard
control works for display and window sharing. When a shared window loses focus,
keyboard, mouse and controller input pause. Held input is released. Viewers keep
their permissions when focus returns. See [controller support](controller-support.md).

Hosts can choose the **Remove viewer** icon (a person with a minus) beside the
mouse, keyboard and controller icons on a viewer's row, then confirm the name to
disconnect that viewer's video, audio and remote control. Other viewers stay
connected. Cancel keeps the viewer in the room. The removed viewer returns to
Join with an explanation. Removal ends the current membership; it is not a ban,
and the person can join again with the room link and any required password.

For 3D games, update both computers, share the game window, and grant Mouse and
Keyboard. Granting permission leaves the host's current window focused; the host
then selects the game when ready to play. On the viewer, turn on the **Game mouse** toggle and
click the video. The first click captures the mouse without clicking in the game.
Movement uses raw relative counts, with the hidden viewer cursor locked at the video centre, so camera
turning continues at screen edges. Clicks and wheel input do not reposition the
host cursor. Press **Shift+F1** to use your cursor locally. Any held mouse
buttons are released, and your keyboard and controller permissions stay active.
Click the video to lock the cursor again. Disable Game mouse for ordinary desktop pointing.

With keyboard control active over the video, Escape and Tab reach the game.
The first time you press Escape during each fullscreen session, a brief hint
also shows how to leave fullscreen. **Ctrl+Alt+Shift+F** toggles viewer fullscreen.
**Ctrl+Alt+Shift+Q** releases viewer control and unlocks the mouse. Focus loss,
permission removal, source changes and closing the viewer also unlock it and
release held input. After a focus change, click the video to capture again.
The host's global panic shortcut remains Ctrl+Alt+Shift+F12. In Game mouse mode,
local and remote mouse input can both reach the game; the desktop mouse cooldown
is bypassed because a game's cursor recentering can trigger it.
The Controls panel always shows the shortcuts. Entering fullscreen or capturing
the game mouse also shows a brief reminder over the video without stealing focus.

Game mouse can use a verified window identity even when capture pixels differ
from desktop window bounds; absolute pointing still needs exact bounds. Input
uses Windows SendInput. A game running at a higher integrity level can reject it,
and games that require hardware input may need controller support or a different
input backend. Native regressions do not establish Stellar Blade compatibility.

Use Save diagnostic report in the room page. The CLI supports `--report PATH`.
Reports exclude room passwords and membership credentials. Generated tests are
silent and require no mouse/keyboard operation; see
[testing](testing.md).

## Upgrading

Both endpoints must use the modular client and a v2 room. Existing v1 rooms,
keys, NAT invites and direct `--share`/`--watch` commands are not migrated or
silently translated. Create a new room after updating both endpoints.
The v1 Worker is not changed by installing this client.

The current backend is accepted for personal use; remaining hardware/network
qualification is documented in [known limitations](known-limitations.md).
