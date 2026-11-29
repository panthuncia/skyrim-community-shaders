# Companion engine-fix mod: candidates

2026-11-29. Engine-side fixes found while measuring native mode's stalls and latency that do not belong in CS: they change game
logic or engine work that every renderer pays (decision 8 keeps game logic on the game thread and out of CS's render side). A
separate SKSE plugin could carry them and would help plain D3D11, guest and native alike.

Each candidate lists what it fixes, the evidence, the engine functions and addresses known so far, the proposed change, the
expected gain and the risk. Addresses are Skyrim AE 1.6.1170 unless an SE id is given; "AE n" / "SE n" are Address Library ids,
`0x14...` are AE image addresses from Ghidra (image base 0x140000000). Ids marked "AE only" have no SE id mapped yet.

Sources: [stall-attribution.md](stall-attribution.md), [rel-stall.md](rel-stall.md), [rel-enginelat.md](rel-enginelat.md),
[rel-judder.md](rel-judder.md), [decoupled-input-streaming.md](decoupled-input-streaming.md). Measurements come from the stall
probe (`CS_STALL_PROBE=1`, `tools/cs-test/stall.py`, `hops.py`, `judder.py`) on an /O2 build, quiet CPUs, RTX 5080.

## Summary

| # | Candidate | What it fixes | Gain (measured route) | Risk |
|---|---|---|---|---|
| 1 | Terrain LOD update off the main thread's wait | 17-48 ms update spikes while walking; plain D3D11's ~42 updates/s ceiling | 3-15 ms off each spike (a); the whole spike (b) | (a) low-medium, (b) high |
| 2 | Third-person camera collision ease-in | One-frame "body jumps back" flicker past thin obstacles | Removes the snap | low-medium (brief clipping) |
| 3 | Preload land vertices | 150-190 ms stalls on jumps and coc-free fast travel; fast walking that outruns the loader | About 8 ms per cell, 80-100 ms per 25-cell jump | medium |
| 4 | Spread cell attach/detach over updates | 12-19 ms per grid shift while walking | About 10 ms per shift | medium-high |
| 5 | Early input poll (now in CS) | One update of look-input lag | 12.5 ms at cap 60, 26 ms at cap 30 | low-medium |

Not worth fixing on the measured route: Papyrus, queued enables, task queues and IO all stayed under 6 ms per update.

## 1. Terrain LOD update off the main thread's wait

**Symptom.** The worst update gaps while walking (17-48 ms, 3-8 times per walk at cap 60 in native) are `WaitForJobTask #2` in
Main::Update. In plain D3D11 the same work costs 15 ms in the median update and holds the game at about 42 updates a second.

**Evidence** (rel-stall.md 3.1, stall-attribution.md 3):
- `WaitForJobTask #2` is Main::Update +0x8B3, `WaitForJobTask(0, 1)` when the serving thread runs frame jobs. It waits for event 1,
  set by `Job_JobListEnd` when the serving thread's first job list, **"Main update cells"**, finishes.
- That list holds TES animation, Water audio, Texture update (a no-op on AE), Combat manager and **Partial Terrain Manager Update**.
  The last one is the whole of #2 in every top gap.
- Partial Terrain Manager Update runs `BGSTerrainManager::Update` with the camera position on a worker. Inside it, **AE 31828 at
  +0x2F5** (one call per LOD node flagged 0x1000) does the node's level selection and LOD block attach/detach (AE 31835), then
  three LOD managers' updates. It takes 17-42 ms on 1-3 nodes, a few times per walk.
- Plain D3D11: the same AE 31828 call costs 15 ms in the median update (0.1 ms in guest and native). Suspected cause: D3D11's
  device lock contending with the immediate context while the LOD managers create buffers. Inferred from timing only.

**Known functions and addresses.**

| What | Where |
|---|---|
| Main::Update | SE 35565 / AE 36564 (0x140645ea0) |
| `WaitForJobTask #1` (event 0x18, the "TES animation" job) | Main::Update +0x2E7; under 1 ms |
| `WaitForJobTask #2` (event 1, end of "Main update cells") | Main::Update +0x8B3, calls AE 69516 |
| `WaitForFrameJobs` | Main::Update +0xAAD (AE 35409) |
| Serving thread job table | AE 0x142011920 (52 jobs in 7 lists); second list at AE 0x142011c00 |
| "TES animation" job | AE 0x1406d2420 |
| `BGSTerrainManager::Update` | AE 31802 (AE only) |
| Per-LOD-node update | AE 31828, called at +0x2A1, +0x2F5 (the cost) and +0x37E |
| LOD block attach/detach | AE 31835 (called at +0x260) |
| Other terrain calls inside the update | AE 31854 (+0x49), 31743 (+0x52), 31859 (+0x113), 31747 (+0x1F8), 31663 (+0x201), 31841 (+0x284), 31832 (+0x32E), 31915 (+0x398, 9-25 ms in one post-load gap), `NiAVObject::Update` (+0x35F) |
| The grid update's own call of the terrain manager | TES grid update (SE 13148 / AE 13288) +0xC0F |

**Proposed change.**
- (a) Move "Partial Terrain Manager Update" from "Main update cells" into a later job list, so `WaitForJobTask #2` no longer waits
  for it. It is then joined at `WaitForFrameJobs`, overlapping the late process lists, the scene cull and the draw. The LOD state
  still finishes before the draw reads it, which `WaitForFrameJobs` ensures.
- (b) Run the LOD node updates across several frames as a real background task with a hand-off at a frame boundary.

**Gain.** (a) 3-15 ms off the 20-48 ms spikes (3-5 ms in native, 6-18 ms in guest and D3D11). (b) the whole spike. Either would also
lift plain D3D11's 42/s ceiling.

**Risk.** (a) low-medium: job order (anything else in later lists that reads terrain LOD state must still see it finished).
(b) high: the LOD state is read by the cull and the draw; a cross-frame update needs a consistent snapshot of it.

**Open.** Confirm the D3D11 cause (device lock vs. buffer creation) with a stack sample in plain D3D11. Map SE ids for AE 31802,
31828, 31835.

## 2. Third-person camera collision ease-in

**Symptom.** While running past a thin obstacle (a tree trunk, branches), the player's body seems to flicker backwards for one frame
and recover. Reported by the user in movement tests.

**Evidence** (rel-judder.md 3-4, decision 280):
- Over walks in native (cap 60 and 30), guest and plain D3D11, no game position (location, 3D root, root bone, character controller,
  camera) ever stepped back, and the body was always drawn from the same update as its camera.
- A burst at a dead tree near (9100, -20370) caught it in all three cap-60 runs: the camera jumped 42 units toward the body in one
  update (camera step 58 vs. body 16), then eased out in steps of 4, 3, 2.5. The collision blend value read 0 in exactly those
  updates. 1.8 events per minute on that route, 0 on routes that passed the tree at another offset.

**Known functions and addresses.**

| What | Where |
|---|---|
| `ThirdPersonState::Update` | SE 49960 / AE 50896 (0x1408e7810) |
| Third person's translation update (the collision) | AE 0x1408e8640, called from `ThirdPersonState::Update` |
| `PlayerCamera::ApplyCameraCaster(position, true)` | called from 0x1408e8640: casts from the focus to the wanted camera position |
| Ease-out rate | float at AE 0x142017158 (`collisionPosValid += rate * frame time`) |
| Ease-out distance threshold | float at AE 0x142017170 |
| `UpdateDelayedParameters` (the yaw chase) | AE 0x1408e8ab0 |
| `PlayerCamera::Update` | SE 49852 / AE 50784 |

Behaviour: on a hit the camera moves to the hit point at once and stores it in `collisionPos` with `collisionPosValid` = 0. Without a
hit it blends from the stored point to the wanted position at the rate above while the two are farther apart than the threshold,
then sets `collisionPosValid` to FLT_MAX. A thin obstacle that crosses the boom for one update snaps the camera in and lets it out
over about 60 ms.

**Proposed change.** In 0x1408e8640, limit how fast a collision may pull the camera in: for example ease in at the same rate as the
ease-out, or require two consecutive hits before snapping. Keep the instant snap when the hit is close to the player (a wall right
behind them), keyed on the boom length.

**Gain.** Removes the one-frame snap and its recovery.

**Risk.** low-medium: the camera can clip into a thin obstacle for a frame or two. Camera mods that replace this function or the
caster (SmoothCam, True Directional Movement, Improved Camera) need to opt out; SmoothCam already smooths collision.

**Open.** Map SE addresses for 0x1408e8640 and the two floats.

## 3. Preload land vertices

**Symptom.** A setpos jump or fast travel without a loading screen stalls the game thread 150-190 ms; walking fast enough to outrun
the cell loader pays per cell.

**Evidence** (rel-stall.md 3.2): a 25-cell setpos jump took 150-190 ms on the game thread, of which **80-100 ms is synchronous land
vertex loading** (`TESObjectLAND::LoadVertices`, about 8 ms per cell not preloaded), 46-58 ms the whole-grid load and 13-36 ms the
detaches. While walking, land vertices are one of the per-cell attach parts (about 0.5-1 ms each).

**Known functions and addresses.**

| What | Where |
|---|---|
| TES grid update | SE 13148 / AE 13288 |
| Grid update on a cell change, from Main::UpdatePlayer | AE 36581 +0x201 |
| Load the whole grid (jumps) | AE 13362, called at AE 13288 +0x9A9 |
| Attach the entering cells | AE 13430, called at AE 13288 +0x9C5 |
| Load and place a cell | AE 13427, called at AE 13430 +0x105 |
| Land vertices (`TESObjectLAND::LoadVertices`) | AE 18747, called at AE 13427 +0x154 |
| Land | AE 18733, called at AE 13427 +0x1D5 |
| `TESWorldSpace::LoadCell` | AE 20460, called at AE 13427 +0x43 |
| Grid cell attach | AE 15962, called at AE 13427 +0x13A |
| Cell attach | AE 19063, called at AE 13430 +0x2BB |
| Cell node update | AE 70251, called at AE 13430 +0x2F4 |
| Cell detach (`GridCellArray::Detach`) | AE 19130, called at AE 15955 +0x3F |
| Cell loader flush | AE 18545, called at AE 13288 +0x6FD |

The grid shift itself is `GridCellArray::SetCenter`, a virtual call. The engine already queues the next row of cells ahead of the
player and shifts the grid only once the loader is idle, unless the player overshoots (decoupled-input-streaming.md 2.6).

**Proposed change.** Load the land vertices for cells the grid is about to attach in the cell loader's background step (or a
dedicated background task), so the attach finds them resident. Also worth trying: a larger `uExterior Cell Buffer:General` keeps
recently left cells loaded.

