# rel-latency: the freshest camera on the native render thread

Lead `rel-latency`, round `rel`, branch `rel/latency` (base `org_integration` ab72e4f14), stage `rel-latency`. Optimized build
(`build/Opt`: the Dev-Fast preset with /O2 /Ob2, Tracy compiled in, not connected), RTX 5080, native Vulkan, 170 Hz display with
vsync (about 175 renders a second in the pinned scene), Reflex off, quiet CPUs (`cpu_load.saturated_s` 0) unless noted.

## 1. Commits

| Commit | What |
|---|---|
| aec4fc779 | feat(test): latency chain in the stall probe (measurement; droppable if the probe goes) |
| 420bb7cdd | perf(native): pace the present before adoption (the prototype) |
| 7187c357b | revert: the prototype (it fails first-person-switch; section 4) |
| (last) | docs: this note |

No submodule changes. Nothing in ORG, BasicRHI or the native device.

## 2. The instrument

`CS_STALL_PROBE=1` now also records, per Present (`stall-renders.csv`):

- the drawn snapshot's chain: the input poll its Main::UpdatePlayer consumed (the newest poll before that call), the call's start and
  end (the EngineZones site, AE only, as the rest of the probe), the camera capture time and the camera's yaw and pitch;
- the render's marks: adoption, camera (FrameCamera::BeginRender), record end;
- the newest published snapshot's publish time at the camera mark and at the Present.

The poll time comes from CS's existing dispatch hook in `BSInputDeviceManager::PollInputDevices`. Snapshot chains live in a
1024-entry ring keyed by snapshot id (game thread writes, the Present reads).

The test command `look <counts>` (each poll) or `look step:<counts>` (one poll) adds to `PlayerControls::data.lookInputVec` right
after the poll's dispatch (0.015 a count). An unfocused game showed no turn from a synthetic MouseMoveEvent, so the command writes the
field the look handler writes. Each step's poll time goes to `stall-looks.csv`. `stall.py` prints the chain per segment and times each
step to the first Present whose camera turned. Config `latency-look`: pinned scene, 12 steps and a steady turn in third person, then
the same in first person.

## 3. Measurements (third-person turn segment; first person is the same within 0.2 ms)

Cap 60 and cap 30, p50 (p99) in ms. "Fresh" is a snapshot's first render.

