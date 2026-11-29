# Eliminating the engine-read window

Lead `re-readwindow`, 2026-11-29, branch `re/readwindow` (org_integration d1c48b7c6), worktree
`org-port-worktrees/re-readwindow`. Research and planning; no code change. Skyrim SE 1.5.97 and AE 1.6.1170. Ids are Address
Library ids, written SE / AE.

Evidence lives in the engine threading maps ([../engine-threading/README.md](../engine-threading/README.md)). Stage A's
inventory and measurements are in [cs-engine-reads.md](../engine-threading/cs-engine-reads.md); Stage B's per-subsystem maps
were written by five mappers beside it. Marks: **[V]** verified (code, Ghidra or measurement, cited), **[I]** inferred.

The user's request: fix the read-lock issue more deterministically, first for CS's own tasks (Stage A), then for the rest of
the engine (Stage B). Stage B's goal, from the user: remove the engine's "non-render-safe" restriction completely, so the main
thread's update rate (and so input) no longer depends on the engine's other updates. For example, today many animating NPCs
lower the main thread's update rate.

## 1. The problem

### 1.1 What the window is

DCLF reads engine memory on worker threads: placements, skin palettes, shading rows, fade state, scene structure. It may only
do that while the engine is not writing. `EngineReadWindow` marks that time: it opens at DCLF's game half and closes before the
engine's next writers start. A worker takes a **lease** per item or chunk. If the window has closed, the lease is **refused**
and the item is owed to the next window. Two engine jobs that write inside the window **suspend** it. **Close** waits for the
window's sampling job (decision 292), then for leases in flight. Details: cs-engine-reads.md section 1 [V].

### 1.2 Why it is nondeterministic

1. **Refusal is a race.** Whether an item is sampled in this update depends on whether its chunk started before the main
   thread reached Close. Decision 292 removed the race for the sampling job by making Close wait; the other eleven lease takers
   still skip work when they lose (cs-engine-reads.md table L1-L12).
