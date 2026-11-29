# Game-thread and render-thread stalls while walking: attribution and fixes

2026-11-28. Summary of the rel-stall and rel-stall2 measurements. The full lead notes, run list and probe description are in
[rel-stall.md](rel-stall.md). The design study this measures against is
[decoupled-input-streaming.md](decoupled-input-streaming.md).

## 1. How it was measured

- **Build:** optimized (/O2, Dev-Fast preset, `build/Opt`) with Tracy. All runs on quiet CPUs (`result.json` `cpu_load`).
- **Probe:** `CS_STALL_PROBE=1` (off by default). Per game update: CS's parts and any CS step of 4 ms or more by name
  (`cs_slow`), the engine's call sites in Main::Update and the TES grid update (with call counts for per-cell parts), and
  every serving-thread frame job (52 jobs in 7 lists, each swapped for a timed thunk). Per Present: the native render half's
  parts (park, reflex, adopt, begin, record, pace, interface, end). `tools/cs-test/stall.py <run>` splits a run at loads and
  marks and prints the tables.
- **Walk:** the `route <signal>:x,y;...` test command walks a fixed route: 32.3-32.45k units through 11 exterior cells in every
  mode (config `stall-walk`). Plus coc Whiterun, coc WhiterunDragonsreach (a stand-in for a door) and a coc back.
- **Modes:** native Vulkan at cap 60 and cap 30, guest, plain D3D11. The lab display is 170 Hz, so guest ran at 57/s; plain
  D3D11 holds about 42/s whatever the limit.

## 2. Results (walk segment, ms)

| Mode | Update gaps p50 / p99 / p99.9 / max | >50 / >100 / >250 | Render gaps p50 / p99 / max | Drawn snapshot age p50 / p99 / max |
|---|---|---|---|---|
| native cap 60 (2 runs) | 16.6 / 18.1 / 30.9 / 34-38 | 0 / 0 / 0 | 5.4 / 12.2 / 36-46 | 13.8 / 23.8 / 45-51 |
| native cap 30 (2 runs) | 33.3 / 35 / 38 / 41-43 | 0 / 0 / 0 | 5.3 / 8.3 / 35 | 22.3 / 39 / 69 |
| guest 57/s | 17.6 / 18.6 / 22.2 / 44.7 | 0 / 0 / 0 | 17.6 / 22.7 / 54 | 3.1 / 8.4 / 43 |
| guest 42.5/s (2 runs) | 23.5 / 24.3 / 26 / 27 | 0 / 0 / 0 | 23.5 / 28.3 / 35 | 2.7 / 7 / 10 |
| plain D3D11 (2 runs) | 23.5 / 29-37 / 38-49 / 38-53 | 0-1 / 0 / 0 | about the same | n/a |

Loads: coc Whiterun 3.2 s, Dragonsreach 0.8-1.0 s, coc back 0.5 s.

- No mode has a gap over 100 ms while walking on quiet CPUs.
- Native's render thread keeps presenting through game stalls: a setpos jump took 160-208 ms on the game thread while render
  gaps stayed at 43 ms or less.
- The earlier 400-730 ms `cs.main_tick` gaps were the test's own coc commands, which run inside the main tick. Not stalls.
- The steady problem is the update rate, not stalls: native draws a camera 14 ms old at the median at cap 60 and 22 ms at cap
  30, on every frame.

## 3. Attribution

### Engine (game thread)

| Stall | Cost | What it is |
|---|---|---|
| `WaitForJobTask #2` | 17-48 ms, 3-8 times per walk | Main::Update waits for the first job list, "Main update cells". The cost is its **Partial Terrain Manager Update** job: `BGSTerrainManager::Update` -> AE 31828, the per-LOD-node level and block update. In plain D3D11 the same call costs 15 ms in the median update (0.1 ms in guest and native), which holds D3D11 at about 42/s; the D3D11 device lock is suspected, inferred from timing only. |
| `WaitForJobTask #1` | < 1 ms | The "TES animation" job (event 0x18). |
| `WaitForFrameJobs` | 2-10 ms | IO, the shadow culling wait, cell animations. Papyrus, queued enables and task queues stay under 2 ms. Guest's "Poll controls" 13-18 ms is CS's own Reflex limiter sleep. |
| TES grid shift (walking) | 12-19 ms per shift | Per cell, not per reference: 5 cells attached at about 1 ms each, 5 detached at 0.5-0.8 ms each. The study's "grid shift" sites (AE 13440) only set land LOD blend flags. |
| Jump (setpos, fast travel without a load screen) | 150-190 ms | 80-100 ms of it is synchronous land vertex loading (AE 18747), about 8 ms per cell. |

### CS (game thread)

| Spike | Cost | What it is |
|---|---|---|
| DCLF frame start in SetupSunAndSky | 4-15 ms per attach | DCLF's scene install of newly attached cells; this is the 13-20 ms `cs.game_frame` spike. |
| Snapshot retire queue, engine lane | 4-17 ms walking, 30-77 ms in the update after each coc | Releasing engine objects that retired snapshots named, on the main thread at MainTick. |
| Feature captures | 4-8 ms, once or twice per run | Capture-time spikes. |

### CS (render thread)

The 40-70 ms render gaps while walking are `record` 20-44 ms plus a blocked Present 30-53 ms, at revisions that rebuild SSGI
history (97 MB each). The cause is a bug: `Snapshot/Publication.cpp` added `Event::Teleport` whenever the player's cell id
changed, so every exterior cell crossing made `HistoryBreak()` true and reset the SSGI, Physical Sky and TAA/upscaler histories
(`State::ShouldResetHistory`).

## 4. Recommendation

### In CS

1. **An exterior cell crossing is not a teleport.** Removes the render spikes and the visible history resets. Low risk. Done
   right after this note (decision log).
2. **DCLF's attach-time install** (10-15 ms per spike): move it to a worker job or spread it over updates. Under investigation.
3. **The retire queue's engine lane** (30-77 ms after loads): move to a worker if engine destructors allow it, otherwise budget
   it per update. Under investigation.
4. **Late look and motion smoothing** fix the steady choppiness, since update gaps are flat. The render thread should draw with
   the newest possible camera. Under investigation (the decoupled-input-streaming plan, phase 1).

### In a companion engine-fix mod (helps every renderer)

| Candidate | Expected gain | Risk |
|---|---|---|
| Move Partial Terrain Manager Update out of "Main update cells" so WaitForJobTask #2 does not wait on it; it overlaps the late update and the draw | 3-15 ms off the 20-48 ms spikes; lifts plain D3D11's ~42/s ceiling | low to medium |
| A fully background LOD update | removes the terrain spike | high |
| Preload land vertices for neighbouring cells | about 8 ms per cell on jumps and fast travel without a load screen | medium |
| Spread cell attach and detach over several updates | about 10 ms per grid shift | medium to high |

### Open

- No real door activation (the Dragonsreach coc stood in), no saturated-CPU repeats.
- The plain D3D11 terrain cost's cause is inferred from timing only.
