# DCLF architecture

Drawcall Limit Fix (DCLF) is the scene renderer. It draws the game's world: statics, terrain, trees, grass, actors, effects, LOD, and all their
shadows. The engine's own render of the world is never entered. An object DCLF does not draw is drawn by nobody, and the log names it.

This page explains how it works: what exists, who owns which data, on which thread, in what order, and why.

- [glossary.md](./glossary.md): the words used here, such as lane, ticket, publication, epoch and latch, and where each lives.
- [dclf-layout.md](./dclf-layout.md): the folders, and the contracts that features build on.
- [dclf-validation.md](./dclf-validation.md): switches, checks, and how to test a change.
- [render-thread.md](./render-thread.md): the game thread and the render thread. Read it first if "ticket" and "snapshot" mean nothing to you.
- [render-graph.md](./render-graph.md): the render graph (OpenRenderGraph, ORG) that DCLF's passes run on.

Paths are relative to `src/`, or to `src/Features/DrawcallLimitFix/` when they start with `Features/`, `Integrations/` or `Schedule/`.
`ORGModuleServices` (OMS) is the library of render services that DCLF shares with other ORG programs.

## Glossary

- **Lane:** a queue whose jobs run one at a time, on any executor thread. It is not a thread. It owns its data, so that needs no lock.
- **Game half, render half:** the parts of a frame on the game thread and on the render thread.
- **Ticket:** the immutable values that the game half of a frame hands to a render. A repeated render reads the same ticket.
- **Publication:** the tables and claims of one scene pass, immutable once published.
- **Cut:** the scene's values as of one point in the order of the writes.
- **Chain:** the frame values' jobs in the order they were kicked. Each builds on the rows that the one before left.
- **Copy group:** the worker jobs of one game update (`Snapshot/CopyGroup.h`). They read what the update published, and nothing waits for them.

## Overview

The game draws each object with a draw call of its own, after culling it on the CPU. DCLF replaces that with one persistent scene:

```
engine writers ──events──▶ mirror ──scene pass──▶ tables ──publication──▶ snapshot builder ──▶ payload + recordings ──▶ epochs ──▶ GPU
 (hooks, any thread)        (scene lane)            (scene lane)            (pool)                                    (render thread)
```

1. **Hooks** on the engine's writers report every change of the scene as an event, from whatever thread makes it.
2. The **scene lane** applies the events to a **mirror** of the scene, and turns what changed into **tables**: one record per object, with slots for its
   geometry, material and pipeline.
3. It publishes the tables as an immutable **publication**. Its **claims** name the objects a frame may draw.
4. The **snapshot builder** makes GPU buffers from a publication and records the command lists that draw it, ahead of the frame.
5. The **render thread** takes the newest complete snapshot, writes the frame's values (camera, lights) and submits. The GPU culls the one list of
   objects for every view, and draws the rest with indirect draws.