2. **The window opens too early.** The window's premise is "the engine only reads from here". It does not hold at Open: the
   engine's list 3 (actor movement and animation) and the first part of list 4 (UI, Process lists) are still running when CS's
   capture runs in about 99% of updates. At 4 CPUs the sampling job starts before actor animation ends in 2-3% of updates, and
   before Process lists ends in 8-9% [V, measured from the rpa-fix runs' stall-hops.csv; cs-engine-reads.md 4.2]. The poses are
   safe (the animation job writes bone locals; the world pass that palettes read runs after Close, animation.md F6), but the
   animation job's equipment attaches run beside DCLF's structure walks.
3. **Close's wait is on the main thread.** It costs 0.3-1.2 ms per update on average at 4 CPUs, and 10-15% of the uncapped
   update rate standing still (rel-playeranim.md section 6) [V].
4. **The engine relies on timing too.** Vanilla Main::DrawFrame starts rendering before actor animation ends in 99% of updates
   (d3d11 run, cs-engine-reads.md 4.2) [V]. The engine's "render-safe" split is a pipeline of job lists gated by stage events,
   not a lock; lists 3 and 4 overlap the render by design.
5. **A taker ignores its lease.** `Coordinator::ResolveSunEntry` and `LightEntryOf` walk live memory even when refused (defect
   D1) [V].

### 1.3 The engine's order, in one paragraph

Main::Update starts the serving thread's seven lists, runs the player update, sets main stage events 1-4, waits only for list 1,
runs the scene cull, then calls Main::DrawFrame (CS's capture, game frame, window, publish and pacing), then joins all seven lists
at `WaitForFrameJobs`. Lists 1-4 run beside the main thread and the render; list 4 stops at "Wait For Shadow Culling" (main
event 5). Lists 5-7 hold the writers the engine thinks unsafe beside the render (Havok's swap, particles, the player's
third-person 3D update in "Non render-safe AI", the animated objects' node transforms, face morphing, sky, grass) and start
only after the render's stage events 6-9. In native CS signals 5-9 right after Close. Full table with SE/AE ids:
cs-engine-reads.md section 5 [V].

## 2. Stage A: no read window for CS's tasks

### 2.1 The target

One defined copy point per update. Every CS read of engine state happens inside one **copy group** of jobs that starts when the
engine's writers that run beside the render are done, and ends before the engine's next writers start. Nothing in the group can
be refused, so nothing is owed to a later update. The main thread does not wait for the group: the engine's later writers do,
because the group's completion is what releases them. Then:

- the lease API, refusals and owed items are deleted;
- `Close`'s wait (decision 292) is deleted;
- `WindowWriters` (three engine call patches) and `Suspend` are deleted;
- the window's start is a join, not "whenever the game half runs".

### 2.2 Options considered

| Option | What | Verdict |
|---|---|---|
| O1. Keep the window, tune the race (start the sampling sooner, priorities) | rel-windowlease's direction | Reduces refusals; cannot make them impossible. Keeps D2. Good interim, not the end state. |
| O2. Copy on the main thread inside the window | the main thread runs every read itself | Deterministic, but moves 1-3 ms of parallel work onto the main thread's critical path. Rejected. |
| O3. **A copy group between two engine joins** | start at "list 3 and list 4's pre-shadow jobs done" (CS's scheduler runs those lists and can tell), release stage events 5-9 at the group's end | Deterministic by construction. No main-thread wait. Recommended. |
| O4. Copy after `WaitForFrameJobs`, when every list is done | the only point where no engine job writes | Gives a later state than the engine draws: the player's root and Havok-driven nodes move in list 6, after the camera is built, so the body would lead its camera by one update unless the camera moves too (decision 280). Keep as the Stage B end point, not Stage A's. |
| O5. Push at the producers (hook each actor's pose write, Havok's node write) | copies taken where the engine writes | Exact per writer, but every producer needs a hook, and plugins that write bones later (physics plugins) would be missed. Use only where a producer is cheap and alone (Stage A step 5, optional). |
| O6. Copy-on-write or double-buffered engine transforms | the engine writes into a back copy | That is Stage B; it needs every engine writer redirected. |

### 2.3 Steps

Each step says what it removes, its cost, the test that proves it, and its effort and risk.

**A1. Fix D1: the refused live walks.** In `Classification.cpp` skip the live walk when the lease is refused and leave the entry
unresolved, as the mirror path does; count it. Removes one silent unleased read. Cost: none. Test: a new count in the window line
stays the only change; `native-vulkan+quick`, `native-tour`. Effort: hours. Risk: low (an unresolved entry is retried today on
the next walk). Owner: whoever owns the lease code now (rel-windowlease or a small fix).

**A2. The render-safe barrier.** `Scheduling::EngineJobs` already runs every entry of Skyrim's lists on CS's host threads and
checks each round against the engine's bookkeeping (decision 290). Add one event per update: "list 3 done, and every entry of
list 4 before the Shadow Culling sync done, except Wait For Shadow Culling itself". The entries are UI (SE 38088 / AE 39042),
Quest for events (SE 38104 / AE 39060), Process lists (SE 38113 / AE 39069), the three low list helpers (SE 38114 / AE 39070)
and Script clear (SE 38126 / AE 39082). Menu-mode frames, where list 4 ends at event 8, need the same rule. The event fires on
the host thread that finishes the last of them.

- Removes: D2, the window opening while the engine writes.
- Cost: an atomic count per entry; the entries are already hooked. Measured timing: the barrier would fire 1.05 ms (p50) /
  1.86 ms (p90) after the capture at 4 CPUs uncapped, 0.50 / 0.64 ms at 16 CPUs; today's sampling starts at 1.47 / 2.00 and
  1.11 / 1.43 ms. So a sampling job kicked from the barrier on the finishing thread would usually start no later than today, as long as the
  game half's inputs are ready by then [V for the timings, `barrier.py` over the rpa-fix runs' hops; I for the start, which also
  needs the inputs].
- Test: the overlap script (cs-engine-reads.md 4.2) reports 0 updates in which a list 3 or pre-shadow list 4 job ends after
  the copy group starts, in `sched-census` at 4 and 16 CPUs, capped and uncapped.
- Effort: 2-3 days (EngineJobs, a stall-probe hop for the barrier). Risk: low; a missed entry shows as a barrier that never
  fires, which is fatal and caught at once. SE and AE share the table layout (verified, both programs).

**A3. The copy group.** At the barrier, kick the window's jobs as one group: the frame values sampling (placements, palettes,
shading, roots, keys, the fade pools), the frame-start captures, the primary cull plans and the light cull filter. The main
thread's game half still builds their inputs and kicks nothing that reads the engine; it hands the inputs to the group, which
starts when both the inputs and the barrier are there. The game half's own engine reads that touch actor 3D move into the group:
first-person root views (`TakeRootViews`), and any capture-point read of actor or scene graph state (audit the detector's
CapturePoint table by category first).

- Removes: leases and refusals (every item runs in its update), owed items and their retries, the "unleased" counters.
- Cost: no new copies: the group writes the same rows the sampling writes today. CPU is the same work. The main thread does not
  wait for the group (A4).
- Test: `CS_POSE_WATCH=1` with the stall probe: the player's and the nearest NPC's palettes sampled in every update of
  `pose-watch` and `sched-census` at 4 and 16 CPUs (already 100% after decision 292; it must stay there with no main-thread wait);
  the window line's refusals at 0 through the suite before the lease code is deleted; frame audit and reference shots unchanged.
- Effort: 1-2 weeks (each taker becomes a group member; FrameRequests and PrimaryCull already dispatch to the Preparation arena).
  Risk: medium. Ordering: the group must keep the frame values chain's order (sampling before the render's upload).

**A4. The group releases the engine.** Stage events 5-9 of the main thread's set are signalled when the group completes,
instead of by `SideEffects::AfterRenderHalf` on the main thread after Close. The main thread goes on to publish and pace. The
engine's list 4 tail and lists 5-7 start when the group is done, which is when they start today (Close waits for it), but now
nobody else waits. Guest uses the same rule: CS's detour of `SetJobTaskEvent` (`SideEffects.cpp:145`) holds the engine's own
stage 5 until the group is done, which replaces `WindowWriters`.

- Removes: Close's main-thread wait, `WindowWriters` and `Suspend`.
- Cost: none on the main thread. The update's end (`WaitForFrameJobs`) may wait longer when the group is the long pole, which at
  a 60 cap sits inside the pace wait's slack. Expected to give back decision 292's uncapped loss (10-15% standing).
- Care: `SetJobTaskEvent` sets the calling thread's stage set (TLS index), so the group must set the main set's event handle
  directly (`BSThreadStagesManager +8`, set 1) [V, AE 0x140cfd370 decompiled]. Unrouted updates and the cadence's dropped updates
  follow the same rule. The parks and the loading screen path signal nothing new.
- Test: census runs uncapped at 4 and 16 CPUs: updates per second back to `dir-p6m` levels (206 / 183 / 231 at 4 CPUs) with the
  pose watch still at 100%; job counting matches every round (decision 286); `stall-walk`, `cadence-drop-cells`,
  `first-person-switch`, menu configs (menu frames end list 4 at event 8).
- Effort: 3-5 days. Risk: medium; a stage set twice is harmless (manual-reset events), a stage never set hangs the update at
  `WaitForFrameJobs`, so the group must signal on every path, including failure (like the upload's timeline signal).
- **The other side effects move with the stages.** `SideEffects::AfterRenderHalf` (`Snapshot/SideEffects.cpp:603`) does more
  than signal [V-code]. Each item must come after the group, so each moves into the group's completion, in today's order:
  - S7 `WriteAnimatedVisibility`: sets `kAccumulated` on animated roots and steps their fades (`StepFade`). The group's fade
    seeds read those fade nodes, so this write after the group is required. It uses atomic flag writes and may run on the
    finishing thread.
  - S4, the main thread's render-unsafe bit: the engine's helper (SE 38080 / AE 39034) clears the calling thread's bit, so the
    group clears the main thread's bit by value (read once from the main thread's TLS +0x688, animation.md F3) with the same
    atomic AND. Until then job threads keep queueing structural edits, which is the safe direction.
  - S2, the frame counter: the palette update's frame stamp compares against it, so an increment inside the group would let a
    second palette update of a shared skin run again and copy current to previous (broken motion vectors) [I from the update's
    logic, skyrim-engine-notes "Skinning"]. It moves after the group.
  - S1, stage events 5-9.
  - The current camera write (SE 527667 / AE 414580) stays on the main thread; nothing in the group reads it [I].
  The main thread's later engine work in the update must not run beside the group either: DCLF's `UpdateEnd`
  (`LatePoses::CheckAtPresent`) and the test steps (`Testing::OnGamePresent`, which can run console commands such as `coc`).
  They move to the update's end after `WaitForFrameJobs` (the MainTick hook), which the group always precedes.

**A5 (optional). Producer-side palettes.** Compute an actor's palettes at the end of its animation job (`RunOneActorAnimationUpdateJob`,
animation.md F4) on the job's own thread, into a per-update buffer the group then only collects. Removes the palette part of
the group's critical path (the largest part). Depends on where bone world transforms are written (animation.md) and on
physics plugins that move bones after the animation job (Stage B blockers). Effort: 1 week; risk medium-high. Do only if
A3's group is measured as the long pole.