**Gain.** About 8 ms per cell, 80-100 ms per 25-cell jump.

**Risk.** medium: land data lifetime (the vertices must stay valid until the cell attaches, and be freed if it never does).

## 4. Spread cell attach and detach over updates

**Symptom.** Each walking grid shift costs the game thread 12-19 ms.

**Evidence** (rel-stall.md 3.2): "Attach the entering cells" 7-16 ms over 5 cells (TESWorldSpace::LoadCell 5 ms for 25 calls, the rest
per cell: land vertices, grid cell attach, cell attach, about 0.5-1 ms each), cell detach 2.5-4 ms for 5 cells, grass under 1 ms,
BGSTerrainManager under 1 ms. The cost is per cell, not per reference.

**Known functions and addresses.** As in candidate 3 (AE 13430, 13427, 15962, 19063, 70251, 19130; `GridCellArray::SetCenter`).
Grass add/remove: AE 15372 / 15375 (called at AE 13288 +0xB29 / +0xA8E).

**Proposed change.** Attach (and detach) one or two cells per update instead of the whole row at once.

**Gain.** About 10 ms per grid shift.

**Risk.** medium-high: scripts, AI, navmesh and quest logic may expect the grid to be whole after a shift; the order of attach
events changes.

## 5. Early input poll (implemented in CS; a companion version is optional)

