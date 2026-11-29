# rel-install: the game-thread spikes CS adds while walking

Lead `rel-install`, round `rel`, branch `rel/install`, stage `rel-install`. Follows [stall-attribution.md](stall-attribution.md)
items 2 and 3. All numbers from an optimized build (/O2, the Dev-Fast preset in `build/Opt`, Tracy compiled in, not connected),
`native-vulkan+stall-walk` with `CS_STALL_PROBE=1`, quiet CPUs (`cpu_load.saturated_s` 0 in every run quoted).

## 1. What the spikes were

The probe got finer parts (`StallProbe::SlowScope` takes a threshold; DCLF's game-half parts and each shading field record from
1 ms) and the retire queue's engine lane times each entry's release by type and each engine object's last release by its RTTI
type (`retire entries`, `retire engine last refs` in `cs_slow`).

### A. DCLF's "install" (the `cs.game_frame` spike)

It was not the scene install. In the before run (`rel-install-walk-before2`) the whole DCLF ticket was 21.7 ms at worst while
walking and 10.5 ms after coc Whiterun, and almost all of it was `dclf: frame value inputs`, inside it the **shading field
capture**, and inside that the **landscape seams** field (`Features/Landscape/LandscapeSeams.cpp`): 4-11 ms when cells attach
(3.8-10.9 ms walking, 4.2-5.6 ms after a coc). Every other part (hand over, claims, frame requests, draw families, the
sampling kick) stays under 2 ms walking.

The seams field read no scene graph of note: it looks up the seams fix's resources per new land quad (a locked map lookup) and
then imported each quad's textures **inline** with `GpuTextures::ResolveFollowingWindow`. An import waits on DXVK's CS thread
and the driver (GpuTextures.h says so), about 20-25 us per view, ~10 views per quad, 20 quads per grid shift.

Engine state read or written per part (the parts over 1 ms in any run):

| Part | Reads/writes | Where it can run |
|---|---|---|
| landscape seams: quad lookup | CS data (the seams fix's map, locked) | anywhere |
| landscape seams: texture imports | D3D11 views -> BasicRHI imports (DXVK) | the import thread (`GpuTextures::Request`) |
| switch catch-ups (2-6 ms, first update after a coc) | writes engine switch nodes (`UpdateDownwardPass`) | game thread only |
| frame-start registered pools, sampling kick (1-2 ms) | CS data | already cheap |

### B. The retire queue's engine lane

Everything in the 30-77 ms post-coc drains and the 4-17 ms walking drains was **DCLF's retired batches**
(`EngineReleases::PushRetired`): the pins of detached cells. Two shapes:

- a batch's owners held **event batches** whose events held every pin of a cell's attach capture, so one owner's release
  tore down a cell (tens of ms);
- a detached cell's **root node** whose children were no longer pinned: its one last release frees the whole subtree
  (18 ms per entry after a coc).

The engine objects whose last reference CS drops are scene graph nodes and geometry: `BSFadeNode` (1,964 in one post-coc
drain), `BSLeafAnimNode`, `NiNode`, with their geometry, properties and collision.

Destructors (Ghidra, AE 1.6.1170):

- `BSTriShape` dtor (0x140d2dba0) releases its renderer data through the renderer's interface (`[0x143274040]` vfunc 0x28),
  then `BSGeometry` (0x140d37b80): skin instance and properties, then `NiAVObject` (0x140d1bed0).
- `NiAVObject` dtor calls the collision object's `SetSceneObject(null)` and releases it.
  `bhkNiCollisionObject` dtor (0x140ea5290): `--[0x14328dfa0]` (a plain global counter, not atomic), the body's vfunc 0x150
  and `hkpWorldObject::RemoveProperty` on the Havok body: Havok state with no lock.
- `NiNode` dtor (0x140d1e930): clears each child's parent, releases the children.

So rule 14 holds for every type that dominates: a node or geometry may carry collision, and its teardown touches Havok and an
unlocked global. Nothing moved to a worker (decided by the agent, to confirm: no type that matters is both common and safe).

## 2. What changed

### A. Seams imports off the game thread (`LandscapeSeams.cpp`)

The seams capture asks the import thread for each texture (`GpuTextures::Request`, the path Advanced Skin's materials and the
coordinator's bindings already use) and keeps a per-view binding cache (`ViewBindings`: replies, cookie per device generation,
eviction after 300 unused captures). A quad whose textures are not bound yet gets its row with the valid flag off, the same
state as a quad whose texture is still streaming, and it is captured again every frame until they are (`Unchanged` already
treats an invalid binding as dirty). Rule 19: a draw whose data is not ready is left out of that render's seams, never waited
for. Rule 10 holds: the field value still enters the ticket that captured it.

### B. The engine lane, budgeted (`Snapshot/Retire.cpp`, `EngineReleases.h`, `ApplyEvents.cpp`)

- The engine lane's drain lets go in push order and stops at the first done entry past **2 ms** (`kEngineBudgetUs`); the rest
  waits, untouched, for the next update (a deque, so a large backlog costs nothing to carry). Two floors keep it bounded: each
  drain lets go of at least **1/64 of what waits** (`kLeastShare`, so a backlog shrinks geometrically), and of every done entry
  that already waited **240 drains** (`kMostCarries`). Updates that end with the loading menu open drain everything (the loading
  screen hides them; stall.py leaves those updates out). The render lane is unchanged.
- `PushRetired` sends a batch as slices: one entry per owner, then one per 64 references. The first slice moves
  `releasedThrough` before it lets go of anything, so `Alive()` never says a publication's objects live after one was freed;
  the lane lets go of a batch's slices in order (same frame, so the same first done drain; the budget only stops, never skips).
- A retired event batch hands its events' references (the event's node, its pins, the capture's pins) to the batch's reference
  list and each event becomes its own owner, so a cell's teardown is many small entries instead of one.
- `ReleaseEngine`: a node's last reference first gives its children back to the lane (held; the node's destructor clears their
  parent), so a detached subtree whose children nothing pins is let go a level per drain, within the budget.
