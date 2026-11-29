# Engine threading map: animation and skinning

Mapper `map-animation`, 2026-11-29. Skyrim SE 1.5.97 and AE 1.6.1170. Ghidra (AE database, read-only) and the docs named below.
"id" is an Address Library id, written SE / AE. Each claim is marked **[V]** verified (Ghidra, disassembly or measurement) or
**[I]** inferred. Findings were appended while working; the summary at the top was written last.

## 0. Sources already in the tree

- `docs/development/skyrim-engine-notes.md`: "Which frame's bit each reader sees" (the stage order in Main::Update),
  "The actors' animation stamp", "Cell animations", "Animated cell object update".
- `docs/development/plans/render-side-effects.md` S1 (stage events 5-9), S2 (frame counter), S4 (render-unsafe mask), S6, S9.
- `docs/development/plans/rel-playeranim.md` (decision 292): the engine runs "Player animation" every update; the pose watch.
- `docs/development/plans/cpu-scheduling.md` "Skyrim's job system": rings, 6-worker lists, `Finish` spins on `SwitchToThread`.
- `docs/development/plans/decoupled-input-streaming.md` 2.1-2.3: Main::Update's call order, the serving thread's job table.

## Findings log (appended as found)

### F1. The serving thread's job table (AE 0x142011920, 16-byte `{fn, name}` entries) [V]

Read with Ghidra `read_memory` (AE 1.6.1170; the SE table at 0x141dee210 has the same entries in the same order, SE ids below).
Each `JobListEnd` closes one serving list. The serving thread (JobListManager, AE id 35423, SE id 34567, below normal priority)
runs the lists one after another. The entries of one list are jobs that run in parallel on the JobThreads between sync markers
(F5). An entry that builds its own job list (`GetJobListByIndex(n)`, `QueueJob`, `Begin`, `Finish`) fans out again and waits for
it, helping. List names as `SetupJobLists` builds them: "Main update cells", "Main update player", "Main prepare render", "Main
render scene", "Main render 1st person", "Main render end", "Main post render".

SE / AE ids of the entries used below: Actor update 38094 / 39050, Actor movement 38097 / 39053, Actor animation 38098 / 39054,
Player animation 38099 / 39055, Ragdoll animation 38108 / 39064, Cell animations 38111 / 39067, Ragdoll post physics 38112 / 39068,
Non render-safe AI 38133 / 39089, Face morphing 38139 / 39096, Animated cell object update 38143 / 39100; the signal/sync marker
34545 / 0x1405fadb0 [V].

| Serving list | Entries (function, AE address) |
| --- | --- |
| 1 Main update cells | TES animation 0x1406d2420, Water audio, Texture update, Combat manager 0x1406d23f0, Partial Terrain Manager Update 0x1406d3880 |
| 2 update player | Actor update 0x1406d2540, Wait Player Update 1 0x1406d2510 |
| 3 prepare render | Actor update end, **Actor movement** 0x1406d2600, Actor movement signal/sync, **Player animation** 0x1406d2780, Player Anim signal, Animation files 0x1406d2890, Movement avoid box, Detection, Pick reference, Auto aim, Player Anim sync, **Actor animation** 0x1406d2670, Actors Update SigSync, **Ragdoll animation** 0x1406d28f0, VM update, Ragdoll signal/sync, ClonePools Update, Combat and magic, Destructible |
| 4 render scene | Quest for events, Quests/Scenes update sync, UI, Process lists, Update low list helper 1-3, Script clear, Wait For Shadow Culling 0x1406d2800, Shadow Culling sync, **Cell animations** 0x1406d29d0, **Ragdoll post physics** 0x1406d2aa0, World update sync, Reset Low list helper, Low messages, VM render-safe, IO 0x1406d3060 |
| 5 render 1st person | Garbage, Garbage signal/sync, Ref movement, Path update, Bounds manager, Avoidance manager, Sleep manager, AI signal/sync, Havok reset, Havok signal/sync, Post swap, Particles, Pathing and nav-mesh |
| 6 render end | **Non render-safe AI** 0x1406d3210, Anim SG signal/sync, **Animated cell object update** 0x1406d3770, Cell update signal/sync, Post process, Poll controls |
| 7 post render | **Face morphing** 0x1406d36b0, Sky, Shared particles, Update grass, End signal/sync, Post reset |