| Stage | cap 60 before | cap 60 after | cap 30 before | cap 30 after |
|---|---|---|---|---|
| input event -> poll (inferred: uniform over a period) | 8.3 avg | 8.3 | 16.7 avg | 16.7 |
| poll -> the next UpdatePlayer's start | 13.0 (14.1) | 13.0 | 27.9 (29.7) | 27.9 |
| a poll's look reaches the camera at UpdatePlayer (step) | 29.4 | 29.4 | 60.9 | 60.9 |
| UpdatePlayer end -> capture | 0.4 | 0.4 | 0.4 | 0.4 |
| capture -> publish (CS's game frame) | 1.7 (2.8) | 1.7 | 2.5 (4.2) | 2.5 |
| publish -> adoption (fresh) | 2.8 (6.0) | 3.2 | 3.5 (13.0) | 2.8 |
| adoption -> camera block | 0.0 | 0.0 | 0.0 | 0.0 |
| camera -> record end | 0.7 (4.8) | 0.7 (1.4) | 0.7 (13.3) | 0.6 (1.4) |
| record end -> Present | 4.9, pace 4.6 | 0.2 | 5.1, pace 4.9 | 0.2 |
| snapshot age at Present | 14.0 (22.4) | **9.3 (17.9)** | 23.5 (43.3) | **17.7 (34.7)** |
| poll -> Present, all renders | 29.1 (37.4) | 24.4 (32.7) | 54.5 (73.9) | 48.8 (65.7) |
| look step's poll -> first Present that shows it | 40.5 (37-42) | **36.9** (33-41) | 76.4 (69-91) | **67.9** (47-70) |
| renders with a newer snapshot published by their camera | 0.6% | 1.1% | 0.4% | 0.7% |
| renders with a newer snapshot published by their Present | 34% | 6% | 21% | 3% |
| render gaps p50 / p99 | 5.7 / 7.4 | 5.6 / 8.0 | 6.1 / 14.7 | 5.5 / 7.0 |

Runs: `rel-latency-base60d`, `rel-latency-pace60`, `rel-latency-base30`, `rel-latency-pacecap3060` (labels' run folders under
`C:\Modding\CS-AB\runs`). An earlier base run on saturated CPUs (`base60c`) had capture -> publish 3.8 ms and record 2.3 ms.

What the numbers say:

1. **The biggest share is in the engine, before CS sees anything.** A poll's look input reaches the camera at the *second*
   UpdatePlayer after it, not the next one: the step's poll at t=0, UpdatePlayer at +12 ms did not turn, UpdatePlayer at +29 ms turned
   the whole step at once (every one of 24 steps, both caps). Input to camera inside the engine is 8 + 29 = 37 ms at cap 60 and 17 + 61
   = 78 ms at cap 30 on average. The study (section 2.2, 3) assumed one update.
2. **CS's part is small after the fix.** UpdatePlayer -> Present is 0.4 + 1.7 + about 3 + 0.7 + 0.2 = 6 ms for a fresh render; repeats
   add up to one update period on top (the snapshot age).
3. **The render thread waited after recording.** `Native::PacePresent` (previous present, frame latency's GPU work) ran between record
   and Present: 4.6-4.9 ms of every frame drew an already-old snapshot. Fixed (section 4).
4. **Adopting later inside the frame gains nothing.** Adoption -> camera is 0.0 ms and a newer snapshot appears before the camera in
   about 1% of renders. A camera-only re-adoption before the main view would not help.
5. **A camera side channel published at capture** would save capture -> publish, 1.7-2.5 ms, at the cost of rule 10 (section 5.3).

## 4. Prototype: present pacing before adoption (reverted on the branch, blocked)

`RenderThread::RenderHalf` now calls `Native::PacePresent()` first, then Reflex's sleep, then the adoption. The pacing's condition is
the same (it concerns earlier presents), so the GPU stays as full as before (render gaps unchanged, 1222 vs 1220 renders in the same
segment at cap 60), and the frame records the snapshot that is newest once the GPU has room. The Present's own pacing finds nothing
left. Still before any lock, so the reason for its old place (post-perf 4.3) holds.

Gain: -4.7 ms (cap 60) and -5.8 ms (cap 30) snapshot age at Present, p50; -3.6 / -8.5 ms step to Present.

**Blocker.** `native-vulkan+first-person-switch` fails with it, 2 of 2 runs (`rel-latency-p-first-person-switch-native-vulkan`,
`rel-latency-p-fps2`: burst pov-first, flicker spike 21 and 35 at frame 1), while the same build without it passes 2 of 2
(`rel-latency-b-fps`, `-b-fps2`: spikes 5.7 and 4.8). The burst frames 5-7 updates after `pov first` show a large dark shape (cloth
seen from inside, with fur trim: the third-person body, apparently) over the first-person view; base frames at the same snapshot
offsets are clean, and the later shots are clean in both. Each burst frame is a fresh snapshot rendered once, so the drawn ticket is
the same kind of frame in both builds: the timing change exposes a race in what a render pairs with its ticket around a pov switch
(suspects: DCLF's first-person/third-person visibility or a scene revision adopted at the frame start from a publication of another
update). Not investigated further here (DCLF's frame view is rel-install's area this round). The commit is kept on the branch and
reverted, so the branch merges clean; re-apply it once the race is fixed.

The rest of the suite passed with it: `native-vulkan+quick`, `mvec-turn`, `update-cap30`, `update-cap240`, `cadence-drop-cells`,
`guest+quick` (labels `rel-latency-p-*`; shot checks are affected by the white-world issue rel-white owns, and passed anyway).

## 5. Design: options ranked

Latency saved is for rotation at cap 60 / cap 30, from section 3.

### 5.1 Present pacing before adoption (prototyped, blocked)
4.7 / 5.8 ms. No throughput cost. Blocked by the first-person-switch race (section 4); frame generation keeps its markers.

### 5.2 Render-side late look (recommended next; the study's phase 1, corrected)
Sample the mouse and pad at the camera build and rotate the snapshot camera by the input the snapshot does not contain yet. Saves the
whole engine path: about 37 + 6 = 43 ms at cap 60 and 78 + 6 = 84 ms at cap 30 on average (minus a device read), and removes look
judder on repeats. Changes from the study:
- **The latch is one poll older.** The snapshot's camera contains the input of the polls up to the one *before* the poll its
  UpdatePlayer consumed by timing. The latch at UpdatePlayer must record the tap totals of the poll two back (or the tap must count
  what the look path actually applied). Pin the site that applies the look vector (study open item 10.1) before building; the
  residual monitor will show a one-update error if this is wrong.
- Everything else from the study stands: one input tap that owns every DirectInput read, game and render read the same totals,
  first-person views keep the snapshot camera, previous camera = last drawn, guard bands for the game half's cull, portal walk and
  sun cascades, a residual monitor and Auto mode.
- Measure it with this probe: `look` steps should show the turn at the first render after the step, not 37-68 ms later.

### 5.3 Camera side channel (not recommended)
A camera block published at capture (or at UpdatePlayer's end), latest wins, read at the camera build. Saves 1.7-2.5 ms (2.1-2.9 from
UpdatePlayer). It pairs a newer camera with an older ticket: the third-person body slides by one update of motion, first-person arms
and shadows lag the view, the culls and portal walk were made for the older camera. Late look gives 20 times more for the same class of
risks.

### 5.4 Later camera adoption inside the frame (not worth it)
Adoption -> camera is 0.0 ms; the record itself is 0.7 ms. Nothing to take.

### 5.5 Position extrapolation (the study's phase 2)
Needed with late look, or the third-person body and position step at the update rate. Extrapolation adds no latency; interpolation adds
one period (16.7 / 33.3 ms), which at cap 30 gives back a third of what late look buys. Recommend extrapolation.

### 5.6 GPU late latch (not now)
After 5.1 the CPU side from camera to Present is about 1 ms. What remains is GPU queueing (frame latency 2, not measured: the probe's
Present is the CPU proxy). A late latch would write the camera into a persistently mapped buffer until the GPU reads it; ORG submits
epochs during the record, so the camera could differ between passes of one frame and from the CPU culls. Lowering the frame latency or
Reflex low-latency mode gets most of the same with no consistency risk.

### 5.7 Reflex placement
Reflex sleeps right before the adoption, after the pacing now. Late look samples at the camera build, 0.0 ms after the adoption, so it
is already after Reflex's sleep. No change needed.

## 6. Plan

1. Find the pov-switch race the pacing change exposes, then re-apply 420bb7cdd (5.1).
2. Pin the look-apply site in the engine (why the second UpdatePlayer) and confirm with the `look` step (cheap; decides the latch).
3. Late look (5.2): input tap with the corrected latch, `CameraRig` block, `LateView` in `FrameCamera::Build`, render-side readers on
   `FrameCamera::View()`, first-person on the snapshot camera, residual monitor and setting, guard bands. Tests: `latency-look` with the
   probe (step to Present under 10 ms at both caps), `mvec-turn`, `first-person-switch`, `update-cap30`, `update-cap240`,
   `cadence-drop-cells`, `native-interior` (portal guard band), bursts at the screen edges.
4. Position extrapolation (5.5) with the player's own rows.
5. Measure GPU queueing (PresentMon or PCL stats) before considering 5.6.

## 7. Decided by the agent, to confirm

- L-1. The pacing change is reverted on the branch rather than kept behind a switch. Why: no switches that bring back an old path, and a
  failing config must not merge; the race it exposes is worth fixing on its own.
- L-2. The `look` test command writes `PlayerControls::data.lookInputVec` after the poll's dispatch instead of feeding a mouse event.
  Why: a synthetic MouseMoveEvent did not turn an unfocused game; the field is what the look handler writes, so timing is the same.

## 8. Proposed decision-log entries

- (after the race is fixed) "Native's render half paces the present before its adoption (Reflex's sleep after the pacing, then the
  adoption); snapshot age at Present 14.0 -> 9.3 ms (cap 60), 23.5 -> 17.7 ms (cap 30)."
- "Engine fact: a poll's look input reaches the camera at the second Main::UpdatePlayer after it (measured, cap 60 and 30). Late look's
  latch must use that poll."

Handoff section 6, latency: replace "publish to the render's end 6.5-9.9 ms" with this note's chain (poll to Present 29 / 55 ms at
cap 60 / 30, of which 13-28 ms poll to UpdatePlayer plus one more update inside the engine; CS's part about 6 ms for a fresh render).

## 9. The study's user questions, with this data

1. Late look default: Auto. It is worth 43 ms at cap 60 and 84 ms at cap 30, far more than any other option.
2. SmoothCam: no data here.
3. Phase 2: extrapolation; interpolation's added period (17 / 33 ms) undoes much of the gain.
4. Frozen world with a live view: no data (update gaps were flat, 16.6 / 33.3 ms p50, in these runs).
5. Vertical sensitivity: no new data (the probe measured yaw only).
6. Test commands: `look` added (this note); `move`, `turn` and `route` already existed.

## 10. Runs (stage rel-latency)

| Label | Build | Config | Result |
|---|---|---|---|
| base60 / base60b | instrumented | native-vulkan+latency-look | not run (lab helper) / crashed (synthetic MouseMoveEvent via CommonLib's queue; replaced) |
| base60c | instrumented | native-vulkan+latency-look | passed; CPUs saturated; look steps did not turn (unfocused) |
| base60d, base30 | aec4fc779 | latency-look, +cap30, probe | passed; section 3 "before" |
| pace60, pacecap3060 | 420bb7cdd | latency-look, +cap30, probe | passed; section 3 "after" |
| p-quick-native-vulkan, p-mvec-turn, p-update-cap30, p-update-cap240, p-cadence-drop-cells, p-quick-guest | 420bb7cdd | the configs | passed |
| p-first-person-switch-native-vulkan, p-fps2 | 420bb7cdd | native-vulkan+first-person-switch | failed (burst pov-first) |
| b-fps, b-fps2 | aec4fc779 | native-vulkan+first-person-switch | passed |

Skipped: `native-d3d12-quick` (nothing in ORG, BasicRHI or the native device). The latency runs used the worktree's cs_test.py for a
while (the main checkout was mid-bisect without the probe's switch); same lock and state folder.
