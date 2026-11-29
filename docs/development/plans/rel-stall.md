# rel-stall: what stalls the game update, and what CS should do about it

Lead `rel-stall2` (took over from `rel-stall`), round `rel`, branch `rel/stall`, stage `rel-stall`. Phase 0 of
[decoupled-input-streaming.md](decoupled-input-streaming.md). Measured with an optimized build (/O2, the Dev-Fast preset in
`build/Opt`, Tracy compiled in but not connected), RTX 5080, Ryzen 7 9800X3D, quiet CPUs (`cpu_load.saturated_s` 0 in every run
quoted). AE 1.6.1170 only (the probe's engine sites are AE-only).

## 1. The tools

- **`CS_STALL_PROBE=1`** (diagnostic, off by default; `StallProbe.h`). Each game update gets one record: its length, CS's parts
  (`cs.capture`, `cs.game_frame`, `cs.pace_wait`, `cs.main_tick`), the engine's timed call sites (EngineZones' `Role::Update` rows),
  every serving-thread frame job (`job <list>: <name>`), call counts for per-cell parts (`#<site>` columns), CS's steps of 4 ms or
  more (`cs_slow`: `StallProbe::SlowScope` around the capture's parts, each main-tick callback, each GameThread task, the game
  frame's parts and the scene prepare's parts) and the test marks given since the last update (`mark`). Each Present gets one
  record with the native render half's parts (`r.park`, `r.reflex`, `r.adopt`, `r.begin`, `r.record`, `r.pace`, `r.interface`,
  `r.end` up to the Present). Tables go to the run folder at exit (`stall-updates.csv`, `stall-renders.csv`).
- **Frame jobs** are timed by swapping each job's function in the serving thread's job lists (`EngineZones.cpp`, `Jobs`) for a
  timed thunk, once, at the first update's end. The names come from the static job table (AE 0x142011920). 52 jobs in 7 lists.
- **`tools/cs-test/stall.py <run>`**: per segment (split at loads and at test marks, so the walk is the `walk-start` segment):
  update gaps, render gaps, snapshot age, the top update gaps with their parts and CS steps, the top render gaps with their render
  parts and the update that ran meanwhile, mean parts behind gaps of 50 ms or more, and each load's length.
- **`route <signal>:x,y;x,y;...`** test command: the player runs on the game's auto-move, steering at each point, then gives the
  signal. It replaces the previous lead's `run` (frame-counted turns, so the path depended on the render rate; the cap-60 native
  run got stuck on a rock after 3.6k units). A stuck check steps right for a second. Paths in the runs below: 32,300 to 32,450
  units through 11 cells in every mode (one run 33,259 after a step around).
- **`stall-walk` config**: the pinned scene, a setpos to (22997, -27309), 600 updates to settle, the route to (-5997, -12870) via
  (1300, -16900), then coc Whiterun, coc WhiterunDragonsreach, coc Whiterun.

Decided by the agent, to confirm: the runs used a copy of `tools/cs-test` with this branch's `switches.json` and config (the main
checkout's cs-test rejects `CS_STALL_PROBE` and has no `stall-walk`). Merging this branch removes the need.

## 2. Results (walk segment only; ms)

Update gaps: p50 / p99 / p99.9 / max [over 50, 100, 250]. Snapshot age: Present time minus the drawn snapshot's publish.

