# Measured backend comparison

These are local measurements, not universal performance or
Internet-latency guarantees. Backend comparisons controlled hardware/software,
viewer counts and run order. Retain the modular backend; outstanding qualification is listed
in [known limitations](known-limitations.md).

## 4K SDR startup with two viewers

Three fresh loopback sessions per build, each with a 2160p and a 1080p SDR
viewer receiving the same synthetic moving pattern at 60 FPS. Timing started
after both decoders produced ten frames. The baseline used one-second counts
grouped into five-second windows. `MixedHdrTests --sdr` measures elapsed time
for each five-second window directly.

| 4K decoder output | First 5 s, individual runs (FPS) | Final 5 s of 30 s (FPS) |
| --- | --- | --- |
| Before (`2237a0f`) | 52.6, 23.0, 56.0 | 60.0, 60.2, 60.2 |
| Early bandwidth probing | 59.8, 60.0, 59.2 | 60.0, 60.0, 60.1 |

In the slowest baseline run the 4K sender kept receiving 60 frames per
second with no source drops, but WebRTC initially allocated as little as
30 kbps to video. New host connections now apply the configured starting
estimate within the viewer's upload allowance and can probe using padding
while the encoder starts. Later changes only adjust the ceiling.

In the separate [mixed-resolution player test](#mixed-resolutions-from-one-4k-share)
the 4K viewer received 59.84, 59.74 and 59.88 FPS before and 59.93, 59.51
and 59.93 FPS after, with one, two and four viewers respectively. This
measures steady delivery to the application on a private desktop. Physical
display timing and Internet connections were outside this comparison.

## Viewer AV1 HDR10 decoding

Release build, Ryzen 7 9800X3D (16 logical processors), RTX 5070 Ti.
`HdrAv1Tests --compare` replays the same encoded moving stripe clip for both
decoders. Each entry is the median of three runs alternating their order.
CPU is the share of total machine capacity consumed by the decoder test
process. The 60 FPS runs are paced. Uncapped rates measure decoder capacity
on this synthetic clip, excluding rendering, network delivery and encoding.

| Video | Decoder | CPU at 60 FPS | Decoded FPS | Mean decode time per frame | Uncapped FPS |
| --- | --- | ---: | ---: | ---: | ---: |
| 1080p | dav1d | 2.44% | 59.97 | 5.45 ms | 188 |
| 1080p | NVDEC | 0.17% | 59.97 | 1.00 ms | 1140 |
| 2160p | dav1d | 4.12% | 59.94 | 6.33 ms | 135 |
| 2160p | NVDEC | 0.19% | 59.89 | 2.34 ms | 493 |

Uncapped 4K throughput varied from 77 to 178 FPS on dav1d and 493 to
498 FPS on NVDEC. The practical benefit was lower CPU use at the same
playback rate. A separate two-viewer loopback run exercised live 4K HDR
and 1080p SDR with resolution, source and decoder changes.

## Viewer quality limits during a one-way share

The earlier implementation (measured at `ef93bc0`) resized the video but
left the sender's original bitrate allowance in place. A smaller image
could consume more upload than the original. Each explicit viewer limit
now also caps that viewer's video sender and the corresponding WebRTC
connection. **Auto** retains the sharer's allowance. See the
[video ceilings](usage.md#shared-rooms).

The two upload columns show measured WebRTC traffic in Mbps. CPU and FPS
show the old and new means for the same viewer choice. The first row of
each scene uses the full-resolution manual choice.

| Source at 60 FPS | Viewer limit | Before | After | Upload saved | Sender CPU | Encoded FPS |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| 1080p | 1080p | 5.10 | 5.06 | 0.6% | 0.61% → 0.57% | 59.5 → 60.0 |
| 1080p | 720p | 11.83 | 3.91 | 67.0% | 0.73% → 0.63% | 60.0 → 59.9 |
| 1080p | 480p | 11.80 | 2.04 | 82.7% | 0.77% → 0.65% | 59.7 → 60.0 |
| 1080p textured | 1080p | 7.29 | 6.86 | 5.9% | 0.85% → 0.58% | 59.1 → 59.8 |
| 1080p textured | 720p | 10.16 | 3.48 | 65.8% | 0.69% → 0.64% | 59.7 → 59.9 |
| 1080p textured | 480p | 11.44 | 1.98 | 82.7% | 0.69% → 0.52% | 60.0 → 59.9 |
| 2160p | 2160p | 18.68 | 18.48 | 1.1% | 0.88% → 0.66% | 59.8 → 59.9 |
| 2160p | 1440p | 37.46 | 14.96 | 60.1% | 1.03% → 0.76% | 60.0 → 60.0 |
| 2160p | 1080p | 18.94 | 7.86 | 58.5% | 0.85% → 0.68% | 59.7 → 59.7 |
| 2160p | 720p | 34.59 | 3.22 | 90.7% | 1.11% → 0.54% | 60.0 → 53.3 |
| 2160p | 480p | 38.46 | 1.75 | 95.5% | 1.03% → 0.67% | 60.0 → 57.5 |

In the ascending 4K run, encoding dipped to 54.93 FPS at 480p and
46.52 FPS at 720p (2.68 Mbps). Those samples remain in the averages and
can overstate savings at 60 FPS. The descending 720p sample reached
60.03 FPS at 3.77 Mbps. An extra ascending run, outside the averages,
reached 59.96 FPS at 480p (1.86 Mbps) and 60.07 FPS at 720p (3.76 Mbps).
The original run lacked per-frame timing. See the follow-up below.

The largest reductions came from capping low-resolution viewers of a 4K
share. Small changes in CPU, frame rate or full-resolution upload can
reflect run-to-run variation. For example, the two original full-resolution
4K runs measured 0.74% and 1.02% CPU. This test verifies delivered dimensions
and the applied ceiling. It does not evaluate visual quality.

Each row averages two runs per version, one descending through the viewer
limits and one ascending. Each sample starts after the sender and receiver report the
expected size, a 2.5-second settling period and a fresh stats report. It
covers eight subsequent WebRTC stats intervals of about one second each.
Upload measures the sender's transport byte counters, including shared
audio. IP and link overhead are excluded. The new benchmark also checks that
the assigned and applied video ceilings match the selected tier for every
interval. Each run used one viewer. The separate two-viewer test checks
that changing one viewer's limit leaves the other sender unchanged.

The publisher and viewer ran as separate Windows processes in a local room
on an unshown desktop. CPU includes publisher user and kernel time divided
by elapsed time and 16 logical processors on a Ryzen 7 9800X3D. The viewer
and local service share the PC but are excluded from that CPU measurement.
Hardware H.264 encoding ran on an RTX 5070 Ti without software fallback.
The source used preloaded Direct3D textures with a moving gradient over
a checkerboard. The textured variant adds fine moving detail. These are
synthetic workloads. Real desktop capture, physical audio devices and
internet conditions were outside the test.

To repeat, build `RoomUiTests` in Release, then run from the repository root
in a fresh PowerShell session. Use 1080, 1440 or 2160 for the source height.
Set `SCREENSHARE_BENCH_TEXTURE` to `1` before both runs for the textured scene.

```powershell
$env:SCREENSHARE_VISIBLE_TESTS = "0"
$env:QT_QPA_PLATFORM = "windows"
$env:SCREENSHARE_BENCH_HEIGHT = "1080"
node signaling-worker/tests/run-native-service.mjs build/release/RoomUiTests.exe build/quality-metrics media room-performance
$env:SCREENSHARE_REVERSE_LOAD = "1"
node signaling-worker/tests/run-native-service.mjs build/release/RoomUiTests.exe build/quality-metrics media room-performance
```

### 4K hardware encoder scheduling under load

With the same 4K source and the bitrate ceilings from `db6a1bd`, one of
five 480p → 720p trials fell to 52.17 FPS at 720p. One reporting interval
had 56 GPU-scaled frames but only 36 encoded frames. The maximum hardware
frame time reached 172 ms. Other trials stayed close to 60 FPS at 720p.

A controlled test pinned the hardware encoder worker and two competing
normal-priority threads to one logical processor. It disabled temporary
Windows priority boosts for that worker. At normal base priority, a single
1 ms wait for the next output check repeatedly took about 35 ms. Newer
frames replaced pending frames while the worker waited. No codec restarts
occurred in the timed baseline. Raising only the hardware worker by one
priority step prevented these stalls in the test. The app leaves processor
affinity and dynamic boosts alone and restores normal priority on software
fallback. This isolates one reproducible cause of lost frames. It cannot
identify every delay in the original run.

| 4K source | Normal priority, stressed | Updated worker, stressed | Updated worker, ordinary runs |
| --- | ---: | ---: | ---: |
| 480p | 24.45 FPS | 60.03–60.06 FPS | 60.00–60.04 FPS |
| 720p | 29.40 FPS | 60.05–60.09 FPS | 59.95–59.97 FPS |

The stressed comparison uses one instrumented baseline and three updated
runs. At 720p the longest hardware frame in the measured intervals fell
from 36.91 ms to 2.72 ms. In two ordinary five-tier runs, 1080p, 1440p
and 4K averaged 59.96–60.04, 60.01–60.04 and 59.65–59.93 FPS respectively.
The 720p viewer used 3.83–3.84 Mbps.
All figures measure hardware encoding on the synthetic workload above.

For the stress case, use the same private desktop command above with
`SCREENSHARE_BENCH_HEIGHT=2160`, `SCREENSHARE_REVERSE_LOAD=1` and
`SCREENSHARE_BENCH_ENCODER_CONTENTION=1`. This opt-in mode measures only
480p and 720p. Its process CPU time includes both competing threads.
Omit the contention flag for normal performance comparisons.

## Mixed resolutions from one 4K share

The mixed benchmark runs one publisher and four viewers in separate Windows
processes on the private desktop. Start it in a fresh PowerShell session
after building the Release `RoomUiTests` target.

```powershell
$env:SCREENSHARE_VISIBLE_TESTS = "0"
$env:QT_QPA_PLATFORM = "windows"
$env:SCREENSHARE_BENCH_HEIGHT = "2160"
$env:SCREENSHARE_BENCH_MIXED = "1"
node signaling-worker/tests/run-native-service.mjs build/release/RoomUiTests.exe build/mixed-quality media room-performance
```

The first viewer watches at 4K. A second joins at 1080p and two more join
at 1440p and 720p. The 4K viewer then selects 480p while the others keep
watching. Each stage checks sender and receiver dimensions and independent
video ceilings, settles for three seconds, then measures about eight seconds.
The result includes the publisher's CPU time, the sum of per-connection
WebRTC upload rates including shared audio, and each viewer's CPU time
and decoded and UI-delivered FPS. These are steady-state measurements.
They exclude negotiation and the transition itself.

Set `SCREENSHARE_BENCH_TEXTURE=1` for the detailed moving pattern. For a
separate scheduling stress test, set `SCREENSHARE_BENCH_CAPTURE_CONTENTION=1`.
This pins the capture worker and two normal-priority competitors to one
logical processor and disables temporary wake boosts on that worker. The
publisher CPU result then includes the artificial load. Leave both flags
unset for the regular pattern.

### Resolution changes and returning viewers

For a transition test, replace `SCREENSHARE_BENCH_MIXED=1` with
`SCREENSHARE_BENCH_CHURN=1` in the same 2160p setup. This runs nine stages.
One viewer stays at 4K while the other three switch resolutions, leave with
a pending change and rejoin from the same running clients. The host checks
each viewer by ID against the expected resolution and independent bitrate
ceiling, including after the room drops to one viewer and returns to four.
The last step checks that all viewers can leave while the share stays up.

Each viewer reports `readyMs` from the stage start in that client until
video at the requested size arrives. This includes rejoining when applicable.
Stage 1 includes a deliberate 120 ms interval between two selections.
The uninterrupted viewer also reports UI frame delivery rate and longest
gap including transitions. The test requires that viewer to stay at 2160p,
average over 45 FPS and have no gap of 500 ms or more. It also requires
hardware encoding to stay active without software fallback.

For continuity failures, compare `maxGapMs` with `timestampGapMs`, the
difference between the video timestamps on either side of the longest
completed delivery gap. An unfinished gap at the end of a stage may have no
second timestamp. `received` and `replaced` count frames in the viewer's
UI queue during the stage. `sessionMaxUiWaitMs` is cumulative for the
session. A large wall-clock gap between adjacent video timestamps with no
queue replacements warrants checking the media worker before blaming the UI.

In a Windows stress test the launcher, synthetic 4K publisher, four local
viewers and nine competing normal-priority threads shared six logical
processors (affinity mask 0xFC00 on the 16-processor test PC). The detailed
pattern was enabled. When three viewers requested 4K and left 60 ms later
(stage 6), one run stalled the remaining viewer for 705 ms. Its video
timestamps advanced by 17 ms. Tracing showed the host's shared WebRTC
worker waiting for encoder setup during peer shutdown.

Viewers now wait for an increase to stay selected for 150 ms before sending
it. The first choice on a connection and reductions are sent immediately.
Three repeats measured 77, 63 and 111 ms maximum gaps at stage 6. The
longest gap in any stage was 427 ms. These measurements include contention
between all five clients on one PC and vary with other system load. The
application does not change processor affinity.

The startup stress test uses four logical processors and four competing
threads (mask 0x5500 on this PC). All four clients start at the same time.
Each viewer reports `startupMs` relative to its own process launch, including
room entry (`joined`), the tenth decoded frame (`tenFrames`) and the first
matching frame after selection (`quality`). The 15-second stage deadline
also covers host confirmation. Failures include the milestones reached by
each client before the deadline.

Two startup problems appeared under this load. In one trace the hardware
encoder started at 60 FPS and reopened at 47 and 53 FPS before its first
real output. The two extra starts took about 1.5 seconds. The encoder now
applies bitrate changes immediately but ignores cadence estimates until its
first frame. In another trace two low bitrate targets triggered a temporary
720p limit even as the link recovered. With explicit zero loss and no
reported WebRTC quality limitation, Gaming waits for a third overloaded
sample before resizing. Loss, a bandwidth limit or missing feedback retain
the two-sample response.

Before the viewer startup changes, the four-processor run without extra competitors
reached all four sizes within 6.35 seconds of launch. With four competing
threads, one of three full runs passed (8.71 seconds to the last selected
size, 50.5 FPS at 4K). Two missed the startup deadline before all clients
received ten frames. In one, all four joined within 3.13 seconds but none
had reached ten frames when the publisher timed out. Background load varied
between runs. These are local resource stress results, not estimates for
five separate PCs. The original 15-second deadline remains in place.

### Viewer startup under CPU contention

The watch-only benchmark clients used to create an unused capture device
before joining. A trace measured 0.9–1.8 seconds per client in that step.
Only publishers now create it. The Windows app and the benchmark prepare
the viewer's first hardware decode device during negotiation. Software-only
viewers skip this work.

One returning viewer reopened the encoder at 52 and 57 FPS just after the
first keyframe. These starts took 1.26 seconds combined. During the first
30 outputs at 60 FPS, the hardware encoder now ignores cadence changes
below 25%. Bitrate changes still apply. A separate trace showed a 720p
limit persisting despite restored bandwidth. During the initial hold,
Gaming now counts loss-free reports with no WebRTC quality limit when
both the encoder target and available bandwidth reach 4 Mbps. Three
reports are required. A failed upgrade retains its full retry backoff.

The follow-up runs used the textured 4K source and the same nine stages.
With all 16 logical processors available, all viewers saw their selected
sizes by 2.16 seconds and the 4K viewer averaged 58.4 FPS (151 ms maximum
gap). With four logical processors, the corresponding results were
2.19 seconds, 55.6 FPS and 165 ms. Both runs passed.

With four competitors on those same four processors, two of three runs
passed startup and completed the stages but missed the 45 FPS requirement
(32.8 and 33.8 FPS). In the third, all clients joined within 3.44 seconds
and received ten frames within 12.49 seconds. The 1080p client still lacked
a matching frame at the 15-second deadline. Background load varies, and
the earlier measurements included the extra device creation. These runs
cannot isolate an app-only speedup.

### Sustained 4K delivery under CPU contention

Capture still delivered about 60 frames per second in a slow run. The
hardware encoder took 17.0 ms per completed frame over 1,392 frames,
including 0.15 ms for submission. Most time went into waiting for output.
Raising the polling thread's priority alone cannot schedule a driver's
asynchronous work. For room hardware streams above 1080p the app now
requests a [shared Windows multimedia queue](https://learn.microsoft.com/en-us/windows/win32/api/mfapi/nf-mfapi-mflocksharedworkqueue)
through [SetWorkQueueEx](https://learn.microsoft.com/en-us/windows/win32/api/mfidl/nf-mfidl-imfrealtimeclientex-setworkqueueex).
If unavailable the encoder continues with its usual scheduling. Run
`MfHardwareAdapterTest.exe --high-resolution` on hardware supporting
1440p to exercise cancellation and restart across the threshold.

Three repeats of the four-processor test with four competing threads
kept the continuous viewer at 2160p. Both the 15-second stage deadline
and the 500 ms gap check remained in force.

| Run | Delivered FPS | Longest gap | Result |
| --- | ---: | ---: | --- |
| 1 | 57.2 | 333 ms | Passed |
| 2 | 57.3 | 253 ms | Passed |
| 3 | 54.1 | 2,370 ms | Failed gap check in stage 2 |

With all processors available and no competing test threads, all nine
stages passed at 58.5 FPS with a maximum gap of 166 ms.

The third stress run had a 17 ms video timestamp difference across the long
gap as two viewers left. See the departure investigation below.

In separate steady mixed-resolution tests under the same CPU limits,
the original 4K stream delivered 36.5 and 57.2 FPS with four viewers.
The updated build delivered 57.4 FPS. Its 1080p stream dipped to 27.1 FPS
in the two-viewer stage and reached 58.2 FPS in the four-viewer stage.
Other system load varied. These samples do not establish a fixed speedup
or a reduction in total CPU use.

### Viewer departures during a 4K share

A repeat under contention had a 502 ms gap with a 17 ms timestamp
advance as a viewer left. The 4K encoder continued producing frames.
The pinned WebRTC build uses the same worker for packet pacing and
video sender shutdown. Closing a peer waited there for Media Foundation
to release its encoder. This can interrupt every viewer, even if other
encoders are healthy.

To isolate that wait, a temporary diagnostic build delayed transform
destruction by 1,100 ms per departing viewer. Both runs used the same
four logical processors and textured 4K workload without extra load
threads. The table shows the longest gap between frames delivered to
the continuous 4K viewer in each departure stage.

| Viewers leaving | Before | With deferred shutdown |
| --- | ---: | ---: |
| Two (stage 2) | 1,153 ms | 154 ms |
| One (stage 4) | 1,112 ms | 151 ms |
| Three (stage 6) | 2,522 ms | 152 ms |

The fixed run passed at 58.1 FPS. With four extra competing threads
and the same injected delay, departure gaps were 44, 170 and 87 ms.
That run still failed the overall continuity check during a separate
resolution change (stage 8, 1,480 ms video timestamp advance). System
load varied. The injected failure demonstrates the shared worker stall,
but the original 2,370 ms sample alone cannot establish its exact cause.

On peer close, the adapter still cancels queued frames and fences
callbacks. The transform is destroyed on its original codec thread.
The signaling owner waits for cleanup after WebRTC releases the shared
worker. No test delay ships in the app. The encoder lifecycle test uses
a simulated transform that waits for the next pacing task to complete.

Without injected delays, the final build passed all nine stages at
58.9 FPS with normal CPU access (127 ms longest gap). Of seven runs
on four logical processors with four competing threads, three produced
complete frame measurements. These are all three in run order.

| FPS | Two leaving | One leaving | Three leaving | Overall result |
| ---: | ---: | ---: | ---: | --- |
| 54.2 | 304 ms | 67 ms | 66 ms | 662 ms gap switching resolutions |
| 42.7 | 292 ms | 121 ms | 93 ms | 4,902 ms gap rejoining, low FPS |
| 57.5 | 131 ms | 96 ms | 79 ms | Passed, longest gap 256 ms |

Two other runs timed out at startup and two failed the viewer's
stage-end check (same panel, requested size and continued delivery).
Those runs cannot establish a departure gap. Extreme contention can
still disrupt playback. The 15-second deadlines and 500 ms continuity
limit are unchanged.

### Viewers rejoining a fixed 60 FPS share

In the earlier 4,902 ms gap the video timestamp advanced by 4,895 ms.
A repeat with encoder tracing showed a 1,111 ms gap during stage 3.
The continuous 4K viewer kept the same settings, yet its encoder spent
846 ms reopening while two other viewers were joining.

WebRTC reports measured input cadence to the encoder. A short capture
stall could therefore cause two extra transform starts, once when the
estimate fell and again when it recovered. A local diagnostic build
paused the synthetic source for 360 ms at the start of stages 3 and 7
on four logical processors without competing test threads. The prior
encoder followed 60 → 52 → 60 → 53 → 60 FPS. Both tests include the
intentional pauses in the gaps and the overall FPS.

| Continuous 4K viewer | Extra FPS restarts | Stage 3 gap | Stage 7 gap | Overall FPS |
| --- | ---: | ---: | ---: | ---: |
| Before | 4 | 397 ms | 572 ms | 51.6 |
| Fixed FPS from capture settings | 0 | 361 ms | 400 ms | 56.7 |

The source now carries the selected manual FPS with each frame locally.
The encoder still accepts bitrate changes, suspension and automatic FPS
adaptation. A real change to the selected FPS takes effect with the first
frame using the new settings. The encoder and stream settings tests cover
these transitions without a timed capture pause. The timing experiment
isolates one source of freezes. It cannot attribute the entire original
gap to encoder restarts.

Without injected pauses the normal Windows run passed at 58.7 FPS
with 153 and 64 ms maximum gaps in stages 3 and 7. One of five runs
with four logical processors and four competitors passed at 56.3 FPS
with 151 and 336 ms gaps in those stages. Two runs timed out at startup
and two missed the 15-second resolution deadline during a rejoin.
The timed-out runs did not report complete continuity measurements.

### Resolution recovery under CPU contention

The pinned WebRTC version uses the publisher's worker for packet pacing
and congestion feedback across all viewers. Delayed work can depress the
estimated send rate enough to trigger the existing 720p limit. On Windows,
attaching host media now raises this private worker from normal to above
normal if it had the default priority. The bandwidth limits, congestion
response and 15-second stage deadline are unchanged.

To isolate pacing, a diagnostic build ran the textured 4K switching test
with all 16 logical processors available. It bound only the publisher's
WebRTC worker and two normal-priority competitors to one processor using
the test harness's WorkerContention helper. Temporary wake boosts were
disabled on that worker. Neither affinity nor wake boosts change in the app.

Both baseline runs missed the stage 1 deadline with all four streams at
720p. With the publisher change, both runs reached the requested sizes
in all nine stages. One passed at 58.9 FPS with a 185 ms maximum gap.
The other failed the separate continuity check at 54.9 FPS with a 2,454 ms
gap when three viewers rejoined. Its worker also had a 2,465 ms delay.
Resolution recovery alone does not guarantee uninterrupted video.

Without diagnostic instrumentation, the normal run passed at 58.6 FPS.
The slowest viewer displayed its selected resolution in 1.30 seconds,
including any rejoin. With four logical processors and four competing
threads, two of three runs passed at 57.4 and 57.2 FPS. Their slowest
viewer times were 2.90 and 4.12 seconds, with maximum continuous-viewer
gaps of 260 and 270 ms. The third run failed the viewer's stage-end check
(same panel, expected size and continued frame delivery). None reported
a resolution timeout.

### Keeping encoder queue startup off the publisher's pacing path

The original 2,454 ms freeze coincided with a 2,465 ms publisher worker
delay. Three repeats with the same processor pinning passed (152–164 ms
maximum gaps). With four logical processors and four additional competitors,
stack samples caught the worker waiting for new audio and video encoder
queues. The Windows queue factory waits for a callback on each new thread
before returning to the worker that paces every viewer.

A local diagnostic build delayed that callback by 2,450 ms on the ninth
audio send queue, during the three-viewer rejoin in stage 7. On the new
path the same delay ran before that queue's first encoder task. Both used
the textured 4K run with the publisher worker and two competitors pinned
as described above. The delay and stack sampling are absent from the app.

| Windows send queue startup | Stage 7 gap | Longest gap | Continuous 4K FPS |
| --- | ---: | ---: | ---: |
| Wait for the new thread | 2,532 ms | 2,532 ms | 53.4 |
| Accept tasks immediately, run 1 | 64 ms | 153 ms | 58.4 |
| Accept tasks immediately, run 2 | 67 ms | 157 ms | 58.2 |

Only normal-priority audio and video encoder queues in screen sessions use
WebRTC's asynchronous Thread startup. The media engine test checks the two
queue names, FIFO delivery and fallback for other names and priorities.
The comparison reproduces a mechanism for the freeze. There was no stack
sample from the original incident to identify its exact blocking call.

Without instrumentation, both normal runs passed at 58.1 and 58.8 FPS
(126 and 64 ms rejoin gaps). With four logical processors, both passed
at 56.1 and 54.0 FPS (123 and 276 ms rejoin gaps). Adding four competing
threads caused two startup timeouts before the rejoin stage. With the
additional publisher pinning and stack sampling, one run timed out at
startup and one failed the viewer's stage-end check. The original
15-second deadline and 500 ms continuity threshold are unchanged.

### First peer startup under CPU contention

On four logical processors with four competitors, the publisher worker
paused for 3,719 ms before adding the first peer. Stack samples during
that pause showed the WebRTC voice engine waiting for the Windows startup
callback of `rtc-low-prio`. The pinned SDK creates this queue for optional
echo cancellation diagnostics even in a screen session. The queue now
accepts work without blocking peer setup. Its first task sets the original
below-normal Windows priority before any SDK work. Voice-only sessions
keep their existing factory.

All three instrumented baseline runs cleared startup. To isolate the wait,
a local diagnostic build delayed the host queue's startup callback by
13 seconds on four logical processors without competing test threads.
On the new path the same delay ran before the first queue operation.
Times below are the slowest of four viewers, measured from process launch.

| Host diagnostic queue | Ten frames | Selected resolution | 15-second startup check |
| --- | ---: | ---: | --- |
| Synchronous | 14.86 s | Only two confirmed | Timed out |
| Asynchronous, run 1 | 2.36 s | 2.69 s | Passed |
| Asynchronous, run 2 | 2.30 s | 2.63 s | Passed |

Both asynchronous runs completed all nine stages. The test delay exceeded
the observed wait to isolate a startup failure. Earlier timeouts lacked
stack samples, so this cannot explain all of them.

Without injected delays or tracing, two normal runs passed at 59.2 and
58.4 FPS. The last viewer reached its requested resolution by 2.46 s.
With four competitors on four logical processors, all viewers reached
their selected sizes within the deadline in all three runs. Only two
runs passed host confirmation. In the third, all viewers had displayed a
matching frame by 10.83 s, but the host still had a 2160p receiver report
for the 720p stream at 15 s. One run passed all nine stages at 57.0 FPS.
The other cleared startup but failed continuity with a 1,256 ms gap in
stage 8. A baseline run also failed there with a 1,361 ms gap. These
results do not establish a higher overall pass rate under saturation.

### Windows measurements

The table averages two runs of each pattern after the capture scheduling
change. The 4K, 60 FPS source used the same preloaded textures, local room,
RTX 5070 Ti and 16 logical processors described above. CPU is the publisher
process's share of total CPU capacity. FPS is the mean rate of delivery to
each viewer's UI, in the order of the viewer resolutions.

| Pattern | Viewer resolutions | Publisher CPU | Total upload | Viewer FPS |
| --- | --- | ---: | ---: | --- |
| Regular | 2160p | 0.84% | 18.17 Mbps | 59.4 |
| Regular | 2160p, 1080p | 1.45% | 26.23 Mbps | 59.7, 59.9 |
| Regular | 2160p, 1440p, 1080p, 720p | 2.37% | 44.77 Mbps | 59.7, 59.9, 59.9, 60.0 |
| Regular | 1440p, 1080p, 720p, 480p | 2.24% | 28.66 Mbps | 60.0, 60.0, 59.9, 60.1 |
| Detailed | 2160p | 0.75% | 23.10 Mbps | 57.9 |
| Detailed | 2160p, 1080p | 1.25% | 32.54 Mbps | 58.6, 60.0 |
| Detailed | 2160p, 1440p, 1080p, 720p | 2.22% | 52.74 Mbps | 59.3, 60.0, 60.0, 60.1 |
| Detailed | 1440p, 1080p, 720p, 480p | 1.83% | 27.33 Mbps | 59.9, 59.9, 60.0, 60.0 |

With four viewers, the separate WebRTC connections consumed the following
upload rates in Mbps. Values include audio and transport overhead counted by WebRTC.

| Pattern | 2160p | 1440p | 1080p | 720p | 480p after switching from 2160p |
| --- | ---: | ---: | ---: | ---: | ---: |
| Regular | 18.44 | 14.40 | 8.27 | 3.65 | 1.86 |
| Detailed | 27.60 | 13.81 | 7.76 | 3.57 | 1.90 |

One initial detailed run slowed to 44.5–49.7 FPS across viewers in the
last stage. Repeating the same switch before changing the code delivered
59.9–60.2 FPS. The first run did not record capture delivery counts, so
its exact cause remains uncertain.

The controlled capture contention test reproduced a shared bottleneck.
With four viewers at 2160p, 1440p, 1080p and 720p, one run at the old
priority delivered 239 capture frames per viewer in about eight seconds
(29.3–29.4 FPS at the UI). Raising the shared polling thread one step above
normal on Windows delivered 488 frames per viewer (59.7–60.0 FPS) in the
same test. Both used hardware encoding. The app keeps normal processor
affinity and dynamic boosts. This stress case isolates scheduling sensitivity
and is excluded from the table.

### One viewer on a slow or interrupted connection

The [network benchmark](testing.md) ran twice with the regular 4K60 pattern
on the same Windows PC. Only the 1080p viewer's incoming UDP traffic was
impaired. Signaling stayed online. The middle columns show the mean FPS
delivered to that viewer's UI and the range of individual phase averages
for the 2160p, 1440p and 720p viewers across both runs. The last column
reports the worst time between UI frame callbacks for those three viewers.

| 1080p connection | 1080p FPS | Other viewers' FPS | Longest gap for others |
| --- | ---: | ---: | ---: |
| Baseline, 20 Mbps (6 s) | 59.2 | 59.3–60.2 | 57 ms |
| 1.5 Mbps, 25 ms added delay (10 s) | 15.4 | 59.8–60.0 | 57 ms |
| 12 Mbps, 5% loss, 45 ms delay with 15 ms jitter (9 s) | 30.3 | 59.4–60.0 | 55 ms |
| Restored, 20 Mbps (6 s) | 56.3 | 59.3–60.0 | 56 ms |
| Complete UDP loss (13 s) | 0.0 | 59.1–60.0 | 60 ms |
| Recovery, 20 Mbps (14 s) | 58.0 | 59.7–60.0 | 57 ms |

Before the fix, ICE restart temporarily reset the 1080p viewer to Auto.
The publisher's video ceiling rose from 9 to 40 Mbps and the viewer received
a 2160p frame on recovery. Actual upload can stay below these limits.
With the fix, both runs reached restart revision 2 without exceeding 1080p
or 9 Mbps. The first frame arrived 268 ms and 260 ms after delivery resumed.
The other three viewers kept their connections, resolutions and video limits.
Neither run used a software encoder fallback. This local test isolates one
viewer's network path. It does not simulate a saturated publisher uplink.

### Four viewers sharing one constrained upload

The [shared upload benchmark](testing.md) used the same moving 4K60
pattern with shared audio, Gaming mode and automatic bitrate. All four
WebRTC connections shared one simulated outgoing UDP queue on the host.
Two runs before and two after the change used 6 seconds at 100 Mbps,
16 seconds at 20 Mbps and 16 seconds at 8 Mbps. The final test then
allowed 27 seconds at 100 Mbps for full resolution to return.

The FPS columns show delivery to the viewer UI, averaged by requested
quality. Upload measures UDP payload leaving the shared queue, including
audio. CPU is the publisher process's share of total CPU capacity.

| Link | Version | 2160p | 1440p | 1080p | 720p | Upload | CPU |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 100 Mbps | Before | 54.8 | 56.7 | 57.2 | 55.9 | 37.46 Mbps | 2.57% |
| 100 Mbps | After | 59.1 | 59.7 | 59.9 | 60.0 | 42.88 Mbps | 2.86% |
| 20 Mbps | Before | 52.3 | 52.7 | 54.4 | 54.5 | 16.61 Mbps | 2.57% |
| 20 Mbps | After | 56.8 | 54.3 | 57.8 | 58.1 | 17.76 Mbps | 2.99% |
| 8 Mbps | Before | 23.2 | 24.3 | 26.3 | 18.4 | 7.65 Mbps | 2.05% |
| 8 Mbps | After | 54.1 | 53.1 | 51.4 | 53.0 | 7.37 Mbps | 2.61% |

At 8 Mbps the larger streams previously kept their full canvases even
as the encoder missed frames and sent more video than its target. In
both final runs they stepped down to 720p within about three seconds.
The 720p viewer kept its resolution. Across all four viewers the mean
rose from 23.1 to 52.9 FPS. The longest frame gap in that phase rose
from 422 to 505 ms, so a sudden bandwidth drop can still cause a stutter.
Neither the 100 nor 20 Mbps phase triggered the new limit in the final
runs. Treat FPS differences there as baseline variability.

No viewer reconnected. The last stream returned to its chosen resolution
roughly 9 and 18 seconds after capacity returned, based on one-second
host samples. All four delivered 58–60 FPS over the last three seconds.
These results use hardware encoding on one Windows PC and a simulated
bottleneck. Actual recovery depends on the content and network path.

## Voice and picture-in-picture during a two-way share (2026-12-12)

Two Windows processes each published a 1920×1080 moving pattern at 60 FPS with
shared audio while watching the other participant. The measured participant
switched between the room and the floating player. Both participants joined
voice with distinct generated microphone signals. The test checked for audible
voice on both ends and fed the watched stream into echo cancellation. All media
and signaling stayed local.

| Mode | Median CPU | Median CPU ms/s | Median delivered FPS | Lowest eight-second FPS |
| --- | ---: | ---: | ---: | ---: |
| Sharing and watching | 1.42% | 226.5 | 59.87 | 53.38 |
| With picture-in-picture | 1.34% | 214.8 | 60.00 | 59.25 |
| With voice | 1.57% | 251.0 | 59.94 | 53.37 |
| With both | 1.50% | 239.2 | 60.00 | 51.88 |

With both features on, five runs delivered at least 59.8 FPS. The slowest
sample received and delivered 415 frames in eight seconds. Across all six
combined samples the UI received all 2,814 decoded frames without replacing
a waiting frame. The slower run also dipped with both features off. These
results do not isolate the source of the slowdown.

Each row summarizes six eight-second samples with three seconds of settling
before each sample. Three runs started with voice off and three ran in reverse
order. CPU is the measured participant's kernel and user time divided by elapsed
time and 16 logical processors on a Ryzen 7 9800X3D. The other participant and
the local service share the PC but their CPU time is excluded. Background
activity varied during these runs.

The test uses preloaded Direct3D textures and real hardware encoding, WebRTC,
decoding and Qt delivery. It excludes Windows capture, physical audio devices
and internet conditions. Windows reported the unshown desktop as occluded.
The delivery rate counts decoded frames passed to the UI. Visible display FPS
and input latency require a separate test.

To repeat from the repository root with a Release build of `RoomUiTests`,
run the following in a fresh PowerShell session. The benchmark requires
a private desktop and a working hardware encoder.

```powershell
$env:SCREENSHARE_VISIBLE_TESTS = "0"
$env:QT_QPA_PLATFORM = "windows"
node signaling-worker/tests/run-native-service.mjs build/release/RoomUiTests.exe build/room-load media room-performance
$env:SCREENSHARE_REVERSE_LOAD = "1"
node signaling-worker/tests/run-native-service.mjs build/release/RoomUiTests.exe build/room-load media room-performance
```

Each run writes its measurements under `metrics.samples` in the local service
report. [Saved measurements](benchmarks/room-load-2026-12-12.json) include
per-run FPS, CPU time, 95th-percentile frame gaps and audio checks.

## Decoded frame delivery to the Windows viewer (2026-12-12)

The first decoded frame in an empty queue posts a wakeup to the Qt thread.
Until the viewer handles it, newer frames replace the pending frame without
posting additional events. The session timer now checks settings and state
every 20 ms instead of polling for video every 5 ms.

Three paired runs compared the previous polling build with queued delivery
in a local three-person room with two simultaneous synthetic shares. The
second pair ran in reverse order. Each run measured one viewer for about
three seconds at 30 FPS with the normal Qt event loop on an offscreen desktop.

| Median of three runs | Polling | Queued delivery |
| --- | ---: | ---: |
| Median wait for the UI thread | 2.512 ms | 0.051 ms |
| 95th-percentile wait | 4.891 ms | 0.129 ms |
| Frames delivered per run | 90 | 90 |

Both builds delivered 271 frames across the three samples with zero pending
frames replaced during measurement. Timing starts when the decoded frame
enters the queue and ends when the UI thread takes it. It excludes transport,
decoding, pixel conversion and display time.

To repeat, set `SCREENSHARE_MEASURE_FRAME_HANDOFF=1` for the
`shared-room-qt-ui` test and read `metrics.frameHandoff` in the local service
report. A separate burst check holds the UI thread across three or more frames
and verifies one queued callback per burst without processing timer events.

## Hardware encoding after a live source switch (2026-11-23)

When a new capture source delivers frames on a different Direct3D device, a
healthy hardware encoder binds to that device and starts with a keyframe. The
encoder retains its existing software fallback for device or transform failure.

Six alternating pairs switched between two generated 1920×1080 WGC windows
while one hardware H.264 encoder was running at 60 FPS and 4 Mbps. Each run
measured the first replacement frame and 60 fresh frames after eight warm-up
frames. Elapsed encode time runs from submission to the encoded callback.

| Median per run | Before | After |
| --- | ---: | ---: |
| GPU readbacks per 60 steady frames | 60 | 0 |
| Median steady encode time | 3.576 ms | 2.543 ms |
| 95th-percentile steady encode time | 4.102 ms | 2.677 ms |
| First replacement frame | 4.020 ms | 62.494 ms |

The first replacement frame includes the one-time hardware startup and probes.
The measurements cover the encoder path including any input readback. Capture,
transport and viewer presentation are outside the measured interval.

## Shared Direct3D context during live capture (2026-11-23)

Room capture releases the shared context lock after submitting the NV12 draw,
snapshot copy and completion query. Encoders and scalers can use the context
while capture polls the query. Each frame still waits for GPU completion before
publication. [Direct3D multithread protection](https://learn.microsoft.com/en-us/windows/win32/api/d3d10/nf-d3d10-id3d10multithread-enter) ·
[Query completion](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-id3d11devicecontext-getdata)

Six alternating before/after pairs used a generated 2560×1440 WGC window,
500 ms of settling and three seconds of capture polling at 60 Hz per run. A
second thread sampled acquisition time for the same context lock at about 1 kHz.

| Median per run | Before | After |
| --- | ---: | ---: |
| 99th-percentile lock wait | 1.086 ms | 0.012 ms |
| Lock waits longer than 0.5 ms | 161 | 0 |
| New frames captured | 164 | 166 |
| 95th-percentile gap between captured frames | 33.19 ms | 33.16 ms |

The probe measures contention for the context lock. Encoder processing time
and viewer latency are outside its scope. The separate 1080p check delivered 120
frames to the video track in two seconds, including retained frames.

## Host preview handoff at 1080p (2026-11-23)

The active Windows host preview transfers its viewport-sized BGRA readback to
Qt. The displayed pixmap can retain those pixels through Qt's image cleanup
callback. [Qt image buffer ownership](https://doc.qt.io/qt-6/qimage.html) ·
[Qt pixmap conversion](https://doc.qt.io/qt-6/qpixmap.html#fromImage-1)

Six alternating pairs used a generated 1920×1080 WGC window and 60 frames per
phase at the host's 30 FPS preview cadence. The measurements cover the handoff
from CPU pixels to a pixmap on the native Windows Qt platform.

| Measure | Before | After |
| --- | ---: | ---: |
| Median handoff time per frame | 0.945 ms | 0.198 ms |
| Median CPU cycles per 60 frames | 263.42 million | 55.74 million |
| Pixmaps reusing the original readback buffer across all pairs | 0 / 360 | 360 / 360 |

GPU readback, Qt event dispatch, painting, encoding and transport are outside
the measured interval. The preview regression checks padded scanlines, delayed
UI delivery and exact pixels at 1x and 2x display scale.

## GPU completion checks at 60 FPS (2026-11-23)

Owned NV12 capture reuses the completed Direct3D event query on the same device.
It flushes after queuing the copy, then confirms GPU completion before publishing
the frame. A timeout or failure discards the query, and device replacement creates a
fresh one. [Direct3D event queries](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/ne-d3d11-d3d11_query) · [Direct3D command submission](https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-id3d11devicecontext-flush)

Six alternating before/after pairs against `b09c923` used the same
`NativeCaptureTests --capture-60` probe, with a generated changing 1920×1080 WGC
window, 500 ms settling, and two seconds per measurement. Both versions delivered
120 frames in every measurement.

| Median per measurement | Before | After |
| --- | ---: | ---: |
| Capture-thread CPU cycles | 99.66 million | 93.79 million |
| New NV12 conversions | 114 | 113 |
| 95th-percentile gap between sink frames | 17.70 ms | 17.82 ms |

Capture-thread cycles fell **5.9%**, with paired reductions of 0.6–16.9%.
Whole-process CPU timing varied across the short measurements. The probe includes
capture, polling and source adaptation. Encoding, network transport and viewer
rendering are outside its scope.

## Capture cadence follows the stream rate (2026-11-23)

The host samples at the highest applied FPS limit among viewers receiving
video, bounded by the capture source's own cap. Changing FPS updates the
running capture on its next poll. Five health samples per second remain available
at low stream rates when the source supports them. Empty and paused rooms still
use their idle sampling policy.

`NativeCaptureTests --stream-rate` compares the previous 60 FPS capture rate
with 30 FPS capture for the same 30 FPS track. It uses a generated 1920×1080 WGC
window, six alternating pairs, 500 ms settling and two seconds per measurement.
The table shows medians per measurement.

| Measure | 60 FPS capture | 30 FPS capture |
| --- | ---: | ---: |
| Capture samples | 120 | 60 |
| New frames converted to NV12 | 111.5 | 60 |
| Frames delivered to the track's sink | 60 | 60 |
| Capture-thread CPU cycles | 99.27 million | 79.51 million |
| 95th-percentile gap between sink frames | 34.70 ms | 34.08 ms |

Capture-thread cycles fell **19.9%**, with paired reductions of 12.9–23.3%.
The count includes Windows capture work, source adaptation and polling on that
thread. Whole-process CPU milliseconds varied between runs. The measurement
excludes encoding, network transport and rendering at the viewer.
[Windows thread cycle counter documentation](https://learn.microsoft.com/en-us/windows/win32/api/realtimeapiset/nf-realtimeapiset-querythreadcycletime).

The loopback regression separately changes a live 30 FPS source to 15 FPS,
checks matching capture and decoded rates, then restores full capture on the
same connection. Supplied-clock tests cover the rate change and source cap.

## Idle capture demand (2026-11-07)

The host now requests full capture cadence only when at least one connected,
configured viewer can receive video. Empty rooms, connecting-only peers and video
pause use at most five health samples per second (respecting lower source caps).
Bootstrap runs at the requested cadence until valid native pixels are owned.
Renewed viewer demand wakes capture without waiting for the 200 ms idle slot.
Audio, input identity and source monitoring remain independent; stop still checks
cancellation on the existing capture loop. No new worker, queue or encoder policy.

Six alternating active/idle phase pairs on one production CaptureSession owner,
with generated changing 1920×1080 luma, measured:

| Measure | Active | Idle |
| --- | --- | --- |
| Median process CPU ms per second | 120.92 | 15.61 |
| Median delivered samples in about two seconds | 120 | 10 |

Median CPU work falls **87.1%** in this generated capture workload; individual
pairs improve 74.9–91.7%. CPU includes the capture worker and measurement thread,
with 500 ms settling followed by 2000 ms measurement per phase. Windows process
CPU timing is coarse at this low idle load. This measures luma generation,
capture polling and callback handoff, excluding WGC, codecs, transport and
rendering. It is not a measured native-game or whole-application CPU reduction.
[Raw phase runs and source/executable hashes](benchmarks/idle-capture-2026-11-07.json).

The real-peer/synthetic-source regression records six capture samples in each
1.2-second empty/paused interval, preserves audio during video pause, restores
normal capture for a connected viewer and idles again after the last viewer
leaves. A merely connecting peer cannot keep capture at full rate. Supplied-clock
checks cover source caps, exact active/idle boundaries, immediate demand wake,
missed-slot skipping and rebuild reset. Queued WGC selection is bounded to two
newer-frame polls and explicitly closes discarded frames before conversion.
Portable tests check newest-frame selection, ownership and bounded/error cases.

The native window proof (`NativeCaptureTests --demand-check` or `--demand`) also
checks the first resumed pixels, input identity, minimize/restore and closure.
It compiles, but could not open its generated test window here: Windows Graphics
Capture reports that its service does not exist. These native assertions and
native capture CPU savings remain unverified; no desktop capture was substituted.

Reproduce the generated measurement with
`python scripts/measure-idle-capture.py --program build/release/CaptureDemandBenchmark.exe
--output RESULTS.json`. Active source cadence and automatic encoder threading
remain unchanged. There is no claim of lower active-sharing latency.

## Software encoder slice-worker experiment (2026-11-07)

**Default decision:** normal sharing uses automatic software threading. The
two-worker limit introduced in `89b3522` is removed from that default because it
increases encoding completion time and reduces frame-time headroom. Lower CPU
work does not mean lower stream delay. An efficiency tradeoff should be an
explicit choice; there is no user-facing efficiency mode yet. The optional
low-level worker setting and the evidence below remain available.

The experiment requested at most two slice workers through 1080p, respecting a
one-core assignment, instead of each encoder choosing an automatic pool. Larger
pictures, hardware and low-level callers' default were unchanged. Microsoft's
[worker-count property](https://learn.microsoft.com/en-us/windows/win32/medfound/codecapi-avencnumworkerthreads)
controls this setting. In the tested inbox codec it must be set before format
negotiation to size the pool, then reapplied afterward because negotiation resets
the reported property. Applying only afterward changed the query but retained
the original thread count and bitstream. Diagnostics report the final queried
setting, with zero meaning automatic/unavailable. Optional rejection remains
compatible, and rate/FPS restarts and software fallback retain the request.

This trades encoding parallelism for lower CPU consumption. Six alternating
AB/BA pairs for each pattern/input/encoder count, against unmodified `de0d90f`,
gave these four-encoder medians:

| Generated pattern | Input | CPU ms per encoded picture, before → after | CPU reduction | Mean elapsed ms per four-picture batch, before → after |
| --- | --- | --- | --- | --- |
| Smooth moving pattern | CPU NV12 | 15.059 → 11.523 | 23.5% | 6.132 → 7.435 |
| Smooth moving pattern | GPU NV12/readback | 14.962 → 11.511 | 23.1% | 6.241 → 7.930 |
| Detailed moving pattern | CPU NV12 | 14.392 → 11.344 | 21.2% | 5.687 → 7.256 |
| Detailed moving pattern | GPU NV12/readback | 14.677 → 11.833 | 19.4% | 6.622 → 8.023 |

Every paired CPU result improved; four-encoder paired reductions ranged from
12.4% to 28.2%. One-encoder median CPU reductions were 25.4–32.9%, with mean
elapsed time increasing by 2.38–2.64 ms per picture. Four-encoder live process
thread counts fell from 57 to 21 for CPU input and 80 to 44 for GPU input;
these counts include all benchmark/driver threads. Private-byte medians also
fell slightly, but this is not a full-application memory measurement.

Longer encode times matter. With four encoders and detailed GPU input, median
batch p95 rose from 12.04 to 16.89 ms and p99 from 13.50 to 18.52 ms. Some batches
exceed the 16.67 ms budget of 60 FPS. These unpaced tests do not establish
unchanged 60 FPS delivery under game load or lower input-to-display latency.

Bitstreams change with the slice layout. Decoding the first 16 measured pictures
from each encoder, including their warmup/reference chain, gives these PSNRs:

| Pattern | Luma dB, before → after | Combined chroma dB, before → after |
| --- | --- | --- |
| Smooth | 53.061 → 52.844 | 54.242 → 53.776 |
| Detailed | 45.092 → 45.839 | 45.446 → 45.890 |

Thus smooth-pattern quality decreases slightly and detailed-pattern quality
improves in this fixture; quality is not universally unchanged. Both use the same
12 Mbps assignment, but actual VBR output differs: smooth output is about
7.46 → 6.82 Mbps and detailed output 12.85 → 12.88 Mbps over the nominal eight
seconds of measured input. Output hashes/byte counts are
stable within each version. The runner permits these differences only with an
explicit decoded-quality bound (0.5 dB here); its default remains bit-exact.

All 96 runs use identical benchmark source and Release options on one
16-logical-processor Windows machine: generated changing 1920×1080 NV12, 60 FPS
settings, 30 warmup frames and 480 measured frames per encoder, with at most one
frame in flight per encoder. Timed work includes preparation/readback, encoding,
callback handoff and encoded-byte hashing. Process CPU includes all codec threads.
Fixture generation, startup, warmup, resource snapshots, post-run decoding/quality
checks and teardown are excluded. Capture, transport, rendering and physical game
performance are outside the comparison. The full-room scorecard is unchanged.
[Raw runs, quality/resource checks, source and executable hashes](benchmarks/encoder-thread-budget-2026-11-07.json).

Reproduce with `EncoderComputeBenchmark.exe cpu 4 480` or add `detailed` as its
fourth argument; `gpu` selects generated GPU input for software encoding. To
reproduce this experiment, use the benchmark source from `89b3522` on both
sides: production `de0d90f` for the automatic baseline and `89b3522` for the
limited-worker candidate. The current sharing default again uses automatic
threading. Build those benchmark executables, then run
`python scripts/compare-encoder-compute.py --before BEFORE.exe --after AFTER.exe
--output RESULTS.json --samples 6 --frames 480 --patterns both
--quality-max-loss-db 0.5 --baseline-commit de0d90f --before-source BASELINE_SOURCES`.
The baseline directory contains the three named encoder/factory sources recorded
in the raw report. Real-MF checks cover 1/2/16-core assignments, property readback,
FPS restart/resume, automatic larger pictures, invalid counts and the existing
keyframe, mapping, coalescing, late-output and cancellation behavior.

## Direct visible-frame copy in software decoding (2026-11-07)

Cropped software output now copies visible Y/UV rows straight from the locked MF
buffer into independently owned frame pixels. The former path allocated/copied
the entire coded picture first, then allocated/copied its visible crop. For a
1920×1088 coded picture cropped to 1920×1080, this removes an intermediate vector
of about 3 MiB and its full-frame copy. The visible output allocation/copy remains;
uncropped output and hardware texture ownership retain their paths. The buffer
unlocks on crop validation or allocation failure as well as on success.

Six alternating AB/BA pairs per configuration against `850fd02` gave these medians:

| Concurrent software decoders | Elapsed ms for 960 pictures each, before → after | Process CPU ms per decoded picture, before → after |
| --- | --- | --- |
| 1 | 3411.35 → 2852.87 (−16.4%) | 5.713 → 5.469 (−4.3%) |
| 4 | 4425.46 → 3708.36 (−16.2%) | 6.952 → 6.104 (−12.2%) |

Every four-decoder pair improved both CPU (5.9–19.0%) and elapsed time
(13.3–24.4%). Single-decoder elapsed reductions were 13.3–20.9%; CPU results
were noisy, ranging from a 5.2% regression to a 32.6% reduction. Do not infer a
uniform single-decoder CPU gain. All runs retained matching decoded byte counts,
full-frame checksums, visible dimensions and timestamp order.

The benchmark source and fixed 64-picture encoded 1080p fixture are identical in
both executables. Each decoder runs on its own thread, warms for 64 pictures,
then decodes 960 pictures without pacing. Timing covers decode, owned pixel
copies/cropping, a full-frame checksum and drain. Process CPU includes all codec
threads; fixture generation/loading, startup, warmup and teardown are excluded.
No other builds/tests ran during the comparison. Both versions already reuse MF
scratch buffers, whose allocation counter stays zero after warmup; that counter
does not count the intermediate pixel vector removed here. This is a decoder
workload measurement, excluding capture, networking, presentation and total
application memory/CPU or end-to-end latency. It does not qualify hardware handle
lifetime. [Raw runs, fixture/source identifiers and binary hashes](benchmarks/decoder-visible-copy-2026-11-07.json).

Reproduce with the existing `DecoderComputeBenchmark` and
`scripts/compare-decoder-compute.py` commands in the next section, using
`--baseline-commit 850fd02` and the same fixture for both executables. The baseline
is unmodified production decoder code; its allocation counters already existed.
Regression checks include changing cropped/uncropped output, resize, retained
immutable frames, Stop/restart and the generated-input GPU path.

## Reused software-decoder output storage (2026-11-06)

The software decoder now reuses one caller-owned Media Foundation output buffer
instead of allocating another large NV12 buffer on every output poll, including
polls that need more input. Samples remain fresh on each poll, and decoded frames
still own independent pixel vectors. A format change discards the buffer; Stop
releases it. The hardware decoder's supplied samples keep their existing path.
The caller-allocation branch follows the transform's output-stream flags and
buffer-size requirement described by Microsoft's
[ProcessOutput contract](https://learn.microsoft.com/en-us/windows/win32/api/mftransform/nf-mftransform-imftransform-processoutput).

Six alternating-order pairs per configuration, using the same pre-encoded
1920×1080 fixture, gave these medians:

| Concurrent decoders | Elapsed ms for 960 frames each, before → after | CPU ms per decoded frame, before → after | Measured large output-buffer allocations, before → after |
| --- | --- | --- | --- |
| 1 | 3595.84 → 3363.89 (−6.5%) | 5.916 → 5.420 (−8.4%) | 1921 → 0 |
| 4 | 5162.26 → 4623.26 (−10.4%) | 7.731 → 7.153 (−7.5%) | 7684 → 0 |

Every elapsed pair improved: 3.9–11.3% with one decoder and 5.3–15.2% with four.
CPU measurements varied: paired reductions ranged from −5.4% to 17.2% and
−1.3% to 11.2%, respectively. The median CPU improvements do not establish a
uniform CPU reduction. All runs retained matching decoded byte counts and
full-frame checksums, dimensions and timestamp order.

The baseline is `ff38fa3` with an allocation counter and the identical benchmark
source added. Both executables use the same Release toolchain and one fixed
64-picture fixture. Each decoder has its own thread and warms up for 64 pictures;
timing then covers 960 pictures, drain, owned output copies/cropping and a full-
frame checksum. Process CPU includes all decoder worker threads. Fixture generation,
loading, decoder startup, warmup and teardown are excluded. The four-decoder case
models simultaneous software receive workloads, not four host encoders. Capture,
networking and presentation are excluded; these are not total application CPU
or end-to-end latency measurements. No other builds/tests ran during the comparison.

Reuse retains one scratch buffer per running software decoder (about 3 MiB for
coded 1920×1088), bounded by the existing 128 MiB output limit. The two initial
allocations per decoder happen before measurement as the stream type settles.
Published-frame copies and codec-internal allocations remain. Regression checks
cover changing pixels, retained frames, 1080 cropping, resize in both directions
and Stop/restart cleanup. This does not qualify hardware decoder handle lifetime.
[Raw runs, source identifiers and binary hashes](benchmarks/decoder-compute-2026-11-06.json).

Build `DecoderComputeBenchmark`. Generate the fixture once with
`DecoderComputeBenchmark.exe --generate build/decoder-input.bin`, then run
`DecoderComputeBenchmark.exe build/decoder-input.bin 4 960`. For a comparison,
compile the identical benchmark against each revision with the allocation counter
available, save the baseline decoder sources, and run
`python scripts/compare-decoder-compute.py --before BEFORE.exe --after AFTER.exe
--fixture build/decoder-input.bin --before-source BASELINE_SOURCE_DIRECTORY
--baseline-commit BASELINE_REVISION --output build/decoder-results.json
--samples 6 --frames 960`.
The runner alternates order, saves each run, rejects differing byte counts or
checksums, and records fixture, benchmark, decoder-source and executable hashes.

## Matched encoder timing and direct plane input (2026-11-06)

The earlier NV12 change (`2c2a5fa` → `05582cc`) reduced elapsed encoding time
for CPU-backed input by 8–12% in four alternating-order pairs. GPU-backed input
showed no clear elapsed improvement, and process CPU measurements were noisy.
Removing conversion calls alone did not establish a general CPU reduction.

The next change removes the temporary per-frame NV12 vector and packing copy.
Software NV12 planes now copy directly into an owned Media Foundation sample;
padded strides and minimal last rows are supported. The source remains owned
through that synchronous copy. I420 and hardware submission retain their paths.

Six alternating-order pairs against `05582cc`, 480 measured input frames per
run after 30 warmup frames, gave these medians:

| Input | Encoders | Elapsed ms per input batch, before → after | CPU ms per encoded frame, before → after |
| --- | --- | --- | --- |
| CPU NV12 | 1 | 2.642 → 2.174 | 12.207 → 13.460 |
| CPU NV12 | 4 | 8.934 → 8.139 | 17.000 → 15.584 |
| GPU NV12 | 1 | 3.205 → 2.782 | 14.062 → 12.939 |
| GPU NV12 | 4 | 8.486 → 7.571 | 16.553 → 16.036 |

Elapsed reductions range from 8.9% to 17.7%; the four-encoder GPU case improves
10.8%, with all six pairs faster. CPU readings are mixed, including a higher
single-encoder CPU-backed median, and every case's paired CPU range includes a
regression. CPU savings remain inconclusive. Encoded byte counts and 64-bit
output hashes match across every paired case.

This is one 16-logical-processor Windows machine, generated changing 1920×1080
NV12, software H.264 at 60 FPS / 12 Mbps settings, unpaced with at most one frame
in flight per encoder. Process CPU includes user/kernel time on all threads;
elapsed time includes preparation, encoding, callbacks and output hashing.
Startup, input generation, capture, network, decoding and presentation are
excluded. These are encoder-workload timings; the full-session scorecard is
unchanged. [Raw runs, binary hashes and source identifiers](benchmarks/encoder-compute-2026-11-06.json).

Build `EncoderComputeBenchmark` and run `EncoderComputeBenchmark.exe cpu 4 480`
or `gpu 4 480`. For comparison, compile the identical benchmark source against
each revision in isolated builds with the same pinned SDK and Release options,
then run `scripts/compare-encoder-compute.py --before BEFORE.exe --after AFTER.exe
--output build/encoder-compute/results.json --samples 6 --frames 480`. The runner
alternates order, saves every run, rejects differing outputs and reports CPU
variability. It does not modify the source trees or change machine scheduling.

## Direct NV12 software encoding (2026-11-06)

The Media Foundation adapter now packs NV12 input directly instead of converting
it to I420 and immediately converting it back to NV12. GPU readback can retain
NV12 for software encoders and CPU preview materialization. I420-only callers
keep their direct readback conversion; a second CPU format is allocated only if
explicitly requested, using already-owned pixels without another GPU readback.

The new encoder test submits eight changing, padded NV12 frames to four real
software encoders and decodes all 32 outputs. The old adapter called ToI420 32
times; the updated adapter calls it zero times while preserving decoded luma,
chroma, dimensions, timestamps and frame mapping. The explicit GPU variant uses
eight shared GPU frames for the same 32 outputs: eight readbacks, zero I420
conversions. It also checks CPU preview pixels and both mapping request orders.

These are conversion/readback counts; matched encoder timings appear above.
The following direct-plane change removes temporary per-viewer packing. Media
Foundation's owned input copy remains. The full-session scorecard is unchanged.

## Shared scaling across viewers (2026-11-06)

Matching viewers now reuse an immutable frame's GPU-scaled pixels and lazy CPU
readback. Each captured frame retains at most four output geometries; different
frames never share cached output. Viewer settings, frame mapping, adaptation and
encoding remain independent. Device retirement and scaler quarantine bypass the
cache, and evicting an entry leaves retained consumer frames valid.

The explicit generated-texture test (`StreamSettingsTests.exe --gpu`) delivers
24 changing 1920×1080 frames concurrently to four 1280×720 viewer sources, using
the production adaptation/scaling path. Separate wrappers reproduce the former
work; the shared-input path uses the same settings and pixels. Before the change,
both paths submitted 96 scales and performed 96 readbacks. Afterward, the shared
path submits 24 scales and performs 24 readbacks, with one output texture per
frame instead of four. Pixel and preset checks pass in both paths.

This is a 75% reduction in these operations for matching viewers, not a measured
75% reduction in total application CPU, memory or end-to-end latency. Codec work,
transport and receiving are outside this comparison, and differing geometries
still require separate output. The historical full-session scorecard below has
not been rerun for this change.

## UI and preview follow-up (2026-11-05)

A local four-viewer status fixture counted 66 diagnostic snapshots in one second
before cadence separation and ten afterward; runtime/control advances stayed at
about 65–67 per second in both runs. The requested five-millisecond media/control tick is unchanged.
The GUI also copies its snapshot only at its existing 100ms status publication
cadence, while frame handoff continues independently. This measures avoided
snapshot work, not a whole-application CPU or latency improvement.

Small source previews now fit on the GPU before BGRA readback, preserving aspect
ratio and avoiding capture upscaling. Generated-window WGC measurements:

| Source | Preview | Readback bytes before / after |
| --- | --- | --- |
| 1266 × 713 | 639 × 360 | 3,650,560 / 921,600 |
| 386 × 793 | 175 × 360 | 1,319,552 / 276,480 |
| 286 × 193 | 286 × 193 | 222,336 / 222,336 |

The host monitoring preview is limited to five updates per second, matching the
creation preview rather than separately copying about 30 full-resolution frames
per second. Source-picker thumbnails use a 320 × 180 bound. Stream capture and
viewer video retain their configured rate and dimensions. These checks do not
establish a particular game's CPU/GPU savings or WAN performance.

## Audio-worker scheduling follow-up (2026-11-05)

The custom PCM workers did not use the MMCSS scheduling employed by the pinned
WebRTC Windows audio device. A silent, synthetic playback worker under a 750ms
higher-priority task on the same CPU had a maximum callback gap of 229ms before
the fix and 10ms after registering the audio worker with MMCSS. The test pins
the worker after multimedia task registration and checks that it stays on the
contended CPU. The output reserve is only 50ms, so the previous gap is enough
to underrun it even when the network is healthy.

Playout, the capture feeder and device capture producers now register the
thread-scoped Pro Audio task and revert registration on their owner thread.
Unavailable registration is diagnostic and nonfatal. This demonstrates and
addresses CPU-contention starvation; it does not prove what caused an earlier
remote session's first stall or eliminate kernel/driver stalls.

## Latest scorecard — congestion-window follow-up

All 16 uninstrumented 1080p60/12 Mbps controls pass again after reducing v2's
additional in-flight allowance to 50 ms with bitrate pushback. Forward/reverse repeats preserve the
earlier local image-age and hardware CPU improvements. Portable codec/timer fixes
remain in both backends; legacy has no WebRTC congestion controller to configure.
These runs check normal-load regressions, not matched impaired-network superiority.

| Viewers / encoder | Legacy age p95 / v2 (ms) | Legacy fresh FPS / v2 | Legacy CPU / v2 (one core = 100%) | Legacy private MiB / v2 |
| --- | --- | --- | --- | --- |
| 1 / software | 45.3 / 29.8 | 52.5 / 52.5 | 184 / 119 | 435 / 311 |
| 1 / hardware | 44.5 / 29.2 | 53.1 / 52.1 | 57 / 24 | 333 / 239 |
| 4 / software | 49.9 / 41.5 | 49.2 / 46.1 | 406 / 530 | 492 / 912 |
| 4 / hardware | 48.7 / 33.0 | 49.9 / 51.9 | 274 / 95 | 407 / 531 |

Numbers are means of two runs, same-process generated WGC capture to CPU image
consumption. Legacy still decodes in software; v2 prefers hardware decode.
Configured ceilings are equal, actual rate/quality are not: one-viewer software
luma PSNR is 26.7 dB legacy versus 23.1 dB v2. Four-viewer software CPU remains
higher and fresh FPS is about 6% lower than legacy in this matrix, though both pass
the unchanged workload gate. Do not call this a universal quality/resource win.
Relative memory optimization remains backlogged. The historical compact evidence
retains hashes, per-run metrics and limitations in Git at commit `376d59a`.


## Matched network impairment (2026-09-19)

**Retain v2.** All 32 selected runs validate, with forward/reverse order for each
configuration. V2 sustains motion under both impaired links while legacy mostly
freezes. These are medians of the two runs' affected-viewer held-image p95 and
fresh FPS during the 12-second impairment, with legacy / v2 shown in each cell:

| Link / viewers / encoder | Held-image p95 (ms) | Fresh FPS |
| --- | --- | --- |
| Collapse / 1 / hardware | 11,179.5 / 187.1 | 1.2 / 28.2 |
| Collapse / 1 / software | 11,207.9 / 260.8 | 1.1 / 19.5 |
| Collapse / 4 / hardware | 11,172.0 / 194.8 | 1.2 / 28.5 |
| Collapse / 4 / software | 11,205.0 / 226.1 | 1.1 / 24.6 |
| Loss / 1 / hardware | 6,211.5 / 157.5 | 0.5 / 51.2 |
| Loss / 1 / software | 6,207.7 / 185.5 | 0.5 / 49.0 |
| Loss / 4 / hardware | 7,642.6 / 166.0 | 0.2 / 51.0 |
| Loss / 4 / software | 5,110.0 / 192.7 | 0.3 / 47.4 |

The result is not an every-metric win: after collapse, software legacy has lower
recovery-phase held-image p95 (77.9 vs 121.6 ms for one viewer; 86.8 vs 108.7 ms
for four) and higher recovery FPS. V2's reduction in freezing during impairment
is the principal improvement. The configured link is not a claim of real WAN
coverage, and these transient numbers do not replace the separate 150 ms settled
age gate or external gaming-latency measurement. Four-viewer software v2 also
uses more CPU (522–544% of one core versus legacy 360–365%) and private memory
(904–931 MiB versus 495–501 MiB). The hardware v2 configurations use less CPU;
healthy viewers remain responsive in both paths. These resource differences are
included in the evidence rather than hidden by the improved freeze metric.


Historical reports and raw evidence indexes are retained in Git at commit `376d59a`.
Reproduction tools remain in `scripts/compare-backends.py` and
`scripts/compare-impaired-backends.py`.
