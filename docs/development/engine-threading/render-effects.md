# Engine threading map: render-side state that game code writes

Mapper: map-render (re-readwindow round, 2026-11-29). Area: lights and shadows, sky, weather, precipitation and clouds, water,
particles, effect shaders and hit effects, decals and blood, grass, ImageSpace modifiers, the camera, the UI inputs, and the
`BSGraphics` state the game thread changes. Read-only study: Ghidra over HTTP (AE 1.6.1170 and SE 1.5.97 programs), CS source at
`org_integration` d1c48b7c6, and the existing docs. No code changed.

Conventions:

- Ids are address-library ids, written SE / AE. Addresses are AE unless marked SE.
- **Verified** means seen in a Ghidra decompile or disassembly in this round (or in a named earlier doc that says verified).
  **Inferred** says what it rests on.
- "Event N" is a job stage event: `SetJobTaskEvent(N)` (SE 68165 / AE 69514) sets it, `WaitForJobTask(1, N)` (AE 0x140cfd410)
  waits for it.
- "The render-unsafe mask" is the global AE 0x14319aec0 (AE id 404075). Section 2 says what it means.

(Work in progress: sections are filled as findings are verified.)

## 1. Summary

(filled at the end)

## 2. The lockstep the engine relies on: job stages and the render-unsafe mask

### 2.1 The frame job table (verified, both runtimes)

The serving thread runs one static table of `{function, name}` pairs per update: AE 0x142011970.., SE 0x141dee210... The SE and
AE tables have the same entries in the same order. `JobListEnd` entries close each list; each one waits for a stage event. The
lists in this area, in order (AE function addresses, SE in brackets):

| List (closing wait) | Jobs | Relevance here |
|---|---|---|
| "Main render scene" (ends `WaitForJobTask(1, 6)`, or 8 when `UI` reports a freeze menu: AE 0x1406d2e80) | **Wait For Shadow Culling** 0x1406d2800 [SE 0x140640130] = `WaitForJobTask(1, 5)`; Shadow Culling sync; **Cell animations** 0x1406d29d0 [0x140640300]; Ragdoll post physics; World update sync; Reset Low list helper; Low messages; VM render-safe; **IO** 0x1406d3060 [0x140640970] | Cell animations write controller transforms, effect falloff and base colour while the engine renders (skyrim-engine-notes "Where the engine imports the world") |
| post-world (ends `WaitForJobTask(1, 7)`: AE 0x1406d3640 [SE 0x140640e90]) | Garbage; Ref movement; Path update; Bounds manager; Avoidance manager; Sleep manager; AI sync; Havok reset; Havok sync; **Post swap** 0x1406d3160 [0x140640a70] (music and sound update only: AE 0x140644270); **Particles** 0x1406d31a0 [0x140640ab0]; Pathing and nav-mesh | Particles: the particle system manager and the temporary effects' 3D |
| post-first-person (ends `WaitForJobTask(1, 8)` then `(1, 9)`: AE 0x1406d3660 [SE 0x140640eb0]) | **Non render-safe AI** 0x1406d3210 [0x140640b20]; Anim SG sync; **Animated cell object update** 0x1406d3770 [0x140640fc0]; Cell update sync; **Post process** 0x1406d34b0 [0x140640db0]; **Poll controls** 0x1406d3490 [0x140640d90] | actor 3D and the task-queue drain; input poll |
| post-render (no closing wait; `End signal/sync`) | **Face morphing** 0x1406d36b0 [0x140640f00]; **Sky** 0x1406d3180 [0x140640a90]; **Shared particles** 0x1406d3720 [0x140640f70]; **Update grass** 0x1406d3730 [0x140640f80]; End signal/sync; **Post reset** 0x1406d3750 [0x140640fa0] | sky, weather, precipitation, shared particles, grass fade, master particle creation |

So in the engine the frame is a pipeline: the serving thread's lists wait for DrawFrame's stage events (S1 in
[render-side-effects.md](../plans/render-side-effects.md)): 5 after shadow caster culling, 6 after the world draw, 7 after the
first-person draw, 8 after the interface, 9 after `Renderer::Unlock`. Each list mutates only what that render stage has finished
reading. `Main::Update` (SE 35565 / AE 36564) joins everything at `WaitForFrameJobs` (SE 34554 / AE 35409, at +0xAAD) after
`Main::DrawFrame` (+0xA97).

### 2.2 The render-unsafe mask (verified, AE)

- Global AE 0x14319aec0 (id 404075): a bit set of threads. Each thread's bit is allocated lazily in its TLS block at `+0x688`
  (`1 << ++counter`, counter at AE 0x142013ae0).
- `TaskQueueInterface::ShouldUseTaskQueue` (AE 0x1406d1ee0; a second copy at 0x1406d1f00) returns true when job lists are running
  (`FUN_1405fc020(1)`) and **any other thread's bit is set** (`(mask & ~myBit) != 0`). True means "defer this scene-graph
  edit to the task queue". Around 130 call sites (attach into live parents, Havok add/remove, `AIProcess::Update3DModel`).
- Setters: `Main::Update` sets the main thread's bit at its start (AE 39034 with 1). `RenderPlayerView` clears it after the
  world draw (39034 with 0; SE 38080). The helper is `FUN_1406d1f90(bool)` (AE): set or clear this thread's bit, atomically.
- **Non render-safe AI** (AE 0x1406d3210) takes its own bit, signals event 0x13, runs job list 9 (ProcessLists' actor 3D work,
  `FUN_140771220`), then the player's 3D (`FUN_1407394b0(player)`, `FUN_14070e250(player+0xF8)`), signals 0x17, restores its bit,
  calls `Main::PostAIJobUpdate`, signals 0x14, and restores again.
- **Post process** (AE 0x1406d34b0) waits for 0x14, takes its own bit, drains the task queue (`FUN_1406479e0`:
  `TaskQueueInterface` drains AE 0x140654710 / 0x140654880 and `BSTaskPool`), restores its bit, runs the VM's list 1, signals 0x16.

Meaning: a bit in the mask says "this thread is changing the scene graph, or the renderer is reading it, so no one else may change
it directly". While the main thread holds its bit (from the update's start to the end of the world draw), job threads queue their
3D edits instead of making them. "Non render-safe AI" is the actor 3D update that may run only once the world draw is done; it
holds the mask itself so that other jobs defer to it. **This is the engine's lockstep between game updates and rendering: the
heavy actor 3D work is scheduled after the render stage reads the scene, inside the same frame, and the main thread joins it before
its next update.**

What native does today: DrawFrame is not called on routed updates. CS signals events 5-9 and clears the main thread's bit on the
game thread right after its game half (`SideEffects::AfterRenderHalf`, decision 14; handoff section 3 step 5). The render thread
reads only the snapshot. So in native the stage jobs already run as soon as the capture is taken, not when the GPU work is
recorded. The coupling that remains is that `Main::Update` still joins all frame jobs (including list 9's actor work and the
post-render list) before the next update starts, so the main thread's rate is the slowest of: its own work, the actor 3D jobs,
and CS's game half.