| Mode | Run | Update gaps | Render gaps | Snapshot age p50 / p99 / max |
|---|---|---|---|---|
| native-vulkan cap 60 | a | 16.6 / 18.1 / 30.8 / 34.4 [0,0,0] | 5.4 / 12.1 / 23.6 / 35.9 [0,0,0] | 13.8 / 23.9 / 45.2 |
| native-vulkan cap 60 | b | 16.6 / 18.1 / 30.9 / 38.5 [0,0,0] | 5.4 / 12.3 / 23.5 / 46.4 [0,0,0] | 13.8 / 23.7 / 51.2 |
| native-vulkan cap 60 | c | 16.6 / 18.0 / 45.7 / 60.9 [1,0,0] | 6.0 / 23.8 / 41.1 / 63.0 [2,0,0] | 15.5 / 33.8 / 69.7 |
| native-vulkan cap 60 | e | 16.6 / 18.2 / 35.6 / 55.4 [1,0,0] | 12.7 / 39.7 / 49.2 / 71.3 [2,0,0] | 20.7 / 52.8 / 73.3 |
| native-vulkan cap 30 | a | 33.3 / 35.1 / 38.4 / 43.4 [0,0,0] | 5.3 / 8.4 / 26.4 / 35.0 [0,0,0] | 22.3 / 39.1 / 69.3 |
| native-vulkan cap 30 | e | 33.3 / 34.9 / 37.6 / 40.6 [0,0,0] | 5.3 / 8.2 / 23.9 / 34.8 [0,0,0] | 22.3 / 39.0 / 69.2 |
| guest, limit 57/s | e | 17.6 / 18.6 / 22.2 / 44.7 [0,0,0] | 17.6 / 22.7 / 29.1 / 54.3 [1,0,0] | 3.1 / 8.4 / 43.3 |
| guest, limit 42.5/s | b | 23.5 / 24.3 / 25.9 / 26.5 [0,0,0] | 23.5 / 28.3 / 33.5 / 34.6 [0,0,0] | 2.6 / 6.9 / 10.4 |
| guest, limit 42.5/s | c | 23.5 / 24.3 / 26.8 / 27.1 [0,0,0] | 23.5 / 28.2 / 34.3 / 34.8 [0,0,0] | 2.7 / 7.0 / 8.3 |
| guest, uncapped | e2 | 5.7 / 8.6 / 12.2 / 17.9 [0,0,0] | 5.7 / 8.8 / 12.6 / 13.8 [0,0,0] | 4.8 / 5.8 / 9.9 |
| d3d11 (about 42/s) | a | 23.5 / 28.8 / 37.6 / 38.0 [0,0,0] | 23.5 / 31.6 / 38.5 / 41.5 [0,0,0] | (no snapshots) |
| d3d11 (about 42/s) | e | 23.9 / 37.2 / 49.3 / 53.3 [1,0,0] | 23.9 / 39.7 / 49.4 / 52.3 [1,0,0] | (no snapshots) |

Native runs c and e were taken with another process using up to 7.7 CPUs (a and b: 4.5); their render gaps are worse (section 4).
The lab display is 170 Hz, so the limiter's divisors give 170, 85, 57 and 42.5; 60 is not available to guest. Plain D3D11 holds
about 42 updates a second with any limit (section 3.1, the terrain job). Loads (last update before to first after): coc Whiterun
3.2 s (native) / 3.15 s (guest), coc Dragonsreach 0.8 / 1.0 s, coc back 0.5 / 0.5 s; d3d11 runs no update during a load screen,
so the probe cannot split them there.

Conclusion on the steady walk: **on quiet CPUs no mode has an update gap over 100 ms while walking**, and native's render thread
keeps presenting through every game stall (render gaps never follow update gaps; the worst update gaps, 178-208 ms at the setpos,
showed render gaps of at most 43 ms). The large gaps in the previous lead's runs were the setpos teleport, the coc loads (run as
game-thread tasks inside the main tick, which counted as `cs.main_tick`: 0.6-4 s) and saturated CPUs.

## 3. Attributions

### 3.1 The engine's waits (task 1)

- **`WaitForJobTask #1`** (Main::Update +0x2E7, `WaitForJobTask(0, 0x18)`) waits for event 0x18 of stage set 0, set at the end
  of the **"TES animation"** job (AE 0x1406d2420): the per-cell animated objects (job list 7, `TES` + 0x78 cells and the sky cell).
  Under 1 ms in every walk.
