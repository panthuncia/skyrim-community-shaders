# rel-enginelat: why a look poll reaches the camera two updates later

Lead `rel-enginelat`, round `rel`, branch `rel/enginelat` (org_integration ab72e4f14 plus `rel/latency`), stage `rel-enginelat`.
Optimized build (`build/Opt`, /O2 /Ob2, Tracy compiled in but not connected), RTX 5080, native Vulkan unless noted. Other leads were
building during every run (`cpu_load` saturated 20-60 s in each). Read the timings as same-machine A/B, not absolutes.

## 1. Commits

| Commit | What |
|---|---|
| (this branch) feat(test): look hops and the same-update experiment | the probe's look hops, `look angle:`, `CS_LOOK_SAME_UPDATE`, `latency-hops.toml`, `hops.py` |
| (this branch) docs: rel-enginelat notes | this note |

No submodule changes. Nothing in ORG, BasicRHI or the native device. One line in `Snapshot/Publication.cpp` (the DrawFrame thunk
calls `StallProbe::BeforeCapture()`; it does nothing unless `CS_LOOK_SAME_UPDATE` has bit 2).

## 2. The instrument

With `CS_STALL_PROBE=1`, `StallProbe::InstallLookHops` adds vtable hooks and logs each hop to `stall-hops.csv` (time, thread, the
player's `data.angle.z`, the world camera's yaw, third person's `targetYaw`, the player's current 3D root yaw, and a value):

| Hop | Hook (SE / AE) |
|---|---|
| poll | after the dispatch in CS's `PollInputDevices` hook (value: `lookInputVec.x`) |
| player_in / player_out | `PlayerCharacter::Update`, `VTABLE_PlayerCharacter[0]` slot 0xAD |
| camera_state / camera_out | `ThirdPersonState` / `FirstPersonState` slot 3 (`Update`); out logs `currentYaw`, `targetYaw` |
| agent_in / agent_out | `MovementHandlerAgentPlayerControls` vtable [1] slot 2 (SE 0x1406fba80, AE 0x140791120): reads `lookInputVec.x` and writes the rotation speed at `data[1]+0x18` |
| delta_in / delta_out | the player's `BSTEventSink<BSTransformDeltaEvent>`, `VTABLE_PlayerCharacter[7]` slot 1 (SE 0x14060afa0, AE 0x14069ef20) |
| capture | CS's camera capture (`OnCapture`) |

`look angle:<counts>` adds the counts' yaw (0.00025 rad a count) straight to `data.angle.z` at the next `PlayerCharacter::Update`'s
start: a write that skips input and movement. `latency-hops.toml`: 6 `step:200` and 6 `angle:200` steps in third person, then the
same in first person. `tools/cs-test/hops.py <run>` counts player updates from each step to the agent's read, the yaw's change and
the captured camera's change, and prints the timeline (`--verbose N`).

## 3. The chain, hop by hop (AE addresses; measured in every step, both povs, native, guest and d3d11)

Update N is the update whose frame jobs ran the poll.

1. **Poll, update N, after UpdatePlayer N.** "Poll controls" (job thunk SE 38135 / AE 39091 0x1406d3490 -> body SE 35575 / AE 36578
   0x140647410, tail jump to `PollInputDevices` SE 67315 / AE 68617 at +0x23) is in the second list of the serving thread's job table
   (AE 0x142011c00): after "Cell update signal/sync", which Main::Update signals at +0x82F..+0x859, long after Main::UpdatePlayer
   (+0x2A7). `PlayerControls::ProcessEvent` (AE 42338 0x14079a970) zeroes and sets `lookInputVec` there. **First update of
   lag:** the input waits for update N+1. Measured: poll -> next PlayerCharacter::Update 10.3 ms at cap 60 (it includes the cap's
   wait), 26 ms at cap 30.
2. **Movement, update N+1, after the camera.** `PlayerCharacter::Update` (SE 39375 / AE 40447) builds the camera at its end
   (camera helper SE 39377 / AE 40449 0x140733d10: `SetJobTaskEvent(2)`, `PlayerCamera::Update` SE 49852 / AE 50784). The look
   vector is read only later, by the player's movement controller on the job threads (between Main::UpdatePlayer and DrawFrame):
   `MovementHandlerAgentPlayerControls` turns `lookInputVec.x` into a rotation speed (9.42 rad/s for a step of 3.0 = 0.157 rad at
   1/60 s), and the yaw is integrated before CS's capture (12 of 12 steps: yaw changed between agent_out and capture). The camera
   of update N+1 was already built from the old yaw. **Second update of lag.**