**Symptom.** Look input reaches the camera two updates after it is polled.

**Evidence** (rel-enginelat.md, decision 276): the "Poll controls" frame job runs after Main::UpdatePlayer, so the input waits for the
next update (first update of lag). Then `PlayerCharacter::Update` builds the camera before the movement agent turns the look input into
yaw (second update of lag). Measured the same in native, guest and plain D3D11.

**Known functions and addresses.**

| What | Where |
|---|---|
| "Poll controls" job thunk | SE 38135 / AE 39091 (0x1406d3490) |
| Its body | SE 35575 / AE 36578 (0x140647410); tail jump to `PollInputDevices` at +0x23 |
| `BSInputDeviceManager::PollInputDevices` | SE 67315 / AE 68617 |
| `BSWin32MouseDevice::Poll` (GetDeviceState call at SE +0x5F / AE +0x74) | SE 67491 / AE 68802 |
| `PlayerControls::ProcessEvent` (writes `lookInputVec`) | AE 42338 (0x14079a970); its scaling AE 0x14079bb30 |
| `PlayerCharacter::Update` | SE 39375 / AE 40447 (vtable slot 0xAD) |
| Camera helper at its end | SE 39377 / AE 40449 (0x140733d10), calls `PlayerCamera::Update` |
| `MovementHandlerAgentPlayerControls` (look -> rotation speed) | vtable [1] slot 2: SE 0x1406fba80, AE 0x140791120 |
| Vanilla's inline poll when paused | Main::Update +0x50D |

**Status.** Camera Latency Fix (decision 281) does this in CS for every mode: input is polled at the start of `PlayerCharacter::Update`
and the job skips its poll, one poll per update. It saves 12.5 ms at cap 60 and 26 ms at cap 30. A companion mod would only matter for
users without CS; if one carries it, the two must not both poll (detect each other, or leave it to CS).

The second update of lag (camera built before the movement agent applies the look input) is not practical to fix in the engine: the
movement controller step, the third-person target refresh and chase, and the first-person 3D update would all have to move ahead of
`PlayerCamera::Update` across job threads. CS's render-side late look covers it in native.

## Engine budgets worth exposing (no code change)

From decoupled-input-streaming.md 2.6 (string search in the binary): `iPostProcessMilliseconds:BackgroundLoad` (IO finishing work per
update), `iPostProcessMillisecondsLoadingQueuedPriority:BackgroundLoad`, `fUpdateBudgetMS:Papyrus` (Papyrus VM update, AE 53929),
`fMaxTime:HAVOK`, `fMaxTimeComplex:HAVOK`, `uGridsToLoad:General`, `uExterior Cell Buffer:General`, `uInterior Cell Buffer:General`.
None was a measured stall on this route; they are tuning advice, not defaults to change.

## What a companion mod should not do

- Skip Main::Update's join of the frame jobs, or reorder the player's movement ahead of the camera across job threads: both change
  engine invariants that scripts, AI and animation rely on (rel-enginelat.md options 3-4, decoupled-input-streaming.md 4.4).
- Smooth the camera only where it is drawn: the game's own camera would disagree with what is shown (decision 8; rel-judder.md 5).