- **`WaitForJobTask #2`** (+0x8B3, `WaitForJobTask(0, 1)` when the serving thread runs frame jobs) waits for event 1, set by
  `Job_JobListEnd` when the serving thread's first list, **"Main update cells"**, finishes: TES animation, Water audio, Texture
  update (a no-op on AE), Combat manager and **Partial Terrain Manager Update**. The last one is the whole of #2 in every top gap:
  `BGSTerrainManager::Update` with the camera position on a worker. Inside it, **AE 31828 at +0x2F5** (one call per LOD node
  flagged 0x1000: the node's level selection and LOD block attach/detach in AE 31835, then three LOD managers' updates) takes
  17-42 ms on 1-3 nodes, a few times per walk. Native cap 60 walks: #2 over 20 ms 3-8 times per walk.
- **Plain D3D11**: the same AE 31828 call takes **15 ms in the median update** (0.1 ms in guest and native) and paces D3D11 to
  42 updates a second. Guest and native go through DXVK; this looks like D3D11's device lock contending with the immediate
  context while the LOD managers create buffers (not confirmed).
- **`WaitForFrameJobs`** (+0xAAD) joins the last lists. In the walks it is 2-10 ms. Its biggest jobs: "IO" (2-6 ms when a cell
  attaches), "Wait For Shadow Culling" and "Cell animations" (1-4 ms each), "Post process" (under 2 ms; Papyrus and the queued
  enables inside it stayed under 1 ms on this route), and in guest **"Poll controls"** 13-18 ms, which is CS's Reflex frame-limit
  sleep in the input dispatch (`BSInputDeviceManager_PollInputDevices`), not engine work.

### 3.2 The TES grid update (task 2)

The study's "Grid shift" sites called AE 13440, which only sets the land LOD blend flags; they are replaced. The grid shift is
`GridCellArray::SetCenter`, a virtual call (detaches timed in `GridCellArray::Detach`), then AE 13430 attaches the entering cells
and AE 13362 loads the whole grid on a jump.

- **Walking**, a grid shift costs 12-19 ms: "Attach the entering cells" 7-16 ms over 5 cells (TESWorldSpace::LoadCell 5 ms for 25
  calls, the rest per cell: land vertices, grid cell attach AE 15962, cell attach AE 19063, each about 0.5-1 ms), cell detach
  2.5-4 ms for 5 cells, grass under 1 ms, BGSTerrainManager under 1 ms. Per cell, not per reference.
- **A setpos jump** (25 cells): 150-190 ms, of which **land vertices (AE 18747) 80-100 ms** (8 ms per cell not preloaded: the
  synchronous `TESObjectLAND::LoadVertices`), the whole-grid load 46-58 ms, detaches 13-36 ms.

### 3.3 CS's own spikes (task 3)

- **DCLF's frame start in SetupSunAndSky** (scene prepare, the ticket) **4-15 ms, 11-19 times per run** (over 4 ms; most at the setpos, the cocs and some cell
  crossings): the scene install on a cell attach. It is the 13-20 ms `cs.game_frame` spike (with shadow casters 4-5 ms); the
  previous lead's single 34 ms one was most likely the same, under CPU load. Over 10 ms only right after the setpos and the cocs
  (0-2 times inside a walk).
- **The snapshot retire queue's engine lane** (`Retire::DrainEngine` in the main tick): 4-17 ms several times per walk, **30-77 ms
  in the update after each coc**. It lets go of the snapshots' and DCLF's engine references on the main thread, so the engine's
  frees of detached cells' 3D land in one update.