After the table (0x142011df0..) come the dynamic list descriptors `uiDynamicPreRenderBatch:JobList` and
`uiDynamicActorAnimBatch:JobList` (AE 0x142011e20; the 6-thread request at 0x142011e48 that cpu-scheduling.md names is this
descriptor's thread count) [V for the strings, I for which list each sizes].

### F2. The animation jobs, decompiled (AE) [V]

| Job | Body |
| --- | --- |
| `Job_Actor_update` 0x1406d2540 | job list 3: `ProcessLists` 0x140770410 queues per-actor updates, Begin, Finish, then `SetJobTaskEvent(4)` |
| `Job_Wait_Player_Update_1` 0x1406d2510 | `WaitForJobTask(0, 3)` then `WaitForJobTask(1, ...)`: waits for the main thread's stage events (the player update) |
| `Job_Actor_movement` 0x1406d2600 | job list 4: `ProcessLists` 0x140769c60 queues movement per actor, Begin, Finish |
| `Job_Player_animation` 0x1406d2780 | `BGSFootIkRaycastInterfaceDB::sub(db)` (foot IK raycast DB reset/flip), then 0x140770ca0: `player->vtbl[1000/8 = 0x3E8 UpdateAnimation](player, VATS time multiplier * frame delta)`. **Runs inline on the serving thread, not fanned out.** |
| `Job_Actor_animation` 0x1406d2670 | sets its thread's bit in the 3D-work mask (F3), job list 5: 0x1407709c0 queues `RunOneActorAnimationUpdateJob` 0x140776a90 per actor handle (a scrap array built by 0x140777480 from `ProcessLists +0x30`) and `RunOneActorUpdateSkyCellSkinJob` for a second array; Begin, Finish, Clear; `SetJobTaskEvent(7)`; restores the mask bit |
| `Job_Ragdoll_animation` 0x1406d28f0 | 0x140770dc0: for each high actor handle (`ProcessLists +0x30`, count `+0x40`), skipping actors with flag bit 21 at `+0x10`, gets the ragdoll/`bhkCharRigidBodyController`-like object (0x140662910) and drives it (0x140e98d40 with the collision filter, 0x140e999e0); serial on the serving thread, TLS memory context 0x3A; `SetJobTaskEvent(9)` |
| `Job_Ragdoll_post_physics` 0x1406d2aa0 | `WaitForJobTask(0, 0xD)`, sets its mask bit, job list 8: 0x140770f40 queues `UpdateRagdollPostPhysics` per high actor; Begin, Finish; 0x1407c72a0; restores the bit; `SetJobTaskEvent(0xF)` |
| `Job_Non_render_safe_AI` 0x1406d3210 | sets its bit twice (nested), `SetJobTaskEvent(0x13)`, `ProcessLists` 0x140771200(1), job list 9: 0x140771220 queues per-actor work; Begin, Finish; 0x140771a50; **`0x1407394b0(player)`** (the player's 3D update, AE id 40522, rel-judder.md); 0x14070e250(player +0xF8); 0x140771200(0); `SetJobTaskEvent(0x17)`; restores one bit; `Main::PostAIJobUpdate`; `SetJobTaskEvent(0x14)`; restores the other |
| `Job_Face_morphing` 0x1406d36b0 | job list 12: `impl_Job_Face_morphing` 0x140432f90 queues the facegen morph jobs; Begin, Finish |

`ProcessLists +0x1e6` is the "run actor updates" gate both 0x1407709c0 and 0x140770ca0 check [V]. `ProcessLists +0x30/+0x40` is
the high-process actor handle array [V by use; matches CommonLib `highActorHandles`].

### F3. The "render-unsafe" 3D-work mask (AE 0x14319aec0, AE id 404075) [V]

This is the restriction the effort wants removed. Mechanics, from the decompiles:

- Each thread gets one bit, lazily assigned in TLS `+0x688` from the counter `0x142013ae0` (`1 << (n + 1)`) [V].
- A job that may edit the scene graph ORs its own bit in at its start and restores the old state at its end (`FUN_1406d1f90(wasSet)`:
  set or clear with `lock or`/`lock and`) [V]. Jobs that do this: Actor animation, Ragdoll post physics, Non render-safe AI (twice) [V].
  The main thread's bit is set by Main::Update (AE 39034 with 1) and cleared by RenderPlayerView after the world draw
  (AE 39034 with 0; SE 38080) [V, render-side-effects.md S4].
- `TaskQueueInterface::ShouldUseTaskQueue` (AE 0x1406d1f00):

  ```c
  bool ShouldUseTaskQueue() {
      if (!FUN_1405fc020(1)) return false;          // the frame's job cycle is active
      uint me = tls->threadBit;                        // TLS +0x688
      return (g_3dMask /*0x14319aec0*/ & ~me) != 0;    // some OTHER thread holds the scene graph
  }
  ```

  So "a thread other than me is inside a scene-graph-editing phase" makes the caller defer its 3D edit (attach, detach, model
  swap in `AIProcess::Update3DModel`) to the task queue, which the main thread drains later (Main::Update +0xB1C.., "task
  queues", decoupled-input-streaming.md 2.1) [V for the test; I for every caller].
- Meaning: the bit is a **cooperative scene-graph write claim**, not a lock. While the main thread renders (bit set from the
  update start to the world draw's end), job threads that want structural 3D changes queue them. Actor animation sets its own
  bit, so while it runs any other thread's 3D change also queues [V]. The name "Non render-safe AI" is the AI work that may only
  run after the world was drawn: its list ("render end") starts after stage event 6, and it waits on 7 before the first-person
  update [V via rel-judder.md; I for the full list of what it does].
- CS native: decision 14/34: `SideEffects::AfterRenderHalf` clears the main thread's bit (the engine's clear in Main::Draw,
  AE 36559 +0xA0F / SE 35560 +0xA01, is thunked out), and phase 7 put it right after the capture.

### F4. One actor's animation update, top to bottom (AE) [V unless marked]

Per NPC, on a JobThread (job list 5, from `Job_Actor_animation`):

```c
// RunOneActorAnimationUpdateJob 0x140776a90 (data = the actor's handle)
actor = handle.GetSmartPointer();
dt = VATS::GetGlobalTimeMultiplier() * g_frameDelta;     // the update's delta (INISettingCollection singleton slot = the frame time)
FUN_14066afa0(actor);        // push the 3D root's world transform into each behavior graph's character (under the manager lock)
FUN_1402f75f0(actor);        // pending biped/armor 3D attach work for the reference (attach, Update(0,0), FUN_1402d94a0, FUN_1401d42f0)
FUN_1402f7730(actor);        // tick and expire timed entries at refr +0x68 (decrement by the frame delta, free at <= 0)
FUN_1402f78b0(actor, dt);    // the animation proper (below)
FUN_140711020(actor->currentProcess, actor);
FUN_14066ae70(actor, dt);    // character controller follow-up: vfuncs 0x910/0x918 when the controller's +0x29C is in range
```

`FUN_1402f78b0` (TESObjectREFR's animation update; the player's own is `PlayerCharacter::UpdateAnimation` 0x1407393a0, which does
the same for the first- and third-person 3D):

```c
tls->memContext = 0x3A;                       // TLS +0x768: the animation memory context
BSAnimationUpdateData d = { .deltaTime = dt, ... .forceUpdate(+0x2A) = FUN_1402e8570(refr) };
refr->vtbl[0x3C8](refr, &d);                  // ModifyAnimationUpdateData: Actor 0x1406a3750, Player 0x14074e7a0
IAnimationGraphManagerHolder::UpdateAnimationGraphManager(refr + 0x38, &d);   // 0x14054c1f0 -> BSAnimationGraphManager update 0x140ba3c50
biped = refr->vtbl[0x3F8](refr);              // the BipedAnim (42 slots of 0x78 bytes)
for each of 42 biped slots: FUN_140212310(ctx, slot)   // update each worn item's own animation/3D (I: per-slot item controllers)
```

`Actor::ModifyAnimationUpdateData` 0x1406a3750 fills the update data. Fields as used:

| Offset | Value | Source |
| --- | --- | --- |
| +0x00 | delta time | caller |
| +0x08 / +0x10 | callback 0x14069f770 and its argument (the actor): runs after the behavior graph's `update`, before `generate` (the root motion / character controller hand-off, I) | |
| +0x18 | `&Main::WorldRootCamera()->world.translate` (+0xA0): the **camera position** the LOD uses | the live world camera node |
| +0x20 | actor +0xE0 | |
| +0x28 (u16) | bones-to-generate limit: 0xFFFF in ragdoll; `iMinBonesToGenerateWhileSitting:Animation` (5) when sitting (`+0xC8 & 0x3C000 == 0xC000`); 3 with actor `+0x204` bit 23 | |
| +0x2A | forceUpdate: `FUN_1402e8570` (refr vfunc 0x100, or a door), or the actor is a teammate/combat-relevant (vfunc 0x240 with a default object, `+0xC8` state 9) or `+0x204` bits 17/29 | |
| +0x2B | `FUN_14069e840`: graph variables (three `FixedStrings` +0x578/+0x580/+0x588 bools) all false: interpolation allowed | the graph, under its lock |
| +0x2C | **isVisible**: 3D present and not `kNotVisible` (3D `+0xF4` bit 20) unless race flag `+0x108` bit 7; else `gFrameCounter - skinShader->lastAccumulatedFrameCount (+0x80) < fMaxFrameCounterDifferenceToConsiderVisible` (0.0667: the same frame only) | **render-side state** (the pre-cull and the accumulators' stamps, render-side-effects.md S6/S9) |
| +0x2D | `bUseSPUGenerate:Animation` (default 0) and not in ragdoll | PS3 leftover; selects the deferred generate path below |
| +0x2E | not in a "sync" set (FUN_140548620 on 0x143137780) and not mounted | |

`BSAnimationGraphManager` update 0x140ba3c50 (the manager as `param_1`; Ghidra's decompile drops `this` at the call):

1. Takes the manager's lock (`Mutex::Lock1` on manager +0xA0; a recursive owner-thread-id lock that spins) [V].
2. Sync of graph variables and bound channels (`+0x10` array, `FUN_140ba57b0`), then each graph's pre-step (`FUN_140bb2b30`).
3. Each graph: `BShkbAnimationGraph` update `FUN_140bb2370(graph, &d, events)`: the **behavior graph update** (`graph +0x208`
   is the `hkbBehaviorGraph`, its vfunc +0x28 is `update(context, dt)`, `graph +0xC0` the `hkbCharacter`), then the callback
   (+0x08), then `FUN_140bb0460` (up to 5 rounds of event dispatch: annotations and behavior events copied out to the
   manager's event array). Then foot IK (`FUN_140ab9eb0` on `graph +0x100`) when `bFootIK:Animation` (1) and the character
   has a foot IK driver (`+0x110 +0x40 +0x88`).
4. Releases the lock. Events out (`FUN_140bb2920`) for graphs with pending events.
5. **Generate**: unless the deferred-update object exists and is enabled (`DAT_1431be0d0`, created by 0x140ba4f20 with a
   128-count semaphore; `DeferredUpdate`), retakes the lock and runs `FUN_140bb2a40(graph, &useSpu)` per graph: the pose
   generate (`FUN_140bafda0(graph, bonesToGenerate +0x240)`) and **the write of the generated pose into the skeleton's
   NiNode local transforms** (`FUN_140bc2fe0(skeletonMapper, bones +0x160, count)`) [V for the calls; the write's target is
   I from the argument shapes, the bone array at graph +0x160 with 0x80-byte entries whose +0x70 is the NiNode].
   Otherwise the manager is pushed to the deferred queue (spin with `Sleep(0)` until accepted) and its semaphore released:
   generate runs on a consumer thread. With `bUseSPUGenerate=0` the queue path is not used [I: the flag only matters with the
   queue present].

**Animation LOD by distance ("anim interp")** in `FUN_140bb2370` [V]:

- Two countdown timers per graph (+0x1E8, +0x1EC) and two pose buffers (+0x220, +0x228, swapped each real update).
- Unless forceUpdate (+0x2A), and when interpolation is allowed (+0x2B) and the actor is visible (+0x2C, or the buffers hold a
  valid pose): the squared distance from the camera (+0x18) to the graph's root node (`graph +0x218`, world translate +0xA0),
  scaled by the root node's `+0xF0` (I: the camera FOV factor via `DAT_141ad2930 / x`), picks an update interval:
  `fAnimInterpNearDist` 400 -> `fAnimInterpMinTime` 0.08 s, lerped to `fAnimInterpFarDist` 800 -> `fAnimInterpMaxTime` 0.25 s.
  An invisible actor gets FLT_MAX distance, so the maximum interval. `fAnimInterpSlop` 0.25 lets the interval stretch.
- While the timer has not run out the behavior graph is **not** updated: `FUN_140baf880` picks the bone count and
  `FUN_140bafda0` **interpolates** between the two stored poses (`+0x230` blend weight `1 - t/(t - t')`) and writes that.
- `FUN_140baf880` is a second LOD: the number of bones to generate from a per-graph distance table (`graph +0x190`, count
  `+0x1A0`, 8-byte entries `{float distSq, u16 bones, u8 flag}`), scaled by `0x1420224a0 / rootNode +0x78` (scale), capped by the
  skeleton's bone count (+0x170) and the update data's limit (+0x28).

So far NPCs already run their behavior graphs at 4-12 Hz and interpolate in between, but the **interpolation, generate and
pose write still run every update for every high-process actor**, and the distance is to the **live camera node**.

Settings (AE value addresses; `Setting {vtbl, value +8, name +0x10}`): `fAnimInterpNearDist` 0x1420224e8, `fAnimInterpFarDist`
0x142022500, `fAnimInterpMinTime` 0x1420224b8, `fAnimInterpMaxTime` 0x1420224d0, `fAnimInterpSlop` 0x142022518, `bFootIK`
0x142022530, `iMinBonesToGenerateWhileSitting` 0x142013848, `bUseSPUGenerate` 0x142013830,
`fMaxFrameCounterDifferenceToConsiderVisible` 0x142013818 [V].

### F5. How the serving lists run, and the stage events (AE) [V]

`FUN_1405fc5c0` (AE 0x1405fc5c0, called by `SetupJobLists` 0x1405faf00 once per serving list)
builds **one idParallelJobList per serving list** and `QueueJob`s every entry. The entries of a list therefore run **in
parallel on the JobThreads**, separated only by three marker "functions" (each is a `ret 0` stub; the builder compares pointers):

| Marker | AE | Meaning in the builder |
| --- | --- | --- |
| `*signal/sync` (most) | 0x1405fadb0 | `AddSyncPoint(list, 1)` then `(list, 2)`: signal, then wait for everything before it |
| `Player Anim signal` | 0x1405fad90 | signal only |
| `Player Anim sync` | 0x1405fada0 | sync only |

The `JobListEnd` entry is not queued: its function is stored at list +0x10 and run by the serving thread after the list's done
event. The serving thread then starts the next list. List names as built: "Main update cells", "Main update player", "Main prepare
render", "Main render scene", "Main render 1st person", "Main render end", "Main post render". The thread count for every serving
and dynamic list is `0x142011e40` (6) [V]. Dynamic lists made beside them: ActorCombat (0x80 jobs), DynamicPreRender (0x200),
DynamicActorUpdate, DynamicActorMovement, **DynamicActorAnim** (0x80 each), DynamicCellNode (0x400), PathRequests [V names;
which `GetJobListByIndex(n)` each is: I].

So in "Main prepare render": [Actor update end, Actor movement] -> sync -> [**Player animation**, then signal; Animation files,
Movement avoid box, Detection, Pick reference, Auto aim run beside it] -> sync on the player's signal -> [**Actor animation**] ->
sync -> [**Ragdoll animation**, VM update] -> sync -> [ClonePools, Combat and magic, Destructible] -> end. The player's animation
always finishes before any NPC's starts, and Ragdoll animation waits for every NPC's [V from the table and the builder].

**Stage events.** `SetJobTaskEvent(n)` (SE 68165 / AE 69514, 0x140cfd370) sets event `n` of **the calling thread's group**
(TLS +0x880 picks the group in `BSThreadStagesManager +8`); `WaitForJobTask(group, n)` (SE 68167 / AE 69516, 0x140cfd410) is a plain
`WaitForSingleObject(INFINITE)`. The main thread is group 1, the serving thread and JobThreads group 0 (from who sets and waits) [I
for the TLS assignment, V for every site below]. `SetupJobLists` makes 0x1A group-0 events and 10 group-1 events [V].

Group 0 (job-side) events and their setters: 1 list 1 end; 2 `Job_UI`; 3 `Job_Combat_manager`; 4 `Job_Actor_update`; **7
`Job_Actor_animation`**; **9 `Job_Ragdoll_animation`**; 0xA/0xB `Job_Combat_and_magic`; **0xD the Havok world step**
(`UpdateExteriorWorldJob` 0x1402b1d30, or `FUN_1402b3ae0` for an interior); **0xE `Job_Cell_animations`**; 0xF `Job_Ragdoll_post_physics`;
0x10 `Job_Garbage`; 0x13/0x17/0x14 `Job_Non_render_safe_AI`; 0x18 `Job_TES_animation` [V].

Group 1 (main-side) events: 1-4 Main::Update (AE 0x1406466cf..f9) after the TES grid update; 2 also by the camera helper
`FUN_140733d10` (from `PlayerCharacter::Update`); 5 `CalculateAndDrawShadowCasterLights` (AE 0x1414cbcd4, after the sun cull); 6/7
Main::Draw and Main::DrawFrame (6 after the world view, 7 after first person or at once without it); 8 after DrawInterface
(DrawFrame 0x1406441e4); 9 after Renderer::Unlock [V sites; meanings from render-side-effects.md S1].

**Who waits on what** (every `WaitForJobTask` caller, 14 sites) [V]:

| Waiter | Waits for | Meaning |
| --- | --- | --- |
| Main::Update 0x140646187 | (0, 0x18) | TES animation (cells' non-actor `UpdateAnimationJob`) done; main thread |
| Main::Update 0x140646753 | (0, 1) | list 1 "Main update cells" done; main thread |
| Main::DrawFrame 0x140643f43 | (0, 2) | `Job_UI` done (list 4): **after** the world draw, before the interface |
| `Job_Wait_Player_Update_1` | (0, 3), (1, 2) | list 2 waits for the player's update on the main thread |
| list 1 end `Job_JobListEnd` | (1, 1) | list 2 starts after main event 1 |
| list 2 end 0x1406d25e0 | (1, 3) | |
| list 3 end 0x1406d29b0 | (1, 4) | "prepare render" ends no earlier than main event 4 |
| `Wait For Shadow Culling` 0x1406d2800 | (1, 5) | **"render scene" (cell animations, the Havok step, ragdoll post physics) starts after the sun's shadow cull** |
| `Job_Ragdoll_post_physics` | (0, 0xD) | after the Havok step |
| list 4 end 0x1406d2e80 | (1, 6, or 8 in a pausing menu) | |
| list 5 end 0x1406d3640 | (1, 7) | |
| `FUN_1407394b0` (player 3D update, in Non render-safe AI) | (1, 7) | first-person update after the first-person draw |
| list 6 end 0x1406d3660 | (1, 8), (1, 9) | |
| `Job_Post_process` | (0, 0x14) | |
| `BSTaskPool_HandleTask` (0x140657afe) | (0, 0x17) | task pool waits for Non render-safe AI's actor pass |

And at the end of Main::Update, `JobListManager::WaitForFrameJobs` (SE 34554 / AE 35409, 0x1405fc210) waits for the serving
thread's whole cycle (its done event, `ServingThread +0x60`).

**Consequence:** the main thread **never waits for the actor animation lists by event**. It waits for them through ordering:
in d3d11/guest, Main::DrawFrame's (0, 2) wait sits in list 4, which starts only after list 3 (all animation) ended; and in every
mode, `WaitForFrameJobs` joins everything. In CS native (routed), Main::DrawFrame is not called, so the only joins are
`WaitForFrameJobs` and CS's own (the engine-read window close; F8).

### F6. Where the skeleton's world transforms and physics are written (AE) [V unless marked]

`FUN_140bc2fe0` (the generate's write) stores each bone's **local** transform: a quaternion turned into the 3x3 at `node +0x48`
and the translation at `node +0x6C` (NiAVObject local), or, for a `BSFlattenedBoneTree` bone without a node, its entry's local
(entries of 0x80 bytes at tree +0x130; entry +0x70 the node, entry +0x34 the entry's world) [V]. Nothing in the animation job
propagates world transforms [V: no `NiAVObject::Update` or `UpdateDownwardPass` call in `RunOneActorAnimationUpdateJob`'s tree,
only the biped items' own graphs through `FUN_140212310` -> `UpdateAnimationGraphManager` 0x14054ede0].

The world transforms come later, in "Main render scene":

- `Job_Cell_animations` (0x1406d29d0; sets its 3D-mask bit) -> `FUN_14019c0f0(TES, Main::QFrameAnimTime)` [V]:
  - `DAT_1420f6a40 += delta`: **the global animation clock** that every `NiUpdateData.time` of these passes uses (the player's
    3D update and `TES 0x14019c3e0` read it) [V].
  - Under the cell-animation spin lock `DAT_1420f7628` (recursive, owner thread id) [V].
  - Exterior: job list `TES_CellAnimations`: `UpdateExteriorWorldJob` (0x1402b1d30: **the Havok world step**, `bhkWorld` vfunc
    +400 with 0 [I: that +400 is the step], then `SetJobTaskEvent(0xD)`), sync, the sky cell's animated references
    (`FUN_1402b40f0`), sync, `Pre_UpdateManagedNodesJob`, the grid cells (`FUN_140221e60`), Begin, Finish. Interior:
    `FUN_1402b3ae0(cell, clock)` inline.
  - `FUN_1402b3ae0` (per cell; AE id 18889 per SWF's table): the Havok world step for an attached interior (`cell +0x44 == 7`),
    event 0xD, then **`cell3D->children[4]` (the Dynamic category node, where actors' 3D roots live) `UpdateSelectedDownwardPass`
    (vfunc +0x168)** with `{time, flags 2}`, then the task-queue follow-ups (`FUN_140654d00`, `FUN_140655060`) [V]. SWF calls this
    `SWF_MOVE_SELECTIVE_UPDATE` (`selectiveUpdateCalls` 18889 +0xF5 and 18894 +0x11A).
  - So **NPC bone world transforms are propagated here**, after main event 5, on JobThreads, while Main::Draw renders in vanilla
    [V for the call; I that the selective pass is what reaches the skeletons: the actors' 3D carry selective-update flags; not
    traced for the exterior grid-cell path through `FUN_140221e60`].
- `Job_Ragdoll_post_physics` (after 0xD): per high actor `UpdateRagdollPostPhysics`: ragdoll/keyframed bodies back into the bones.
- **The player** is different: its 3D is updated in `Job_Non_render_safe_AI` -> `FUN_1407394b0` (AE id 40522):
  third-person `NiAVObject::Update(root, {clock, 0x2001})`, `WaitForJobTask(1, 7)`, then the first-person root the same way,
  vfunc 0x2A8, `FUN_1406a2690` (movement type sync). A mounted player's mount goes first (`FUN_140771520(mount, 1)`) [V].
- Main::Update 0x14064679e: `FUN_14019c3e0` (AE 13292): `NiAVObject::Update(TES +0x98, {clock, 1})` on the main thread [V; which
  root +0x98 is: I].
- `ProcessActorAnimSG` (0x1407766c0, queued per high actor by `FUN_140771220` into Non render-safe AI's list 9) ->
  `FUN_140771520(handle, recursing)`: mount first; then `Actor::UpdateNonRenderSafe` (vfunc 0x588, 0x14066aa10:
  `AIProcess::Update3DModel_Impl` = **model swaps and attaches**, magic caster follow-up, the fade step `FUN_1406eb630`); when the
  3D is visible (not `kNotVisible`, or `Main::IsRoomVisible`), the light/stealth level (`FUN_140713710`); queued equips and
  unequips (`FUN_14070e250` -> `ActorEquipManager::EquipObject/UnequipObject`); a shader-state refresh for actors flagged at
  actor +0xE8 bit 20 [V]. The name "Anim SG" = the animation scene-graph pass: structural 3D edits, not transforms.

### F7. FaceGen morphs (AE) [V unless marked]

- `BSFaceGenNiNode::UpdateDownwardPass` (0x140432230) calls `FUN_1404330c0(node, updateData)` (TLS memory context 0x54): unless the
  node is hidden (`+0xF4` bit 0) or has no animation data (`node +0x150`, a `BSFaceGenAnimationData`), it stores the update time
  (`+0x158`), steps the expression/phoneme keyframes (`FUN_14041d750(data, frameDelta, ...)`) and, when they changed, appends the
  node to the global morph queue (`0x14313fa18`, count `0x14313fa28`) [V for the calls and queue reads; the step's meaning I from
  the names `BSFaceGenKeyframeMultiple::TransitionUpdate`/`Interpolate`].
- So the facegen animation steps **inside the scene-graph world pass** (Cell animations' Dynamic-node pass for NPCs, the player's
  3D update in Non render-safe AI) [I: follows from F6].
- `Job_Face_morphing` (SE 38139 / AE 39096, "Main post render", the last list) -> `impl_Job_Face_morphing` 0x140432f90: one job
  per queued node, `FUN_1404334e0` -> `FUN_140432550(node, flag)`: the morph applied to the head's dynamic vertices
  (`BSDynamicTriShape`; I). The queue is cleared after queuing [V]. When paused, Main::Update calls `FUN_140432550` inline
  (0x140646a8a) [V call; I that it is the paused path].
- Rate coupling: morphs computed in update N's post render list are drawn by the renders of update N+1. In native, DCLF samples the
  dynamic vertices in the window (snap3-facegen.md, snap3-facenoise.md; not re-read here).

### F8. Render-side inputs the animation reads (render -> game feedback) [V]

`ModifyAnimationUpdateData` and the graph update read three values that the renderer produced:

| Input | Written by (vanilla) | In CS native | Effect on animation |
| --- | --- | --- | --- |
| 3D `kNotVisible` (flags bit 20) | `HighActorCuller::Operate` (AE 40335 / SE 39262) from Main::Draw's camera setup (`Main::SetupSunAndSky` AE 36561 / SE 35562) | `SideEffects::DecideActorPreCull` on the game thread at the capture (decision 12, render-side-effects.md S6) | update data +0x2C isVisible; invisible -> FLT_MAX distance -> 0.25 s graph interval |
| skin `BSShaderProperty::lastAccumulatedFrameCount` (+0x80) vs `gFrameCounter` (AE 411489 / SE 525008) | the accumulators' pass registration (0x1414b2a60 etc.) in the render | `ActorRate.cpp` stamps actors in last frame's shadow views at Main::Update; CS increments `gFrameCounter` once per update in `AfterRenderHalf` (decision 35) | a culled actor that casts a shadow counts as visible only with a stamp of **the same frame** (`fMaxFrameCounterDifferenceToConsiderVisible` 0.0667) |
| camera position | `Main::WorldRootCamera()` world translate (+0xA0), moved by `PlayerCamera::Update` on the main thread | the same live node, read by the animation jobs | anim-interp distance; bones LOD table |

If game updates and renders run at different rates, the stamp test is what couples: "this frame" means "this game update" only
because CS moved the counter to once per update (decision 35). Any scheme that runs animation at its own rate must keep the stamp
and the counter on the same clock.

### F9. CS native's position in this order [V from CS source; times measured, section 4]

- Routed update: Main::DrawFrame is not called. CS's thunk at Main::Update's DrawFrame call (`MainUpdate_DrawFrame`,
  `Snapshot/Publication.cpp`) captures, runs the game half (DCLF `GameFrameStart` opens the engine-read window and kicks the frame
  values sampling job `FrameValues::KickSample`, which samples placements and **skin palettes from bone world transforms**), closes
  the window (`EngineReadWindow::Close`, which since decision 292 first waits for that sampling job), then
  `SideEffects::AfterRenderHalf`: the S7 writes, the 3D mask clear (`setRenderUnsafe(false)` = AE 39034 / SE 38080), `gFrameCounter`
  +1, and **stage events 5 to 9 in order** (the `SetJobTaskEvent` detour drops the engine's own 5-9 inside the render half). Then the
  publish and `PaceGameUpdate`, then UpdateTimeManager and `WaitForFrameJobs`.
- So in native, "Main render scene" (Cell animations: the Havok step and the NPCs' world transforms; Ragdoll post physics),
  "render 1st person", "render end" (Non render-safe AI: model swaps, equips, the player's 3D update) and "post render" (face
  morphing) all start only when the game half is done. They run while the main thread sits in the update-cap wait (capped) or
  straight into `WaitForFrameJobs` (uncapped).
- `WindowWriters` (DCLF) makes Cell animations (SE 38111 / AE 39067) and Animated cell object update (SE 38143 / AE 39100) wait for
  the sampling job and suspend the window while they write.
- In guest and d3d11 the engine's own order holds: Main::Draw sets 5 after the sun cull, so Cell animations' world pass runs beside
  the main view's culls and draw (F6), and DCLF samples at the game half's start, before it.