Two kinds of data travel separately. **Structure** (which objects exist, their meshes, materials and shaders) changes rarely and goes through the
publication. **Frame values** (transforms, bone palettes, fades) change all the time and go through [FrameValues](#framevalues). So motion alone
publishes nothing.

### Standing policies

1. **DCLF owns all culling.** Nothing reads the engine's culling or registration results.
2. **No per-view lists.** The scene is one list. What an object takes part in is a bit mask of view types, which each view's GPU cull tests.
3. **The normal path trusts its producers.** Checks only observe. There are no fallbacks. Buffers grow. The few fixed limits (grass kinds,
   triangles of one grass mesh) are in the feature's layout header, and what is past one is logged as not drawn.
4. **Events, not polls.** State that mirrors the engine's follows the engine's writers. A change that no event reports is a defect to find. Re-reading
   on a timer would hide it.
5. **Lock-free by construction.** Threads exchange immutable publications, messages and pooled buffer versions.
6. **One owner, one code path.** DCLF owns the data of what it draws. There is no second way to get the same result, and no switch back to an old one.
   Water has two evaluations: the scene set's in `Water.hlsl`, and `Water/Port` for water outside the set. A change to one goes into the other.

The [CPU-driven pipeline](#the-cpu-driven-pipeline), used in interiors, is the exception to "on the GPU" and to policy 2.
The [hidden sweep](./engine-rules.md#the-one-exception-to-rule-6) is the exception to policy 4.

### What DCLF draws

- **The main view:** a depth prepass with occlusion culling, the deferred colour pass, decals, and blended objects in a forward epoch.
- **Every shadow view:** the sun's cascades and their volumetric lighting copy, spot lights, point lights and focus shadows.
- **The occlusion maps:** the precipitation mask and Skylighting's sky map.
- **The water reflection's** cube faces, **first person**, and [view sets](./view-sets.md) that other features register.

Community Shaders' features take part through an **integration** each (`Integrations/IntegrationList.cpp`). It supplies the feature's textures and per-object
values as data. No feature's code is called per draw.

DCLF supports SE 1.5.97, AE 1.6.1170, AE 1.7.104 and the GOG build 1.6.1179. On any other build Community Shaders stops the game when it loads, with a message that names these.

## The frame

### A frame, by thread

A **ticket** (`SceneRenderer/Render/FrameTicket.h`) is what the game half of a frame hands to the render half: the frame's globals, the claims, and one-shot inputs.
`FrameDriver` (`SceneRenderer/Render/FrameDriver.h`) has a function for each point below.

| Point                                                                | Thread | What DCLF does                                                                                                                                                                 |
| -------------------------------------------------------------------- | ------ | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `Main::Update`'s entry                                               | game   | Writes back to the engine what it still reads ([below](#mainupdates-entry))                                                                                                    |
| Game half (`SceneGameStart`, `GameFrameStart`), once per game update | game   | Captures the frame's globals, installs the newest publication's claims, starts the frame values' sampling, serves the scene lane's requests for engine reads, makes the ticket |
| Caster selection (`ShadowCastersSelected`)                           | game   | Lists the frame's shadow views from CS's own light selection                                                                                                                   |
| Render half (`SceneRenderStart`, `BeginFrame`), every render         | render | Reads only the ticket. Starts the upload of the frame values, checks that this frame's epochs have recordings                                                                  |
| `BeforeShadowMaps`, `AfterShadowMaps`                                | render | Captures the shadow views, then submits the shadow epoch                                                                                                                       |
| `DepthCommitted`                                                     | render | Submits the depth epoch, with the reflection's faces and first person's depth inside it                                                                                        |
| `BeforeOpaquePass`, `AfterOpaquePass`                                | render | Captures the main view, then submits the colour epoch                                                                                                                          |
| Water, blended and first-person points                               | render | Submit the remaining epochs                                                                                                                                                    |
| `BeforePresent`, `EndFrame`                                          | render | Ties every buffer the frame read to its last submission, so that nothing is reused too early                                                                                   |

The scene lane and the snapshot builder run beside this, at their own pace. In frames that are not routed to the render thread (menus over the world,
or with "Multithreaded engine" off), one thread runs both halves in turn (`SceneFrameStart`).

A render can repeat a ticket, and an update can go unrendered. A repeat takes no new scene. A ticket that nobody renders passes its one-shot inputs
on to the next.

### The schedule

An **epoch** is a part of the frame that is submitted at once. Epochs, their passes and their order are one table, `Schedule/Frame.cpp`:

| Epoch                    | Trigger                | What it does                                                                                                                                              |
| ------------------------ | ---------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `shadow`                 | `shadow-maps.after`    | Writes the frame values, culls and draws every shadow view and occlusion map                                                                              |
| `main.depth`             | `depth.committed`      | Portals, cull, depth draws, depth pyramid, second cull and draws; grass and tree LOD culls; fades, tree wind; the ray scene's builds; visibility readback |
| `reflection`, `fp.depth` | hosted by `main.depth` | The water reflection's faces, first person's depth                                                                                                        |
| `terrain-vt`             | `depth.committed`      | Extended Materials' terrain bake                                                                                                                          |
| `main.colour`            | `opaque.after`         | Cull, decal sort, grass and foliage lighting, colour draws                                                                                                |
| `forward`                | `blended.draw`         | Blended objects and refraction                                                                                                                            |
| `fp.colour`              | `fp.colour-render`     | First person's colour                                                                                                                                     |

- **Claims epochs.** The main and forward epochs decide the frame's claims (`EpochDef::claims`): a frame that claims an object must run the epoch
  that draws it.
- **A hosted epoch** has no submission of its own. Its passes sit in its host's, and the host has a recording for each combination of hosted
  epochs. Why: an epoch of its own costs entry and exit barriers and copies in every frame it draws.
- **Order inside `main.depth`.** The comments in `Schedule/Frame.cpp` give the constraints that the list does not show. For example, first person's depth comes after
  the depth pyramid, so that the arms do not hide the world.

### The frame start

DCLF is persistent. Once a frame has installed claims, no later frame withdraws them.

- **No waiting.** If a newer snapshot is not ready, the frame draws the one it has.
- **Adoption.** DCLF's scene is part of the **frame revision** (`RenderGraph/Frame/Revision.h`), the unit in which settings, graphs and scenes switch
  together. A snapshot is adopted with the graphs its recordings were made on. One that no longer fits is dropped and made again.
- **First frame.** The first claims are installed one render after the first frame whose epochs all had recordings.
- **Shader reload.** Every graph build pins the pipelines it binds. A reload builds new graphs beside the old ones, and a later revision adopts
  them with a scene recorded on them ([dclf-hot-reload.md](./dclf-hot-reload.md)).

### Main::Update's entry

All writes to the engine's scene happen at the entry of `Main::Update` (`EntryOwnership::AtUpdateEntry`). At that point the last update's jobs have ended and this
one's have not begun, so no animation job runs beside the writes. In order: the `kAccumulated` bits, room visibility, the fades, then the actors'
animation stamp. The order is declared in `SceneRenderer/Api/EngineEvents.h`.

### Load screens

A load is scene events like any other. The unloading world's detaches drop what was tracked, and the new world's attaches add what comes. The tables are not
written while the load is up.

**The hold** (`SceneRenderer/Render/LoadHold.h`) keeps the loading screen up after a load until DCLF can draw the loaded world. Without it objects would pop in.

- **How.** The engine ends a load by posting the loading menu's close. The hold keeps that message and posts it later. The menu stays open, keeps presenting, and
  pauses the game, while the world's frames run under it.
- **When it ends.** After two settled frames in a row: the publication holds every geometry the world had at its first frame, no object waits for a pipeline or
  texture, the claims no longer change, and no draw family or view is missing something. It also ends if nothing progresses for a while, and logs what still waits.
- **Engine work it runs itself.** References that stand in two rooms are committed by the engine in a game update, which the open menu stops. The hold
  runs that commit, or walls would appear only after it.
- **Without a loading menu**, and when the map opens, it holds the presents instead: the last frame stays on screen.

## Threads

### The design

DCLF starts no threads. Its work runs on CS's shared executor (`RenderGraph/Async/Lanes.h`):

| Lane                                         | Work                                                                                          |
| -------------------------------------------- | --------------------------------------------------------------------------------------------- |
| Scene lane (serial)                          | Applies events, updates the tables, publishes                                                 |
| Snapshot builder (serial, on the pool)       | Payload buffers and recordings for a publication                                              |
| Preparation pool                             | The scene lane's parallel parts, sampling and upload of the frame values, visibility decoding |
| Engine threads (loaders, physics, animation) | Run the hooked writers, which push events                                                     |
| Render thread                                | Frame points, commits, submission                                                             |

**The state graph** (`SceneRenderer/Runtime/SceneGraph.h`) is where DCLF states "this when that is ready". Four kinds of artifact have producers: a buffer that
grows (`BufferVersion`), a payload part's next version (`PayloadPart`), and a streamed texture's window and gate (`TextureWindow`, `TextureGate`).

What passes between threads outside a publication is a message: a `LatestSlot` when only the newest matters, an `EventQueue` when each one does. `EventQueue`
is a bounded ring that spills to a list when full. It never drops an event, because no consumer could rebuild what a lost one would have told it.

### Engine references

- **A pin is a reference on an engine object** that a capture takes so the object lives as long as DCLF may name it. Only objects in the
  world are pinned. Outside it an object may have no reference at all: the engine keeps a clone's root at a count of 0 while it builds it, and
  a pin would free it when let go.
- **The last reference is dropped on the main thread.** Engine destructors run physics teardown and crash elsewhere. DCLF hands references
  back through the retire queue (`Snapshot/Retire.h`), which waits until the GPU is done and no engine job runs. A worker may drop a reference that is not
  the last: the test and the decrement are one compare-and-swap.
- **An address is no identity.** A freed address is reused at once. What is keyed by an engine pointer holds the object, and index pool ranges
  belong to geometry slots, not to buffer addresses.
- **Materials are released through the engine's material manager** (`Coordinator::MaterialReference`). A plain smart pointer would delete the material and leave it in the
  manager's database, and a later load would crash.
- **Moved buffers** (`SceneRenderer/Gpu/MovedBuffers.h`). The memory of a mesh may be relocated. Each registry logs its moves, and whoever keeps addresses across frames follows
  the log. The old place keeps its contents until its last user is gone. Only the geometry row changes, not the thousands of objects that share it.

The rules for all holders are in [lifetimes.md](./lifetimes.md).

## The scene mirror, events and membership

### What is tracked

Everything under the attached cells' Static, Dynamic, MultiBound and Actor nodes (the **category nodes**), and a few roots beside them: the LOD root, the first-person skeleton, roots
that a feature registers, and the parentless roots in an interior portal graph's always-render list. Markers are not tracked. Water, sky, grass
and rain are not tracked objects but [draw families](#what-the-engine-still-draws).

### The scene mirror

The scene lane reads no engine memory. A hook captures the changed value on the writer's thread, and the event applies it to the mirror
(`SceneRenderer/Scene/Model/SceneMirror.h`, `SceneRenderer/EngineAccess/Capture/SceneCapture.h`).

- **Records hold no reference to a scene object.** Its address is a key, and a detach drops the records. They do hold the buffers and textures they name, a skin's
  mesh and the name, which the engine may let go of while a frame still draws them.
- **Only what holds still between writes is a record.** Transforms, bounds, fades and palettes are frame values.
- **Numbers decide the order.** Each capture and update takes a number before it reads. An older value that arrives late does not replace a newer one.
- **A changed record finds its readers by its fields** (`Coordinator::FollowRecordChanges`). A table says for each field whether the object must be classified, bound or shaded again.
  A new record field needs a line there.
- **An attach writes its parent too.** It records the attached subtree, and an edit of the parent's child list with the same number.

The rule behind this, and how to add a value, are in [engine-mirror.md](./engine-mirror.md).

### Events, not polls

The hooks push from any thread, and each push wakes the scene lane. What they report:

- **Structure:** attach and detach. The engine moves physics objects between a cell's dynamic and static nodes as they wake and sleep, as a detach and an
  attach. A geometry that is back by the end of the batch keeps its slot.
- **Properties and materials:** flags, material swaps, controllers, alpha, emittance.
- **Movement, hidden bits and switch nodes** (below), fade resets and placement snaps.

**A change that is both a record and a key is pushed record first** (`ChangeOrder.h`), and the lane drains the keys first. A key used up before its
record arrived would leave the object classified by the old value. Records go on a stack, where every finished push is visible. In a ring queue, a thread
stopped in the middle of a push hides the finished ones behind it.

**Plugins that write scene objects directly** can report it through [Scene writer framework](#scene-writer-framework) ([mod-compatibility.md](./mod-compatibility.md#reporting-writes-through-swf)). Some
writes that are common and not reported are handled here:

- **RaceMenu's body morphs** store a copied skin partition into the skin instance. `SkinPartitionWatch` notes each partition being copied, and compares the skins that hold
  its source until one has the copy.
- **XPMF's mesh swaps** store a new TriShape into a geometry and release the old one through the game. `MeshReleaseWatch` takes the release as the event:
  the shapes whose records name that mesh are compared on the main thread, and captured again when they have another one.
- **Buffers that a plugin maps and rewrites** draw from a copy that follows each write (`EnginePorts/Buffers/PluginGeometry.h`).
- **Hidden bits** that plugins store themselves are found by the hidden sweep.

### Movers by event

A static reference never moves in place: a script's move is a detach and an attach. So what moves is animated, simulated or owned by an actor. Move writers push the
key of the reference after the write. FrameValues samples only objects whose key moved in this frame or the last.

Transforms are not captured in the writers' hooks. A writer cannot know that it is the last one of the frame for its subtree, because the order varies
between job threads.

### Hidden bits by event

`kHidden` is bit 0 of `NiAVObject::flags`. Every engine instruction that can change it is patched with a call to a stub, which makes the store and reports a change
(`Features/HiddenNodes/HiddenStores.cpp`). Each object lists the nodes above it, so an event on a node finds the objects under it.

- **Hides that belong to a render are not scene changes.** The engine hides the player around the reflection's faces, for example. These bits are captured with the
  frame (`FrameGlobals::cullHidden`).
- **The world map hides the world by a value.** While its scene is up, the engine hides the category nodes of every loaded cell. The objects stay in the set, marked
  `kObjectMapHidden`, and `FrameGlobals::mapHidesWorld` (`SceneRenderer/EngineAccess/Capture/MapScene.h`) makes every view, the fades and the ray scene skip them. So
  nothing joins again when the map closes, and the world shows in that frame. When the map opens, the views wait for the first publication that was judged with the map open
  (`FrameView::MapHidesWorld`).
- **Plugins' own stores** are seen by no stub. The [hidden sweep](./engine-rules.md#the-one-exception-to-rule-6) finds them and makes them ordinary hidden events.

### Scene writer framework

The patches on the engine's scene writers belong to SceneWriterFramework (SWF, `extern/SceneWriterFramework`), not to DCLF. Any plugin can embed it, and all of them see the same
events. SWF owns the hidden, switch and fade stores, child edits, movers, and the calls that change properties, materials and controllers. DCLF
subscribes (`SceneRenderer/EngineAccess/Capture/SceneWriter.h`).

- **One provider.** Each copy of SWF in the process is a candidate. When SKSE has loaded all plugins, the newest copy is elected and hooks the engine for everyone.
- **Every site is checked before any is written.** A family of hooks whose sites another plugin changed is not installed. DCLF needs almost all families, and the game
  stops at load with the names of the missing ones.
- **Events run on the writing thread**, before and after the write.
- **After loading, SWF reads its patches back** and logs each one that another plugin rewrote.

Hooks that replace engine behaviour, rather than watch a write, stay DCLF's: the LOD gates, the fade writers, the tree list's loop.

### Switch nodes

An `NiSwitchNode` shows one of its children: a tree's detail levels, or a plant before and after harvest. DCLF draws an object under one while every switch above it selects
its branch.

- **The index stores are patched**, and a store that changes the index is an event. Only the thread that owns the world makes such events: a loader's subtree is
  not in the scene yet, and its attach brings the switches up to date.
- **The tree manager's loop stores a tree's switch twice** in one pass: the full model first, then the level by distance. The events are held until the loop returns
  (`Extensions::SwitchEventHold`), or trees past the near range would change level for one frame.
- **A selected child may be out of date.** The engine updates it when it culls the switch, which no longer happens. `FrameView::CatchUpSwitches` does it.
- **Offsets.** Read switch fields through `Engine::ReadSwitch`. CommonLib's members sit at the wrong offsets in a build for several game versions.

### Material writes

A write of a material captures it whole (`SceneRenderer/Shading/MaterialWrites.h`), and the lane evaluates its record again from the capture. Hooked are the controllers, the material
classes' own setters, terrain's noise texture store, and CS's PBR writers. The per-frame part of a material (texture offsets) changes no record
([Texture transforms and frame variables](#texture-transforms-and-frame-variables)).

### Eligibility and classification

Classification decides, from the mirror alone, whether and how an object is drawn (`SceneRenderer/Scene/Model/Eligibility.h`, `SceneRenderer/Shading/LightingDescriptors.h`).

- **The shader descriptor is derived from the property**, as the engine's `GetRenderPasses` and `SetupTechnique` do. Nothing waits for the engine to register a pass.
- **Bits that depend on the frame are set wherever they may apply** and dropped on the GPU, so that they need no second pipeline. An example is the sun's shadow bits.
- **Shadow-only objects.** An object that the main view refuses, but the shadow views accept, becomes a record that only casts.
- **A verdict stands until an event asks again.** A refusal is then made anew.
- **The engine's empty fade node** is a static object that means "no fade node". Terrain and object LOD point at it. It is recognised by its address (`Engine::EmptyFadeNode`).

### The DCLF set

The **set** is what DCLF draws. An object is a member in one or more **phases** (`SceneRenderer/Scene/Model/SceneSet.h`): main, casters, point light casters, the two occlusion maps, reflection, first person.

- **An object joins whole.** It becomes a member of all its phases together, when everything they draw it with is ready: pipeline, textures, geometry.
- **Membership is decided once per scene pass**, after all its changes (`Coordinator::CommitSet`), and published with the records it was judged on. So a claim always names something its
  publication can draw.
- **An object being changed keeps its old binding** until the new one is ready (`Coordinator::StageBinding`), so no frame lacks it.
- **Readiness is an event too.** A pipeline that finishes or a texture that arrives requeues the objects that wait for it.
- **An object that is not ready is not drawn.** It is a delay, reported as pending. A refused object is named in the log with the reason
  (`Coordinator::Refuse`).
- **A claim is not visibility.** An occluded member stays a member.

## The scene lane and publications

### One scene pass

A scene pass (`Coordinator::RunSceneWork`) takes the events since the last one, applies them, classifies and binds what they name, decides the set, and
publishes. A producer's push wakes it (`SceneRenderer/Scene/SceneWake.h`). A wake during a pass causes exactly one more. The frame neither starts nor waits for a pass.

**Prepare on the pool, apply on the lane.** Each heavy phase runs in two parts. The pool evaluates chunks from inputs that do not change, and each chunk writes only its own
results. The lane then stores them in chunk order. So slots, logs and counters have one writer, and the result does not depend on timing.

Example: a plugin swaps a mesh's shader property.

1. The SWF hook calls `OnSceneWrite`, which captures the leaf's records on the writer's thread (`PushLeafUpdate`).
2. `SceneTracker` puts them on its stack with a number taken before the read, and wakes the lane.
3. `CollectEvents` and `ApplyEvents` put them into `SceneMirror`. `FollowRecordChanges` lists what must be classified, bound or shaded again.
4. `ClassifyObjects` evaluates the object again. `BindObjects` binds it to its pipeline and material slots (a _join_). From then on it is a _resident_.
5. `ResolveLookups` fetches texture and pipeline indices. `CommitSet` asks `DecideSlot` whether everything is ready, and makes the object a _member_ or notes why it
   waits.
6. `PublishIfDue` publishes the tables and the set as one `ScenePublication`. The next frame that installs it draws the object.

### Persistent draw state

Everything built from the tables follows what changed, by log, and sends the GPU only what it lacks.

- **Slots.** Every tracked object keeps one slot for as long as it has a record. Geometries, pipelines and materials have slots with a generation and a reference count.
  A freed slot is reused only once no publication names it.
- **The change log** (`Tables::changeLog`) has an entry per changed slot with its causes. A reader keeps a cursor. One that fell too far behind reads the whole table.
- **Journals** (`ChangeJournal`) say which ranges changed since a content epoch, so a GPU buffer that holds an older epoch gets exactly those.
- **Kept arrays** (`KeptArray`) are split into chunks that readers share. The first write to a chunk that a reader still holds copies that chunk.

These come from OMS (`ORGModuleServices/Async/KeptState.h`, `SlotTable.h`).

### Publication

A publication (`ScenePublication`, `SceneRenderer/Scene/Model/Publication.h`) is immutable: the tables, the claims, the texture and pipeline lookups, and the settings it was made under.

- **Recordings are made from one publication alone.** They never mix its tables with what the frame has installed.
- **The publication log** carries what must not be lost when the builder skips a publication: joins and leaves, movers that came and went, switches applied. The frame start
  walks it up to the newest.
- **A pooled copy, not a new one.** Publishing brings an older copy of the tables up to date by replaying the logs.
- **Pace.** A pass publishes when the builder has taken the last publication. Otherwise its changes go out with the next.

**Retirement.** Slots, references and buffers that a publication names return to use once no publication up to it lives (`RetirementChain`). GPU memory has
[its own clock](#pooled-versions-and-the-retirement-clock).

## Payloads, FrameValues and pooled versions

### The payload

The snapshot builder (`SceneRenderer/Render/Snapshot/Snapshot.cpp`) turns a publication into a **payload**: object records, extras, geometry rows, material rows, pipeline rows,
the scene list, and shadow material rows (`SceneRenderer/Render/Payload/PayloadVersions.h`). Each part is a chain of buffer versions.

- **A part that did not change keeps its version.** A changed part gets a new version: a GPU copy from the last one, plus an upload of the changes on
  the upload queue. So each change crosses PCIe once.
- **A snapshot is posted only when all its parts are ready on the GPU**, and its recordings are made. A frame never waits for one.
- **The resident region** (`ResidentRegion`) keeps the whole scene's draw inputs between builds. An object's entry changes when the change log names it or when the
  verdict on its material and pipeline pair moves. A pair can draw only if its row holds everything the shaders read.

### FrameValues

FrameValues (`SceneRenderer/Gpu/FrameValues.h`) are the values that make a frame's draws its own: placements (world matrices and bounds), bone palettes, shading values, and
rows that features register.

1. **Sampling.** The game half starts a job on the pool with a cut of the scene's values. It samples what moved.
2. **Upload.** Every render starts an upload job. It blends the last two samples to the presentation time ([render-thread.md](./render-thread.md#presentation-interpolation)), turns
   billboards to the drawn camera, and writes the changes into staging memory.
3. **Scatter.** `FrameValuesScatterCS` copies them into the row buffers, first in the shadow and depth epochs.

- **The GPU waits, the render thread never does.** The job signals the frame's timeline from the CPU when its staging is written, and only the scatter's batch waits for it.
- **The staging exists before the batch is submitted.** The GPU sees memory made after a submission only in later submissions. A region that the job allocated itself would
  be a page fault.
- **A draw never reads past a row buffer.** Rows past its size wait for the revision that has a bigger one, and a value that names such a row keeps its old bytes.
- **A freed row is reused late.** A repeated render may draw older shading values with newer rows, so a row keeps its contents until no upload can name it.
- **Late poses.** Improved Camera hides first-person parts after the shadow maps, by scaling their nodes. The depth commit looks for that, and the next frame uploads a second set of rows with the
  parts hidden, which only the epochs after the shadows use (`SceneRenderer/Api/LatePoses.h`).

### The scene index

FrameValues' jobs do not read the engine either. The write hooks also log each value they see: placements, bounds, fades, shading inputs. One serial lane, the **composer**, makes two things from
the logs (`SceneRenderer/Gpu/ScenePublish.h`):

- **The scene table**: the values as of one point, a **cut**. The main thread sends a cut when it has adopted what the sampling job's plans name. A job works on one table,
  so two rows of a job cannot see two states of a node.
- **The scene tree** ([below](#the-scene-tree)): who hangs under whom.

How the logs stay correct without a lock:

- **A hook takes a ticket, then reads.** Of two hooks that race, the one with the higher ticket has read both writes. The lane keeps the highest ticket, whatever the order in
  which values arrive.
- **An object that another thread attaches at that moment can be missed.** The hook then logs the key, and the lane finds out who came in and is owed a read.
- **An object that left may be freed and its address used again.** The tree holds each object until no version that names it is read, and an entry that left no longer answers.

**Lights** have a lane of their own (`SceneRenderer/Gpu/SceneLightLane.h`), on the main thread, where Light Limit Fix reads them.

`CS_DCLF_VALUE_CHECK=n` compares the values, skins' palettes among them, with the engine's at every n-th cut and finds writes that no hook reported.

### The scene tree

The tree (`SceneRenderer/Gpu/SceneTree.h`) has one entry per scene object with a link to its parent. It answers which reference owns an object, which nodes are above it, and in what order the geometries under an
ordered node come. Only the composer's lane changes it. Readers pin an immutable version.

Messages may arrive in any order, with the same result as in the order of their numbers. A detach is therefore two messages, one numbered before the engine's change and one after:
another thread can still capture the child in between. `CS_DCLF_TREE_CHECK=n` compares the tree with a plain one that gets the same messages.

### Texture transforms and frame variables

Some material values move every frame: the texture offset of scrolling water, or the colours that effect controllers animate. They change no record. The payload lists where they are, FrameValues
sends them, and a pass at the start of the depth epoch (`texture-transforms.apply`) writes a copy of each animated material row for this frame. The culling shader points a draw at the copy when its
row has one. The installed payload is never written, because frames in flight share it.

The game half keeps the texture transforms between updates and reads again only the materials that were written, and those that still move
(`TexcoordFollow.h`, over `SceneRenderer/Gpu/TexcoordRecords.h`). The frame variables are read in every update, because other plugins store an effect's colour
into its material with no hook that says so. `CS_DCLF_VALUE_CHECK=n` compares the kept transforms with a full read at every n-th one.

### Pooled versions and the retirement clock

All growable buffers are versions in pooled memory (`SceneRenderer/Gpu/PooledBackings.h`).

- **The clock** (`RenderGraph/Async/Retirement.h`) advances when the GPU completes a frame, and is not a count of frames. A frame binds what it read to its last
  submission, and memory is reused once the clock has passed it.
- **Work may wait only for work that is already submitted.** Before the present, the frame's own work may not be. `SealedGpuPoint()` names the last point that is safe to wait for.
- **Shrinking.** A buffer that the scene used at most a quarter of for some seconds goes back to a size that fits (`CS_DCLF_SHRINK`).
  The index pool, the grass instances and the posed foliage have rules of their own (`TableSizes.h`). Each waits for an event, because a new version costs a copy or an
  upload, and stays as it is when video memory has no room for both versions.
- **Destruction** happens on the graph's cleanup lane, never on the render thread.

### Descriptor ownership

A descriptor slot is free as soon as its last owner goes. Nothing in ORG waits for the GPU there. So the rule is:

> **A descriptor index written into GPU-visible bytes is owned by those bytes.** It lives until they are overwritten, and every submission made while they are current holds it.

- Rows hold descriptor indices only as `OwnedRow` (`SceneRenderer/Gpu/OwnedRows.h`), which keeps the texture's owner with the row.
- Uploads record the owners of the range they write (`SceneRenderer/Render/Payload/Uploads.h`).
- Each submission's owners are collected in one way (`ExecutionOwners`).

Breaking it shows as one frame with another texture on an object.

### The scene's set

No table has a fixed capacity. All buffers that recordings bind are one set (`SceneBufferSet`, `SceneRenderer/Render/Resources/SceneBufferSet.h`).

1. A revision states what it needs: units per buffer, from the publication's tables (`SceneRenderer/Render/Revision/Requirements.cpp`).
2. If a buffer is too small, a new version is made as graph work, and the revision waits. The frame does not.
3. The **sealed set** names one version of every buffer. Recordings are made against it, and the frame adopts it with them.

The sequence buffers can hold every draw the scene can produce. A bound past the device's limits is a hard failure, never a silent drop.

## Epochs and the graph

### Revisions and recordings

A **revision** is a scene snapshot with a recorded command list per epoch (`SceneRenderer/Render/Revision/`). Recordings are kept and submitted again as long as their shape holds.

- **The shape** is everything a recording depends on: buffer versions, capacities, pipelines, viewport. It never contains a frame's values.
- **A commit** (`SceneRenderer/Render/Epochs/`) writes the frame's values into **latch blocks**, small buffers that the recorded commands read. It builds and compares nothing.
- **Everything per frame goes into a buffer.** A value in a pass's shape would record the pass again in every frame.
- **A graph per epoch.** A change of cell kind or pipeline rebuilds only the epochs it concerns, off the render thread.

### One epoch for every shadow view

All shadow views and occlusion maps are in one epoch, with one culling dispatch and one set of copies, since each epoch and each pass has a fixed cost. A view slot without a view in this frame gets an empty latch and
draws nothing.

### Queues and submission

Fade state and tree wind run on the async compute queue in the depth epoch. They compute the **next** frame's values: two buffers alternate, and the
draws read the one from the frame before. If a consumer followed in the same frame, the graphics queue would have to wait for the compute queue.

### Buckets

A draw needs its pipeline bound. The GPU path records one counted indirect draw per pipeline, a **bucket**, in every pass and view. A device without
counted indirect draws uses the [CPU-driven pipeline](#the-cpu-driven-pipeline) for every cell.

A recording holds the version of the main pipeline set it was made with (`SetVersion`), so its pipelines live as long as it does.

## GPU culling

### The scene list and view masks

Every view reads the same list, with one 64-byte `DrawInput` per object. Its mask says which views the object takes part in (`kView*` in `SceneRenderer/Render/Resources/GpuLayouts.h`): main, each kind of shadow, the
occlusion maps, reflection, first person, decal, forward, refraction, water. A view's latch names its bits, and an input with none of them is dropped first.

### BuildDraws

`package/Shaders/SceneRenderer/BuildDrawsCS.hlsl` culls the inputs and writes the draws. The tests, in order:

1. the view's bits, then flags such as "casts no shadow";
2. the frustum. Corners behind the eye count, because the test is made before the divide;
3. the portals of the room it is in ([Portals](#portals));
4. fades: an object whose root is faded out is dropped, and so are its decals. A decal past its distance fade is dropped too;
5. occlusion, in the main view.

The cull uses the camera without its subpixel offset, so that verdicts do not flicker with it. `CS_DCLF_CULL` picks `off`, `frustum` or `occlusion`.

### Two-phase occlusion and the HZB

1. Phase 1 tests objects against the **HZB** (a depth pyramid that holds the farthest depth per texel) of the last frame, and draws those that pass.
2. The HZB is built from that depth.
3. Phase 2 tests the rejected objects against the new HZB and draws those that turn out visible.

The colour pass draws exactly the set the prepass decided, with the depth test EQUAL.

- **Bounds are made 5% larger** in the test, for wind and skinning that move vertices past them.
- **First person is not in the HZB**, so the arms hide nothing.
- **The HZB is built in one dispatch** with AMD's FidelityFX SPD.
- In interiors the CPU-driven pipeline replaces all this. In the graph, `GraphConditions` (`SceneRenderer/Render/Epochs/GraphConditions.h`) says which passes a cell needs.

### Draw outputs

- **A draw is a `DrawSequence`** of 136 bytes: pipeline index, push data, vertex views, index view, and the draw's arguments. In push data are the addresses of its pipeline and material rows and its object word.
- **The index pool** (`SceneRenderer/Render/Resources/IndexPool.h`) holds a copy of every mesh's 16-bit indices, so bucket draws of many meshes share one index buffer.
- **Colour draws are grouped by pipeline**: BuildDraws appends each one to its set index's bucket, and a bucket is one indirect draw. A decal bucket is then sorted into the engine's order.
- **Both passes use the same depth range** as the main pass. The engine's depth pass uses another, which would break the EQUAL test.

## Ownership

The engine's game code still reads results of its renderer: whether an object was in view, how far it faded, whether a room is visible. DCLF computes these and writes them back.

### Toggles

The menu's options for DCLF (`SceneRenderer/Settings/Toggles.h`) take effect with a publication. The scene pass works under the new set, and frames keep the set of the publication they have installed. So
nothing disappears during a change.

### The entries DCLF has whole

`EntryOwnership` (`SceneRenderer/Handoff/EntryOwnership.h`) knows for each reference's root whether DCLF draws everything it shows. For those DCLF writes what the engine's cull would have left on the nodes.

### kAccumulated from visibility events

#### What kAccumulated means

`kAccumulated` is bit 26 of a node's flags. The engine's cull sets it on what the main camera sees: in the frustum, through the portals, not hidden. Occlusion by the HZB is not part of it, since the engine has none. Its readers are
the update gate of animated references, the tree clock and the dynamic lights.

#### The visibility events

A pass at the end of the depth epoch (`core.z.visibility-events`) compares each verdict with the one it last reported, and appends only changes to a list. The list is copied to the CPU
(`SceneRenderer/Render/Readback/Readbacks.h`), and a task decodes the batches in order.

- A region of the readback is read only when its copy holds the stamp of the run last committed there, so nothing waits for the GPU.
- A region holds its frame's tables until it is read. It is read when its frame's GPU work completes, also when no later run uses the region
  (a pipeline switch, a load, a graph rebuild).
- A change that does not fit stays unreported on the GPU and comes again in the next frame, while the list grows.
- Both sides start again together when a world ends, and when the reported words grow (`resetEpoch`).

#### kAccumulated written by DCLF

At `Main::Update`'s entry DCLF sets the bit on what was in view in either of the last two decoded frames, and clears it on the rest. After a camera cut every owned root counts as in view
until the first verdict from the new place arrives (`SceneRenderer/Render/CameraCuts.cpp`). The writes are atomic and skipped where the bit is right.

### Room visibility, the tree list, the actor stamp

- **`Main::IsRoomVisible`** is answered from DCLF's own portal walk (`Features/Portals/RoomVisibility.h`).
- **The tree manager's loop** picks trees' detail levels from a cull result. DCLF supplies it around the call (`Features/TreeWind/TreeList.h`).
- **Actors** update their animation at full rate only when a stamp says that they were drawn. DCLF sets it for actors whose bound lies in one of the frame's shadow views (`Features/Actors/ActorRate.cpp`).

### Accepted differences

- **Lag.** A new object appears a frame or more after its attach. A changed material shows when its publication is adopted.
- **Order of blended decals.** Within a decal group, order holds within each pipeline. Overlapping blended decals of different pipelines may come out in another order than the engine's.
- **Fades** in the shaders are one frame old.
- **Tree clocks** always advance. The engine advances only trees it sees.
- **Depth across compilers.** No test may depend on two different compilers' code giving the same depth. DCLF owns the depth of what it draws.

## Shading: materials, constants, rows and bindless

### The material port

The engine's `SetupMaterial` is ported as a pure function: `MaterialPort::Evaluate(MaterialSnapshot, MaterialFrame)`
(`SceneRenderer/Shading/MaterialPort.h`, `MaterialPortVanilla`, `MaterialSources`). It runs on any thread and reads no engine object. The scene lane
keeps the newest snapshot of each material and evaluates records from it.

Where each input comes from:

- the material's own fields: captured when they are written ([Material writes](#material-writes));
- the texture transform: the frame's, patched on the GPU ([Texture transforms and frame variables](#texture-transforms-and-frame-variables));
- the shader object and globals (snow rim light, character light, LOD parameters): one evaluation per signature (`MaterialSources::Signature`),
  written only when the values move;
- textures a feature binds in its material setup (TruePBR's t80-t91, Advanced Skin's t71 and t74): feature textures of the material record
  (`Extensions::FeatureTextureRegister`). A register that is not listed falls through to the frame's record, where it is empty.

Some constants drift with the time of day but no Lighting stage reads them (`IBLParams`, the fog colour). A record keeps its first value
(`KeepUnreadFloats`, `KeepTechniqueFog`). Otherwise every material would get a new version in every frame.

### Frame constants

- **PerGeometry.** `GeometryPort` makes a pipeline's PerGeometry block from the frame's sample. Only the values that change per frame (sun, ambient)
  are written again. A block is shared by every object of the pipeline, so whatever differs per object is in the object's rows.
- **The frame's blocks** (`SupplyFixedBlocks`, `SceneRenderer/Render/Epochs/MainEpochs.cpp`): the PerFrame block from CS's frame camera, SharedData and
  the feature data from CS's state.
- **The frame's lighting** (`DCLFFrameLighting`, PS b13) and **fog** (`DCLFFrameFog`, VS b13), written by each commit.
- **Frame data** (`Api::FrameData`): structured buffers whose contents a feature gives from the CPU.
- **D3D12.** The frame record is also a constant buffer there, so the frame textures' heap indices are constants of the draw. Vulkan reads the record
  through its pushed address.
- **Comparison.** Constant blocks are compared bit for bit (`ConstantBlock::SameBits`). A component the engine does not write holds a NaN pattern
  (`kUnwrittenBits`) and is uploaded as zero.

### Point lights without Light Limit Fix

With Light Limit Fix, Lighting reads its clusters. Without it, the engine gives each pass its own point lights, which a block shared by a pipeline
cannot hold. DCLF puts the frame's lights in one table instead (PS b3, `Common/DCLFPointLights.hlsli`, up to `kPointLightTableLights` rows,
`Features/LocalLights`). The pixel stage selects the draw's lights from it (`DCLFSelectPointLights`): the shadow lights whose bit the draw carries, then
at most seven plain lights whose sphere meets the object's bound.

Shadow lights come first in the table: the shader takes a draw's first `ShadowCount` lights as its shadow lights and reads a mask channel for each. The
order can differ from the engine's, which assigns lights by room, so a draw near a room boundary or under more than seven lights can take other lights.

### Rows and bindings

A draw binds nothing. Its push data names its rows, and the rows name textures and samplers by heap index. These are the per-object rows
(`SceneRenderer/Shading/LightingConstants.h`, read by `package/Shaders/Common/DCLFObjects.hlsli`):

| Register   | Row                          | What                                                                                                         |
| ---------- | ---------------------------- | ------------------------------------------------------------------------------------------------------------ |
| t127       | `BindlessObject`, 64 B       | structure only: flags, fade root slot, alpha test reference, palette offsets, extras offset, a feature block |
| t126       | extras, 16 B rows            | static extras: land blend, projected texture parameters                                                      |
| t123       | `BindlessPlacement`, 160 B   | FrameValues': World and PreviousWorld, bound, sun entry, forward sort key                                    |
| t122       | palettes, `float4` rows      | FrameValues': a skin's current and previous bones, particles' corners                                        |
| t121       | `BindlessShading`, 128 B     | FrameValues': the values that controllers write, such as material alpha and emittance                        |
| t124       | tree wind                    | [Tree wind on the GPU](#tree-wind-on-the-gpu)                                                                |
| t120, t119 | fade states, fade roots      | [Fades on the GPU](#fades-on-the-gpu)                                                                        |
| t118       | scene depth for soft effects |                                                                                                              |

Positions in the rows are absolute. The vertex stage subtracts the drawing view's eye, so one set of rows serves every view.

What a main draw is given:

- **Per draw:** 24 push words (`kDrawPushWords`): the pipeline row's and the material row's addresses, the object word, two vertex buffer views, and the
  addresses of the constant blocks inside the rows. The object word holds the object index, the local shadow lights and `kObjectSunMiss`.
- **Per material:** a `MaterialRow` (1024 bytes): the `PerMaterial` blocks, and the heap indices of its textures and samplers.
- **Per pipeline:** a `PipelineRow` (2048 bytes): the technique, geometry and permutation blocks, and the vertex layout.
- **Per pass:** the addresses of the frame's blocks and of the frame record, which holds every other texture and sampler.

Shadow draws name a smaller material row (the vertex constants and the diffuse texture) and the object word; the view's blocks are pushed once per view.

Rows are kept across frames. A row is written again only when its key changes. A row holds only indices, so its bytes do not depend on where it lies.

### Frame graph textures

A texture that a feature makes in the render graph reaches DCLF's draws by its published id ([render-graph.md](./render-graph.md)). An integration
registers the shader register and the ids it can hold (`Api::FrameTexture`, `SceneRenderer/Api/FrameBindings.h`):

- `graphResources`: the ids the register can hold. A register that can hold either of two textures lists both.
- `graphId`: names the id for this frame.
- `standingGraphId`: what an earlier frame left, for when `graphId` is empty. The reflection faces do not read it.
- `facesGraphResources`: the ids the reflection faces read. The faces are drawn before most producers run, so they read the previous frame's contents.

Rules:

- Every pass declares each registered id at setup, so the set never grows during play.
- A register from t16 up that a program reads needs a registration. Without one the game stops, and the message names the register
  (`Extensions::UnprovidedFrameRegister`).
- Buffers are registered the same way (`Api::FrameGraphBuffers`).

The log names each source once per reader and register: `[DCLF] frame texture <name> (t<n>) reads the graph resource '<id>'`.

### Object rows

The object row holds only structure, so a moving object does not change it. What moves is in the placement and shading rows. The shaders read all
three as structured buffers, indexed by the draw's object word.

### Vertex pulling and identical positions

Every DCLF vertex stage reads its vertices from buffers itself. No pipeline has vertex input state. Why: the scene's pipelines
span every vertex layout, and one bucket can then draw objects of different layouts.

- The layout comes from the pipeline row. An attribute the layout lacks reads (0, 0, 0, 1), as the input assembler gives (`DCLFHasAttribute`).
- What a stage reads is a mask kept by hand beside its defines (`VertexAttributesOf` in `ShaderPrograms.cpp`, `DCLFPulledInput` in the shaders). The two
  must match.
- **The Z-prepass and the colour pass must compute bit-identical positions**, because colour tests EQUAL. Both builds decode through one function
  (`DCLFPulledInput`), and the position math is `precise`. 8-bit attributes decode through `DCLFUnorm4`, which rounds as the hardware does. `x / 255.0`
  is off by one unit on some inputs.
- `DCLF_DEPTH_ONLY`, the Z-prepass's pixel stage, returns right after the alpha test.

### Shader programs and pipelines

- `SceneRenderer/Gpu/Pipelines/ShaderPrograms.cpp` compiles the game's shaders with DXC, to SPIR-V or DXIL, with the defines of CS's shader cache plus
  DCLF's own (`DCLF_BINDLESS`, `DCLF_PULLED`, `DCLF_DEPTH_ONLY` and others).
- CS's shader compilation also requests DCLF's stages, so they exist before the world is drawn. A stage or pipeline built later gives a warning that names
  what the precompile missed.
- Blend, depth and raster state follow the engine's own states for the pass. An attachment the pixel stage does not write gets write mask 0.
- **Textures** (`EnginePorts/Textures/GpuTextures`). `Request` never creates a view on the calling thread, because that can block in the driver for
  milliseconds. An object whose texture is pending is not drawn yet.
- **Buffers.** A buffer that a plugin can map is drawn from a followed copy (`PluginGeometry`). One without a copy is refused
  (`Ineligible::UnstableBuffer`).

## Fades and LOD cross-fades

### Fades on the GPU

The engine fades an object at its fade node: `currentFade` steps when the main camera's cull visits the node. DCLF has no such visit, so a compute pass
steps the fades (`Features/Fades`, `FadeStateCS.hlsl`).

- **Fade roots.** Each fade node that a member draws under has a slot (`FadeRootStatic`), written as members join and leave. An object's record names its
  root's slot.
- **Seeds.** A new or changed root is seeded from the node's own values, sampled at the frame start before the engine updates the node, with the first
  `OnVisible` applied (`FadeState::FirstUpdate`), since it is drawn before the pass has stepped it. Each seed has a generation. A state or an event of an older generation is dropped.
- **The pass** (`fades.state`) runs on the compute queue in the depth epoch, one thread per root. It ports `BSFadeNode::OnVisible` and the leaf and tree
  versions, and first repeats the engine's cull test for the root, room portals included. The GPU copy of the state machine stays equal to the engine's only
  on equal inputs.
- **One frame behind.** The pass writes one of two outputs by frame parity, and the draws read the other. So nothing waits for it, and the Z-prepass and the
  colour pass read the same value.
- **Alpha.** Every draw multiplies its alpha by its root's fade (`DCLFAlphaFade`). The alpha test's reference is scaled too, so a fading cut-out keeps its
  shape.
- **Decals** also fade by distance, at the engine's `fDecalLODFadeStart` and `fDecalLODFadeEnd`: by their fade node's LOD metric, or by their own bound when
  they have no fade node (`Shading/LodFade.h`, `DecalLodFade`). The pixel rows multiply the fade into the alpha. A blended decal fades smoothly. An opaque one
  stays whole between the two distances, where the engine blends it, and is dropped at the second.
- **Animated references** get fade updates outside the cull in the engine. A hook records them (`Features/Fades/FadeWriters.cpp`), and the frame ticket carries
  them to the pass.
- **`Features/Fades/FadeState.cpp`** is the same state machine in C++. The CPU-driven pipeline and the forward family use it.

**Blended fades.** While a member's root fades and the fade is not a screen-door one, the engine draws the object blended. DCLF gives it a forward binding for
that time. Two things differ from the engine: a fading part writes depth when its property asks for it, and the parts of one root sort as one group at the
fade node's centre (`StoreForwardSort`). Without that, an actor's back parts show through its front.

An opaque decal on a fading object is blended too, as in the engine, and whether or not the object fades by screen door (`DecalFading`). It moves from the
opaque decal group to the blended one while the fade lasts.

### DCLF as the single fade writer

DCLF is the only writer of the fade nodes it draws under. `Features::Fades::FadeWrittenByDclf(node)` says which those are. The engine's `OnVisible` functions
and the animated fade update are detoured. For such a node they keep the engine's control flow and store nothing. They are detours and not vtable
patches, because the port compares vtable slots with the engine's addresses.

The engine still reads the nodes: tree LOD hiding, animation gates. So the pass reports milestones (faded out, fading, faded in, a LOD step) as events in a
buffer (`cs.dclf.fade-events`). A task reads them back, and the game thread writes them onto the nodes at `Main::Update`'s entry
(`Features/Fades/FadeWriteBack.cpp`).

A plugin that writes a fade reports it through SceneWriterFramework. That seeds the root again.

### LOD cross-fades

While a root crosses LOD levels, the main views also draw what the next level adds, with the cross-fade factor as alpha (`kObjectCrossfadeCopy`,
`BuildDrawsCS.hlsl`).

### Skins as one mesh

The engine draws a skin partition by partition, because its palettes held few bones. A skin's partitions share one vertex buffer and the skin's bones, so DCLF
draws them as one mesh (`SceneRenderer/EngineAccess/SkinMesh.h`).

- The index list is made once per set of shown partitions, from the partitions' indices. A dismember change selects another list.
- The list is sorted by LOD level, and each level draws a prefix of it.
- A skin with nothing shown stays a member and draws nothing.

`SkinIndices.h` holds the rules without engine types, and a CPU test covers them.

## Object classes

Each class is a feature under `Features/`, built on Core's contracts ([dclf-layout.md](./dclf-layout.md), "The extension points").

### Opaque Lighting objects

The base class: geometry with a Lighting property, opaque or alpha tested, drawn in the Z-prepass and the colour pass and cast into every shadow view the
[caster rule](#the-caster-rule) admits.

- The rarer shape types are drawn as the engine's dispatcher draws them: LOD tri-shapes by level, sub-index shapes by segment, line lists with line pipelines.
- A multi-index shape's second pass is a pass layer ([Decals and pass layers](#decals-and-pass-layers)).
- Hair with projected UV is drawn without the projection. The engine does not write the projection's constants for the Hair technique.

### Ordered nodes

A `BSOrderedNode` orders only the blended leaves under it (waterfalls, for example). Its opaque leaves are ordinary objects. A blended leaf's sort key is the
node's live centre and the leaf's place under the node (`BindlessPlacement::forwardSort`). The node's centre moves when another child moves, so such a leaf
is sampled as a mover even when it is still.

### The forward epoch

Blended objects are drawn after the opaque ones, sorted back to front (`Features/Forward`, epoch `forward`). The post-resolve reaches the epoch's point after
the water, or before it while the camera is under water.

- **What goes in:** blended Lighting, blended effects, particles, particle shader geometry, billboards, and refraction.
- **Pipelines.** The engine's blend and depth flags. Two colour targets: the main colour and the TAA mask, which TAA and the upscalers read. Lighting and
  particle shaders write the mask as the engine's do; effects do not.
- **Always culled, sorted and recorded on the CPU**, also in a GPU-driven frame. Why: a GPU sort can only sort within one pipeline's range, and flames, smoke
  and logs of different pipelines interleave. Pool jobs cull and the render thread sorts and records in the late pass `core.forward-direct`.
- **In a GPU-driven frame** the forward family has its own view lists (`ViewBatchInputs::forwardOnly`) and steps its roots' fades in states of its own. It
  reports nothing back: `FadeStateCS` stays the authority there. It has no occlusion test, so hidden objects cost a depth test.
- **The fog's flag.** Lighting's forward stage applies fog and fade only with `FrameParams.z` set, which the engine raises for its blended draws. DCLF always sets it
  in the colour commit's block, which the forward draws share (`MainEpochs.cpp`). The colour pass's own Lighting does not read it.
- **Block-out hosts.** Some effects cut holes into their host, such as a dissolving body. The holes' depth is drawn right before the epoch, a little nearer than
  the host, and the host then fails its depth test in them. The epoch draws the hosts first (`kLaneBlockOutHost`).

### Refraction

Refracting geometry (heat haze, invisibility) has no colour pass. The engine draws its normals into `kREFRACTION_NORMALS`, and the image-space pass
`ISRefraction.hlsl` warps the image with them. DCLF draws the normals in the forward epoch, after the blended draws, with Utility's `RenderNormal` technique
(`DCLF_REFRACTION`). The target is cleared to (0.5, 0.5, 0, 0), depth is tested and not written. First person's refraction follows in its own view.

### The Effect shader in the forward epoch

`Features/Effects` ports `BSEffectShaderProperty`: material, descriptors, program family (`Effect.hlsl`), and hooks on the controllers that animate its values.

- Static, skinned, decal, projected and wireframe effects are drawn, and weapon blood.
- The controllers write `BaseColor` and the falloff every frame. They are frame variables, so those writes change no material record.
- The variant with lighting reads Light Limit Fix's clusters, or the point light table without it.
- Effect decals draw in the [decal groups](#decals-and-pass-layers).
- Some skins have an effect whose descriptor is not skinned (dogs' eyes). They draw with the geometry's own transform, as in the engine.

#### Particle lights

Light Limit Fix turns glow sprites with a config in `Data\ParticleLights` into lights. No engine pass draws them, so
`Integrations/LightLimitFix/ParticleLightSprites.*` lists the resident sprites. The lane that makes the frame's rows copies their placement and colour, and
`LightLimitFix::UpdateLights` reads the newest copy. A sprite whose config says `Cull=true` stays tracked but is not drawn (`kVetoHold`).
The world objects that Physical Sky's storms replace are held out the same way (`Integrations/PhysicalSky/StormReplacement.*`).

#### Opaque effects

An effect with no blending draws through the first decal group with blending off, and the decal depth pass writes its depth. One that does not test or write
depth draws in the forward sort instead.

#### Material alpha

A material whose base alpha is below one is blended, whatever the alpha property says. A controller can move the alpha in every frame, so the record holds only
whether it is below one. A write that crosses one has the object classified again.

#### Falloff without blending

An effect with falloff and no blending is still a forward draw, with blending off. While it fades the engine blends it, and DCLF does not.

### Particles

Effect-shaded particle systems are drawn in the forward sort (`Features/Particles`).

- **Writer.** A thunk after the system's update copies its particles into a triple-buffered record. It takes no lock, waits for nothing and holds no engine
  reference.
- **Reader.** FrameValues' producer expands the newest record into the frame's palettes, faced to the frame's camera with the engine's sort and fade: five rows
  a particle. `Effect.hlsl` reads the corners from there (`DCLF_PARTICLE_PULL`). It stays on the CPU because the quads are sorted for blending, and
  aligned ones take their axes from the particle before.
- **Strip systems** (`StripRows.cpp`): the same, with a ribbon's points. They do not face the camera.
- **Master systems** (`MasterParticles.cpp`: torches, mist, blood sprays) hang under no parent. The particle manager lists them and removes one whose
  reference count falls below 3, so DCLF tracks them by key and holds no reference.
- **Mesh systems** (`MeshParticles.cpp`): each particle is a mesh under a node that the system's data holds. DCLF draws the meshes as ordinary objects.

### Particle shader geometry

The glow of a `TESEffectShader` on an actor (`Features/ParticleShader`). Its writer copies the quads, the property and the transform after each update. It
draws last in the forward epoch (`kLaneForwardLast`), as in the engine. Rain and snow are `Features/Precipitation`'s.

With Linear Lighting on, a draw that blends by a source alpha that is not premultiplied has its alpha decoded (`LinearLighting::DecodesSourceAlpha`,
`kRasterSourceAlphaBlend`).

### Billboards and aligned particles

What hangs under an `NiBillboardNode` is turned on the CPU to the camera the render draws with (`SceneRenderer/Gpu/PlacementRows/BillboardRow.h`). Every pass
then reads a finished placement row.

- The sample holds the transforms before and between the billboards. The turn is each upload's last step, after the presentation blend. So the blend
  interpolates unturned transforms, and a still object is sampled once.
- Shadows read the same row: the main camera's turn, as in the engine.
- A skin under a billboard has its bones turned with it.

### Deferred ranges

Objects that the colour epoch culls once and the passes of a CS stage draw later (`SceneRenderer/Api/DeferredRanges.h`). Water uses both ranges: range 0 is its mask
and range 1 its surface. The deferred+water stage draws them, and under water the sun stage draws the surface.

- A water object is in no depth pass, so it is not in the depth pyramid either.
- The draws are plain indirect draws, one per pipeline and stencil reference, because the reference cannot change inside one indirect draw.
- A registration can name several target sets and a second program (water's surface seen from below). All pipelines are built before the object joins, and the
  water batch chooses.

### Decals and pass layers

Decals and the second passes of multi-index shapes are drawn after the opaque objects, in three groups: opaque, blended, layers (`Features/Decals`).

- **No occluders.** A decal is never in the depth pyramid. It is culled once, in the colour epoch.
- **Order** (`Features/Decals/DecalOrder.cpp`). Overlapping decals need a fixed order. DCLF derives it from the scene's structure and sorts again only when the
  member decals change. It does not copy the engine's order of the frame, which changes when an earlier root is hidden.
- **The decal depth pass** draws opaque decals' depth first. The host's fragments under them then fail the EQUAL test before they are shaded.
- **Depth bias.** Decals keep the engine's bias mode. Their vertex stages also move them a little toward the eye (`DCLFDecalNudged`). The bias covers grazing
  views, and the offset covers head-on views far from the origin.
- **Pass layers.** A shape's base and its layer join together. If the layer cannot be drawn, the shape is refused (`Ineligible::MultiIndex`).

### Skinned objects

DCLF runs no skeleton. The engine updates each skin's `boneMatrices` once a frame. FrameValues samples them into the palettes, where they stay absolute. A
palette holds up to 256 bones.

### Trees and actors

Most trees are skins under a `BSTreeNode`, with a switch node that selects the LOD level ([Switch nodes](#switch-nodes)).

#### Tree wind on the GPU

In the engine the tree manager advances each tree's clock, and `SetupGeometry` makes the wind parameters from it. DCLF does both in a compute pass
(`Features/TreeWind`, `TreeWindCS.hlsl`).

- Each tree node has a static row, seeded from the node when a member first draws under it. The pass keeps its clock and advances it once a frame.
- It writes one of two buffers by frame parity, and the draws read the other. So the Z-prepass and the colour pass read the same wind.
- A record holds its slot and the listing's generation. When the generations differ it uses the values it joined with.
- **Only references whose base form is a tree form sway.** Never read the tree form's fields on another form: statics can use tree models, their forms are
  smaller, and the read returns another allocation's bytes. A garbage scale stretches the leaves over the whole view.
- The distance uses the engine's fast inverse square root, bit for bit.
- Never call the engine's `SetupGeometry` for a tree: it changes the node.

#### Owned trees off the tree manager's animation list

DCLF takes the trees it draws off the tree manager's animation list (`Features/TreeWind/TreeAnimation.*`), under the manager's lock. They stay on the tree list,
because its loop also selects LOD levels and updates the bones that DCLF's draws read. Around that loop DCLF gives each tree its own visibility verdict and
puts the engine's value back afterwards (`TreeList.*`).

#### Actors

`Features/Actors` admits bodies, armour, heads and the actor techniques. It also owns the actors' engine events (alpha writes, moves) and the animation stamp:
an actor off screen animates at full rate only when a shadow view sees it, and the engine's shadow culls that set the stamp no longer run
(`ActorRate.cpp`).

#### NPC faces: positions published by the engine's own writer

Face shapes are `BSDynamicTriShape`s: the engine's morph job writes their positions on the CPU (`Features/Faces`).

- A detour around the job copies the head's shapes into a triple buffer on the job's thread. All shapes of a head come from one run.
- Overlays that plugins hang elsewhere on the skeleton have no job of their own. They are compared with their last copy after the morph stage.
- One buffer holds all positions (`cs.dclf.face-positions`), and a draw reads it as its second vertex stream.
- A face shape without positions is not drawn.

### Terrain and ProjectedUV

- **Landscape** (`Features/Landscape`): the landscape techniques. TruePBR's and Terrain Helper's per-layer textures are feature textures of the material row.
- **Terrain Blending** (`Integrations/TerrainBlending`): the near terrain is drawn into two depths, one of them offset, and the feature blends the two. In
  colour the blended terrain draws after the opaque decals and before the blended ones.
- **Terrain Variation** marks meshes that share a texture with the landscape.
- **Projected UV**: the parameters are extras rows, and the shader completes them from the placement row. TruePBR's material objects on other meshes carry a
  mark that selects a larger shader.

### LOD

Object and terrain LOD are `Features/Lod`, tree LOD is `Features/TreeLod`. Classification reads the property's LOD flags, never names, because LOD generators
name their files differently.

- LOD casts no shadow.
- The water reflection draws LOD only.
- Occlusion maps take no terrain LOD.

#### Object LOD: segments

An object LOD block is a `BSSubIndexTriShape` with a segment per cell. The engine shows and hides segments through three functions. Their call sites are
patched (`LodSegmentHooks.cpp`), and each write is an event that gives the shape its drawn ranges again. A shape with several ranges has a chain of geometry
slots.

#### Terrain LOD

The engine lowers terrain LOD under the loaded cells (`HighDetailRange`). It moves vertices, so both passes read one value, sampled at the frame's start. The
noise texture is stored into the material by `BGSTerrainChunk::Prepare`, which no material setter sees. `Features/Lod` hooks it.

#### Tree LOD: what the engine does

A `BGSDistantTreeBlock` holds groups of billboard instances, up to 75 a shape, with 32 bytes each: position, scale, rotation, alpha. The terrain manager's
threads fill them.

#### Tree instance hiding

An instance is hidden while the full tree is shown. The engine's block update takes the instance's alpha from the full tree's fade, which the
[fade write-back](#dclf-as-the-single-fade-writer) keeps on the node.

#### Tree LOD: the draws

- A mirror (`TreeLodMirror`, `TreeLodHooks.cpp`) copies the instance records as the engine writes them. The engine's own instance buffers are not made.
- `TreeLodCullCS.hlsl` culls instances in two phases, like the objects.
- One instanced draw per pass, with `DistantTree.hlsl`: the Z-prepass, then colour with EQUAL.

#### Grass: a visibility buffer

Dense grass is bound by its vertices, so the main view runs them once (`Features/Grass`, `RunGrass.hlsl`).

- The Z-prepass writes an ID per pixel (`cs.dclf.draw-ids`): the instance and the triangle's first vertex. `GrassIndicesCS` orders the indices so that no two
  triangles of a mesh start with the same vertex. `SV_PrimitiveID` would also name the triangle, but it stops the hardware from sharing vertices.
- A resolve pass shades each pixel once. It takes derivatives from the triangle, because neighbour pixels can belong to other triangles.
- Each LOD tier has a texture row in its bucket's entry (`GrassInstances::BucketEntry`), so all tiers share the programs. A LOD mesh with a diffuse of its own
  is drawn with its own textures, any other with the full mesh's. The vertex, resolve and feedback stages read the same row. The ray scene takes the full mesh.
- The light's slow terms are computed once per instance (`GrassLightingPass`), for up to `kLitInstances` instances. The rest are lit per pixel.
- A later draw can cover a pixel and leave its ID. The resolve compares the triangle's depth with the depth buffer and skips such a pixel.

#### Foliage: trees lit from IDs

The main view's alpha-tested trees are lit in compute from IDs too (`Features/Foliage`, `FoliageVisibility.h`), because their leaves overlap many times.

- The Z-prepass's ID stages write the draw's number and the triangle's three vertices. They need shader barycentrics. The path is decided once at startup and
  logged (`[DCLF] foliage visibility`). Without it trees draw as other objects do. `CS_DCLF_FOLIAGE_VISBUF=0` turns it off.
- `foliage.lists` sorts the pixels by pipeline and material, `foliage.pose` runs the vertex stage for the visible draws, and `foliage.light` runs the pixel
  stage's code.
- A draw that finds no room in the records or the posed vertices is drawn as an ordinary object. The posed vertices grow to what the frames asked for, which
  is read back without a wait (`FoliageDemand.h`).
- `CS_DCLF_FOLIAGE_CHECK=1` draws both ways and compares.
- Interiors, other views and trees with projected or PBR materials do not use it.

#### LOD gates: the scene side

The engine swaps LOD blocks at once. DCLF needs some frames to bind the new ones, and the swap would show a hole. A gate holds the swap
(`Features/Lod/LodGates.h`): the incoming blocks attach hidden, and the outgoing ones stay shown. When the scene publishes claims for all incoming geometry, the
frame that adopts the publication flips the gate. The next LOD update releases the outgoing blocks through the engine's own functions. Each gate is one atomic.

#### LOD covers: loaded cells over LOD

A cover is what stands in for a cell's LOD: its references, its large references, or its land (`Features/Lod/LodCovers.*`).

- The engine hides object LOD a fixed time after the cell loaded, and draws both meanwhile. DCLF hides it when every part of the cover is drawn.
- Until then the cover's references are held at fade amount 0. A reference that waits for its textures does not show beside its LOD.
- Terrain LOD is lowered only under cells whose land is drawn.
- The cover closes before the cell detaches, so its LOD shows again first.
- The engine drops LOD blocks that its precomputed data calls hidden from the player's cell. That data is for a camera near the ground, so DCLF keeps the blocks.

## Views

Views are described by contracts in [dclf-layout.md](./dclf-layout.md): "The view contract" and "The shadow-view contract".

### Shadows

#### The shadow views

- **Sun** (`Features/Shadows/Native/SunCamera`, `Features/Shadows/Sun/SunViews`): the cascades are fitted by a port of the engine's update, and fitted again
  on the render thread to the camera it draws with.
- **Reuse** (`Features/Shadows/Native/SunReuse`). The second and third cascades' maps are kept for up to 8 and 16 frames. A kept cascade is drawn into a
  wider, texel-snapped box, and its readers get the matrices it was drawn with. A view that leaves the box, a sun that turned, a load or a teleport redraws
  it in the same frame. Interiors reuse nothing.
- **Local lights** (`Features/LocalLights/LightSelection`, `Features/Shadows/Local/LightViews`): a port of the engine's selection of shadow lights, with DCLF's
  own room test. A point light's views cull by its sphere and the plane between its two hemispheres.
- **Focus shadows** (`Features/Shadows/Local/FocusViews`): extra maps for chosen actors. Their casters include hidden parts, such as the player's body in
  first person (`kObjectFocusOnly`).
- The game thread selects casters (`Features/Shadows/Native/NativeCasters.cpp`). The render thread captures each view's target, slice, camera and raster
  state (`SceneRenderer/Render/Shadow/ShadowCapture.cpp`), and one epoch draws them all. A view that cannot be captured is an error that names the light.

#### Local shadow masks

The colour pass reads shadows from the screen-space mask `kSHADOW_MASK`. `Features/ShadowMask` draws one full-screen pass per shadow light into it, from the main
depth and the shadow maps. A light whose shadow Light Limit Fix reads from its own cached map gets no pass (`MaskUnread`). A draw applies a light only when its
object word carries the light's bit.

#### The caster rule

`ShadowCasterReject` (`SceneRenderer/Handoff/ShadowViews.h`) says why a property casts no shadow: blended, refracting, most decals, `kCastShadows` clear, LOD,
line lists. Its reasons are the values of `ShadowReject`. A fade does not count, because the GPU decides it.

#### Shadow draws

- One indirect draw per pipeline and view.
- Pipelines whose pixel stage can discard are kept apart from depth-only ones (`DefersDepth`) and drawn after them.
- Each view draws with its own raster state: bias, slope and cull mode. In a sunlit interior, Interior Sun can draw casters double-sided.
- The view's depth range is a value in its constants, so a change of it needs no new recording.

#### The sun's casters

The engine first culls whole references against the sun's full frustum, and its cascades walk only what passed. DCLF does the same on the GPU: each object
carries its entry's sphere (`OutsideSunEntry` in `BuildDrawsCS.hlsl`). A caster that is not yet a member casts no shadow until it joins.

#### The colour pass's sun test

Whether a lit draw samples the sun's shadow is decided on the GPU. An object outside every cascade gets `kObjectSunMiss` in its object word, and
`Lighting.hlsl` drops the shadow terms. So one pipeline serves both cases.

#### The local lights' casters

A local light's casters are the set's members, culled by the view's volume on the GPU. Which local shadow lights a member receives is also found there
(bits 26-29 of the object word).

### The occlusion maps, drawn by DCLF

Two maps look down on the scene from the sky: Skylighting's sky occlusion map and the engine's precipitation mask. The shadow epoch draws both
(`Features/OcclusionMaps`). Each has its own rule for what occludes (`OccluderRules.cpp`). The sky map leaves out small objects (`kCullMinRadius`) and those below
Skylighting's probe grid. Without Skylighting, `DrawcallLimitFix::RenderPrecipitationAtShadowMaps` sets up the mask alone, in frames where the engine would
draw it.

### Water reflections

The water's cube map is a view with six faces (`Features/Reflection`). Its members are the LOD objects and tree LOD, as in the engine.

- The faces are drawn in the depth epoch, after the uploads of the frame's scene. An epoch's draws must never read two publications: new vertices with old
  indices are a device fault.
- The faces cull against the frustum only. An occlusion pass costs more than it saves here.
- The shape always has six faces, so recordings hold. A face that the frame does not render draws nothing.
- A cube face's projection mirrors the image, so the face pipelines cull front faces.
- A face that needs the silhouettes mode is not supported. It is an error that names the mode.

### First person as a view bit

The first-person skeleton is a root of the one scene (`Features/FirstPerson`). Its objects carry `kViewFirstPerson` and no other view's bit.

- **Depth** is hosted by the depth epoch, after the depth pyramid is built, so the arms occlude nothing there. It uses the near part of the depth range.
- **Colour** (`fp.colour`) draws after the world: the opaque parts, the membranes on them, then the blended parts.
- The members are not frustum culled. They are few, and their bounds are not reliable in this view.
- The camera is the engine's first-person camera: its own field of view, at the first-person eye. The rows are in world space, so the eye that the shaders
  subtract is the world's.
- A soft effect fades against the arms with the first-person depth range, which the view's camera block gives.
- It draws nothing while its root's `fadeAmount` is 0, as the engine's `OnVisible` stops there. Camera mods hide the arms that way.
- The arms cast no first-person shadow. They receive the sun's shadow from the screen-space mask.

### Portals

Interiors have rooms and portals. DCLF ports the engine's portal walk (`Features/Portals/PortalViews`) and turns its result into small programs of plane tests,
one per room. The GPU evaluates them in batches (`PortalBytecode.h`): one query per fade root and one per object. `PortalViews::VisibleSet` also answers the
engine's `Main::IsRoomVisible`. The walk writes to no engine object.

#### PortalViews::WalkLight

A shadow light reaches rooms through portals too. `WalkLight` ports the engine's walk per light:

- **Not walked**: a hidden or dark light, or a light on an object. It keeps the rooms it had. Without rooms, the light reaches unbound space.
- **Not portal-strict**: unbound space and every room whose bound meets the light's sphere.
- **Portal-strict**: only what the walk reaches from the light's own room. The walk uses the largest radius the light has had, where the engine uses the
  radius of the moment. A flickering light would otherwise lose and regain the casters behind a portal at the edge of its reach, and its light would leak
  through them each time. Light Limit Fix lights the same rooms (`LightSelection::StrictRooms`).

## The CPU-driven pipeline

DCLF can also cull and record on the CPU (`SceneRenderer/Render/Direct/Direct.h`). The scene, the set and the rows are the same. Only the culling, the
sorting and the recording differ.

**Which pipeline draws.** `CS_DCLF_PIPELINE=auto|gpu|cpu`, or the menu. `auto` draws interiors on the CPU and exteriors on the GPU. With
the legacy binding model, `auto` uses the CPU in exteriors too. Without counted indirect draws every cell uses it, whatever the setting
(`CpuPipelineForCell`). The forward family uses it always
([The forward epoch](#the-forward-epoch)). A switch takes effect when a frame adopts a scene recorded for the other pipeline.

- **View lists.** The snapshot builder makes one list per view type (`ViewBatchSet`, `SceneRenderer/Render/Snapshot/ViewBatches.cpp`), in batches ordered by
  pipeline. `SceneLists.cpp` keeps them between snapshots: a sorted base with dead bits, a tail of additions, and a small part made anew each time. The base is
  rebuilt when the tail or the dead lanes grow too large.
- **Culling.** Pool jobs cull the batches with AVX-512, AVX2 or SSE kernels (`CullSimd.h`). Each kernel's file is built for its instruction set alone. All give
  the same verdicts, bit for bit, so none uses fused multiply-add.
- **Sites** (`Sites.cpp`) replace the draw epochs at the same points of the frame: shadow, depth, colour, forward, first person, water mask and water. The render thread records each
  site's draws into the epoch's command list.
- **Recording.** The cull jobs write the draws into a buffer, and the render thread records one indirect draw per run of a pipeline. Decals, forward and
  refraction are recorded one by one, as one ordered stream.
- **Stale geometry.** A list can name a geometry slot that was given away since. Such a draw is left out (`ViewBatchSet::indexContents`).
- **Fades and visibility** come from the CPU fade stage and the CPU cull's verdicts.
- **Frame state** is kept per slot. A slot is reused once the GPU has finished the frame that used it.

Differences: the CPU tests an object's sphere where the GPU tests a box, and has no occlusion test, so more is drawn over.

## What the engine still draws

Nothing of the world. `Main::RenderWorld`, `RenderDepth`, `RenderShadowMaps` and the first-person render are not entered. Outside DCLF's set, CS features draw the
rest with passes of their own: water that the set does not hold, the sky, grass, precipitation, blood splatter, membranes, and the menus' scenes. Each
registers what it draws as a claim (`Api::GeometryClaimContribution`).

What nobody draws is a gap, and the log names it (`[DCLF] <family>: '<name>' is not drawn: <reason>`, `SceneRenderer/Render/Dropped.h`):

- classes DCLF refuses, such as an object with another plugin's shader, or a buffer that has no stable place and no copy;
- objects that still wait for a pipeline or a texture;
- the reflection mode with silhouettes.

`CS_DCLF_COVERAGE_STRICT=1` makes each one an error and also walks the scene now and then, to name geometry that nothing tracks. It is a test switch: in normal
play nothing walks the scene.