3. **Camera, update N+2.** The camera state reads what update N+1 left:
   - third person: `ThirdPersonState::Update` (SE 49960 / AE 50896 0x1408e7810) runs `UpdateDelayedParameters` (AE 0x1408e8ab0:
     `currentYaw` chases `targetYaw` at `fChaseCameraSpeed:Camera` 10 rad/s, at most `fChaseCameraMaxAngle:Camera` 30 degrees
     behind) before `UpdateRotation` (slot 0x0E, AE 0x1408e89a0: `targetYaw` = the actor's heading). The rotation is built from
     `currentYaw`. `targetYaw` is also refreshed after the capture (measured between capture and the transform delta; the writer
     was not pinned), so in update N+2 `currentYaw` reaches the new heading. A yaw written before the camera in the same update
     (the `angle:` step) still shows one update later: the chase runs before the target is read.
   - first person: the camera follows the player's first-person 3D; its root's world rotation changes after the capture (between
     the transform delta and the next poll), so the angle shows at the next update's camera.
   The world camera changes at camera_out in update N+2, and CS's capture copies it.
4. **CS:** UpdatePlayer -> Present about 6 ms for a fresh render (rel-latency.md).

No other smoothing on mouse yaw: the agent passes `lookInputVec.x` through linearly (`fMouseHeadingSensitivity` and the X scale
are applied in `PlayerControls::ProcessEvent`'s scaling, AE 0x14079bb30). Third person's chase only limits fast turns (over
0.167 rad an update at 60, 0.33 at 30).

## 4. Measurements (latency-look, step's poll -> first Present that shows it, p50 ms)

| Run | to UpdatePlayer | to capture | to publish | to Present |
|---|---|---|---|---|
| cap 60, base (`look60-m0`) | 24.6 | 25.2 | 29.5 | **41.8** |
| cap 60, early poll (`look60-m1`) | 16.4 | 17.2 | 20.4 | **29.3** |
| cap 30, base (`look30-m0`) | 59.4 | 60.0 | 63.3 | **71.1** |
| cap 30, early poll (`look30-m1`) | 33.1 | 33.9 | 37.4 | **57.8** (p50; publish -> Present was 20 ms here vs 8 in base, a render-phase artifact under saturated CPUs; the engine part fell by 26 ms) |

Input event -> poll adds half an update on average in both (8.3 / 16.7 ms). Hops runs (`hops60c`, `hops-d3d11`, `hops-guest`): the
agent reads the step at update 1 and the camera moves at update 2 in 12 of 12 look steps and 12 of 12 angle steps in every mode.

## 5. Options, ranked

1. **CS render-side late look (rel-latency 5.2) with an exact latch.** Removes both engine updates and the update rate: about
   43 / 84 ms saved at cap 60 / 30. The latch is now pinned: a snapshot's camera contains the look input of the polls up to two
   before its Main::UpdatePlayer (the poll in update N-2's frame jobs; with the early poll, update N-1's). Third person's chase
   must be modelled (or the correction limited to what the chase allows), and first person follows the 3D root, not
   `data.angle.z`. Belongs in CS. Camera mods (SmoothCam, TDM, IFPV) change what the camera does with the heading; the residual
   monitor handles them.
2. **Early poll** (prototyped: `CS_LOOK_SAME_UPDATE=1`). Polls at `PlayerCharacter::Update`'s start (main thread) and the job skips
   it. Saves 12.5 ms (cap 60) and 26 ms (cap 30) of engine time, no visible change in the runs. Risks: input sinks (menus,
   PlayerControls handlers, Scaleform, CS's menu and Reflex's SimulationStart marker) run on the main thread inside the player
   update instead of on the serving thread late in the update; vanilla does the same inline poll when paused (Main::Update
   +0x50D), so the sinks are main-thread safe. Mods that hook `PollInputDevices` or the input event source see the same calls at
   another time; mods that write `lookInputVec` from a handler are unaffected. Fits a companion engine-fix mod (all renderers
   gain) better than CS, or CS for native only.
3. **Camera re-run before capture** (`CS_LOOK_SAME_UPDATE=2`). Does not help real input: third person's chase runs before the new
   target is read (look steps still show at update 2), and first person's 3D root is updated after the capture. It only caught the
   `angle:` writes in third person, and runs the chase, zoom lerps and collision twice an update. Rejected.
4. **Movement before the camera (true same-update in the engine).** Would need the player's movement controller step moved ahead of
   `PlayerCamera::Update`, the target refresh and chase reordered, and the first-person 3D updated before the camera: deep engine
   reorders across job threads, with animation and aim sync risks. Not recommended.

Recommendation: late look in CS (option 1), with the latch in section 3; the early poll as a companion-mod change (or a native
default after a wider test), worth 12-26 ms on its own and halving what late look has to predict.

## 6. Decided by the agent, to confirm

- E-1. The experiment is one diagnostic switch with bits (`CS_LOOK_SAME_UPDATE`), not a product setting. Why: product changes need
  the director's decision; bit 2 is rejected and can go.
- E-2. The look hops live in `StallProbe.cpp` (droppable with the probe). Why: a new file would need a reconfigure in every
  worktree.

## 7. Proposed decision-log entries

- "Engine fact: a look poll runs in the serving thread's Poll controls job after Main::UpdatePlayer; the player's movement
  controller turns it into yaw in the next update after PlayerCamera::Update; the camera shows it one update later (third person's
  chase, first person's 3D root). Late look's latch: the snapshot's camera holds input up to the poll two updates before."
- (if taken) "The input poll moves to the start of the player update (main thread); 12.5 / 26 ms less latency at cap 60 / 30."

## 8. Runs (stage rel-enginelat, run with the worktree's cs_test.py: the main checkout's switches.json lacks the new switch)

| Label | Config | Switch | Result |
|---|---|---|---|
| hops60, hops60b, hops60c | native-vulkan+latency-hops | probe | passed |
| hops60-m3b | native-vulkan+latency-hops | probe, 3 | passed |
| look60-m0 / -m1 | native-vulkan+latency-look | probe, 0 / 1 | passed |
| look30-m0 / -m1 | native-vulkan+latency-look+cap30 | probe, 0 / 1 | passed |
| hops-d3d11, hops-guest | d3d11 / guest + latency-hops | probe | passed |

Skipped: `native-d3d12-quick` (nothing in ORG, BasicRHI or the device), `guest+quick` (the shared change is probe- or switch-gated;
guest ran in hops-guest).

## 9. Open

- The writer of third person's `targetYaw` after the capture (a hook on `ThirdPersonState::UpdateRotation`, slot 0x0E, would name it).
- The first-person 3D root's update site (after the capture; the animation and node update of the frame jobs).
- Pitch was not measured (the probe reads yaw).