- Feature captures: 4-8 ms once or twice per run (the address is in the log's `slow capture: feature` line).
- The previous lead's 400-730 ms `cs.main_tick` (d3d11, saturated runs) were the test's own coc commands, which run as
  GameThread tasks in the main tick. Not a CS cost.

### 3.4 Render-thread stalls (task 4)

- Render gaps during the walk come from **`record` 20-44 ms and `end` (Present) 30-53 ms** in the same few frames, at the
  revision that adopts new **SSGI history versions** (10 per walk, 97 MB each time) and records every segment again for all
  four slots.
- The cause is **`Snapshot::HistoryBreak()`**: `CaptureCore` adds `Event::Teleport` whenever the player's cell changes, so every
  exterior cell crossing is a history break. It resets SSGI's history (new versions, born zero), Physical Sky's, and the global
  history reset in `State.cpp:464` (TAA and the upscalers).
- Mean render parts in a walk: pace 3.6 ms (GPU), record 1.0-1.2 ms, end 0.5-1.3 ms, adopt 0.15 ms. No park during the walk;
  after a coc, parks of 1-4 ms average for a few seconds.

## 4. Recommendations (task 6)

### 4.1 CS

1. **Stop calling a cell crossing a teleport** (`Publication.cpp`, `cellChanged`): keep it for worldspace or interior changes and
   real jumps (distance). Removes the 10 history resets per walk: the render gaps of 40-70 ms (record and Present) and a TAA,
   upscaler and SSGI history loss at each crossing that users would see as a blur or a flash. Expected gain: render gap max from
   about 50-70 ms to about 25 ms in native walks (the a/b runs without contention already show 36-46 ms max). Low risk.
2. **DCLF's scene install on a cell attach** (6-15 ms in the game half): move the install's heavy part off the game thread or
   spread it. Gain: the 13-20 ms `cs.game_frame` spikes, which are the second-largest native update spikes after the terrain job.
3. **Budget the retire queue's engine lane**: let go of a bounded number of references per update (or by time). Gain: the 30-77 ms
   post-load update and the 4-17 ms walk spikes become a few ms spread over updates. Risk: engine memory held a few updates
   longer.
4. **Late look and motion smoothing** (decoupled-input-streaming plan): the right fix for steady choppiness. On quiet CPUs the
   update gaps are flat (p99 18 ms at cap 60, 35 ms at cap 30) while snapshot age is 14 ms p50 / 24 ms p99 at cap 60 and 22 / 39
   ms at cap 30, and the camera repeats on 2-6 renders per update. Stalls are not what users feel while walking; the update rate
   is. Late look removes the rotation judder at any cap; motion smoothing the translation.

### 4.2 A companion engine-fix SKSE mod (helps every renderer)

Ranked by gain on this route:

1. **Terrain LOD update off the main thread's wait** (Partial Terrain Manager Update in "Main update cells"; AE 31828). Option
   (a): move the job into a later list so `WaitForJobTask #2` does not wait for it (it is then joined at WaitForFrameJobs, which
   overlaps it with the late process lists, the cull and the draw: 3-5 ms in native, 6-18 ms in guest/D3D11). Option (b): run
   the LOD node updates across frames as a real background task. Gain (a): 3-15 ms off the 20-48 ms spikes; (b): the whole
   spike. Risk (a) low-medium (job order: the LOD must still finish before the draw reads it, which WaitForFrameJobs ensures);
   (b) high (LOD state read by the cull). In plain D3D11 (a) or (b) would also lift the 42/s ceiling found here.
2. **Preload land vertices** for the cells the grid will attach (or load them in the cell loader's background step): the setpos,
   coc-free jumps and fast walking that outruns the loader pay 8 ms per cell (80-100 ms for a 25-cell jump). Risk medium (land
   data lifetime).
3. **Spread cell attach/detach over updates** (one or two cells a frame). Walking cost is 12-19 ms per shift today; gain about
   10 ms per shift. Risk medium-high (scripts and AI expect the grid whole).
4. Nothing to fix in Papyrus, queued enables or IO on this route: all under 6 ms.

## 5. Open items

- One door activation was not measured; the coc into Dragonsreach stands in for it.
- Saturated-CPU behaviour (the previous lead's 140 ms `WaitForFrameJobs` gaps) was not repeated; every run here was quiet.
- The D3D11 terrain cost (3.1) is inferred from timing only.
- The feature-capture spike's function is named only by address in the log.

## 6. Commits

Branch `rel/stall` (one commit after squashing): the probe (`StallProbe.*`, EngineZones' update sites and frame-job thunks, the
render parts in `RenderThread.cpp`, the slow scopes), the `route` command, the `stall-walk` config, `stall.py`, the switch and
these notes. Runs: `C:\Modding\CS-AB\runs\1128-19*-rel-stall2-*` and `1128-20*-rel-stall2-*`.