**End state after A1-A4:** no CS worker reads live engine memory outside a join-bounded group; nothing is refused; the main
thread never waits for CS's copy. The engine's own pipeline (lists gated by stage events) is unchanged, so the draw keeps
vanilla's pairing of camera and poses.

### 2.4 What Stage A does not fix

- Third-party SKSE plugins that write the scene graph from their own threads at any time (physics plugins on their own
  threads, for example). The barrier only covers the engine's lists [I; Stage B].
- Loader threads: they build parentless subtrees, and the in-world attach is in list 4's IO job, after the group [V-ghidra for
  the job's place; I for every attach path].
- The engine's own reads of game state from its render-side or worker threads (Stage B).

## 3. Stage B: the engine's own split

This section is the synthesis of the five subsystem maps. It is filled as they land. What is known now:

### 3.1 Why the main thread's rate depends on the engine's other work

- Main::Update joins all seven lists every update (`WaitForFrameJobs`, SE 34554 / AE 35409), and lists 1-3 wait for the main
  thread's stage events 1-4 [V]. So an update cannot end before every NPC's animation, movement and AI job has finished, and the
  next update's player update cannot start before that.
- Lists 5-7 wait for the render's stage events 6-9. In native the render does not run on the main thread, and CS signals them
  right after its game frame, so the coupling there is only to CS's copy (Stage A removes the wait).