- Stats: the per-load `[Snapshot] lifetimes` line adds `at most N left for later drains`.

## 3. Results (ms, worst value per segment, loading-screen updates left out; optimized build)

`tools/cs-test/stall.py` plus a per-step table from `cs_slow`. "before" is `rel-install-walk-before2` (this branch's probe, no
fix; quiet CPUs). "after" are `rel-install-walk-after3` (quiet CPUs, budget 30 drains/8 owners) and `rel-install-walk-after6`
(final code; other leads' builds saturated the CPUs for 62 s, so its numbers are upper bounds).

| Segment | Part | before | after3 (quiet) | after6 (final, saturated) |
|---|---|---|---|---|
| walk | `cs.game_frame` max | 22.0 | 23.1 (UI job wait, not DCLF) | 4.9 |
| walk | DCLF ticket max | 21.7 | 4.6 | 3.9 |
| walk | engine lane (`cs.main_tick`) max | 6.5 | 2.2 | 4.1 |
| coc Whiterun | engine lane max | 65.5 | 0.6 | 2.0 |
| coc Whiterun | DCLF ticket max | 10.5 | 2.8 | 3.1 |
| coc Dragonsreach | engine lane max | 0.5 | 15.7 | 1.5 |
| coc back | engine lane max | 10.9 | 10.4 | 2.1 |
| coc back | DCLF ticket max | 9.6 | 9.5 | 33.0 (another feature's ticket part 22.5, saturated CPUs) |

Walk update gaps (after6): p50 16.6, p99 18.5-18.6, max 36.8-40.5 ms, none over 50 (same as before; the engine's terrain job is
the rest). The seams field no longer shows in walking updates (it records from 1 ms); after a coc it is 1.6-5.4 ms (the
bookkeeping of a whole new grid's quads).

Bounded lane: every per-load `[Snapshot] lifetimes` line in the walk and in land-cocs (12 loads) retires about what it queued
(e.g. 964,783 retired / 962,778 queued during the walk), `at most N left for later drains` returns to 0 or stays a fraction of
one load's releases, and snapshots alive (17-31) and engine references held (36-39) stay flat at load ends.

Runs (all `passed`): `rel-install-walk-before2`, `-walk-budget`, `-walk-slices`, `-walk-seams`, `-walk-after` .. `-walk-after6`
(stall-walk, probe on), `rel-install-native-vulkan-quick-1/-2`, `rel-install-guest-quick-1/-3`,
`rel-install-native-vulkan-land-cocs-1/-2/-3`, `rel-install-native-vulkan-cadence-drop-cells-1/-3`,
`rel-install-native-vulkan-menu-scenes-1`. Skipped: `native-d3d12-quick` (no ORG/BasicRHI change), cap30/cap240 (no
cross-thread change: everything changed runs on the game thread or the import thread).

## 4. Open

- The first update after a coc: switch catch-ups 6-13 ms (the world catch-up walk; engine writes, game thread) run while the
  loading menu is still open, so stall.py leaves them out; the seams capture of a whole new grid (2-5 ms) remains. Plan: walk
  only the load's attached roots instead of the world, and give the seams capture a per-update quad budget (unbound quads already
  draw without seams).
- A single event batch owner or snapshot can still take 4-12 ms to free (CS records, D3D11 buffer references) on saturated
  CPUs. Plan: split an event's records like its pins, or free pin-free event shells on a worker (they hold only CS data and
  D3D11 handles, which the render lane already releases off the main thread).
- Engine destructors stay on the main thread; no worker lane was added.
- "game frame: UI job wait" (15-20 ms, a few times per run) is not DCLF's; not investigated (rel-latency's area).
- Decided by the agent, to confirm: the budget applies in guest too (shared code; it only spreads releases).
- Decided by the agent, to confirm: the runs used this branch's `tools/cs-test` (the main checkout's had no `stall-walk`
  mid-run) with the main checkout's lab helper DLL copied in.