- The "3D-work mask" (animation.md F3) makes a thread's structural scene graph edits queue to the task queue while another
  thread holds the scene graph; the main thread drains that queue at the update's end [V, animation.md].

### 3.2 The direction

The engine's game state and its scene graph would need to be produced for update N while the main thread already runs update
N+1. That means, per subsystem: the output of the subsystem is double-buffered (or snapshotted), every reader reads the
published copy, and the subsystem's work can straddle the update boundary. Maps pending: main-loop.md (joins and queues),
animation.md (pose and bone ownership), scenegraph-culling.md (world updates, attaches, culls), physics-movement.md (Havok's
step and its locks), render-effects.md (render-side state game code reads).

(Dependencies, order, blockers and the staged plan follow when the maps are in.)

## 4. Open questions

| # | Question | Recommended answer |
|---|---|---|
| Q1 | Which copy point should Stage A use: the render-safe barrier (vanilla's pairing) or after `WaitForFrameJobs` (complete update)? | The barrier. It keeps vanilla's camera-to-body pairing, and it is where the engine's own draw reads. After `WaitForFrameJobs` belongs to Stage B, with the camera moved too. |
| Q2 | Should the main thread wait for the copy group at all? | No. Release the engine's later writers from the group's end (A4); the main thread already waits for those writers at `WaitForFrameJobs`. |
| Q3 | Guest too? | Yes for A2-A4 through the same stage-5 hold. Guest's sampling starts before actor animation ends in 97.6% of updates today (cs-engine-reads.md 4.2), a larger race than native's. |
| Q4 | Keep the lease API as a debug assertion? | Keep `Touch` as an always-on check that a worker reads engine memory only inside the group; delete leases and refusals. |
| Q5 | Does A3's copy of first-person rows on a worker change what first person draws? | It should not, if nothing writes the first-person skeleton between the barrier and the group's start. The engine updates the first-person 3D in "Non render-safe AI" after main event 7 [V, AE 0x1407394b0], which the group holds back. FrameDriver's note that Main::Draw moves the skeleton into its root's space applies to guest [I]. Check with `first-person-switch` and the frame audit. |

## 5. Effort and risk

| Step | Effort | Risk | Removes |
|---|---|---|---|
| A1 | hours | low | an uncounted unleased read (D1) |
| A2 | 2-3 days | low | the window opening while the engine writes (D2) |
| A3 | 1-2 weeks | medium | leases, refusals, owed items |
| A4 | 3-5 days | medium | Close's wait, WindowWriters, Suspend; the uncapped update loss |
| A5 | 1 week | medium-high | the palette part of the group's length (optional) |
| Stage B | pending the maps | | |
