# Engine rules

The rules every change to the render engine follows, on one page: which thread runs what, what may wait, how values cross threads,
and which helper to use. Read it before writing code that runs in a frame. The linked pages hold the reasons and the details. Where another
page repeats one of these rules, this page is the rule and the other explains it. Cite them as ER-6. The [glossary](./glossary.md) explains
the words that are CS's own.

Community Shaders draws the game itself through [OpenRenderGraph](https://github.com/panthuncia/OpenRenderGraph) (ORG). The default
API is Vulkan, and D3D12 runs the same code. The game has no D3D11 device, and rendering has a thread of its own. Write GPU work for the
graph only.

## The threads

| Thread                | What it does                                                                                                                                    | What it may read                                                                                                               | What it may wait for                                                                       |
| --------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------ | ------------------------------------------------------------------------------------------ |
| Game (main) thread    | Game logic, the snapshot capture, the frame's game half, every write to engine state                                                            | Engine memory inside its write hooks and capture scopes, `Snapshot::Building()`. [One exception](#the-one-exception-to-rule-6) | The update cap, and a park of the render thread at a route change                          |
| Render thread         | Adopts the newest snapshot, writes the run's latches and gates, submits, presents                                                               | `Snapshot::Current()`, the ticket and payload it adopted, its own state                                                        | **The GPU finishing a frame** (`PacePresent`), and the frame limiter's sleep. Nothing else |
| ORG submission thread | Admits epochs, records late batches, submits to the queues                                                                                      | The epoch it was handed                                                                                                        | Its next epoch, GPU timelines and its own late recorders                                   |
| Engine job            | An entry of one of Skyrim's job lists, on a host thread. The snapshot starts only when the update's jobs up to the render-safe barrier have run | Engine state its job owns                                                                                                      | Other engine jobs. Never the render or submission thread, a late recording or the GPU      |
| Simulation lane       | NPCs, Havok and the world at their own rate                                                                                                     | Engine state it owns during a step                                                                                             | Its schedule                                                                               |
| Input thread          | Raw Input and XInput, added to running totals                                                                                                   | Its devices                                                                                                                    | Its poll timer                                                                             |
| Shared executor       | Scene lanes, frame values, culling, program and graph builds, streaming                                                                         | The immutable input each job was given                                                                                         | Nothing on a frame-critical lane. Blocking file work goes to the streaming class           |

Notes:

- **The simulation lane may be missing.** The player can turn it off, and with fewer than 8 CPUs or with a Havok mod we have not
  checked its steps don't overlap the main thread. Rendering must work without it, so never make correctness depend on it.
- **The render owner can change.** Menus that pause, loading screens and movies render on the thread that produces them while the render
  thread is parked. Code that needs "the thread that renders now" asks `FrameAnchors::IsRenderOwner()`.
- **The executor is shared outside CS too.** It is [SSETaskSchedulingFramework](../../extern/SSETaskSchedulingFramework/README.md)'s scheduler, which
  also runs Skyrim's own job lists on its host threads and other plugins' tasks. CS embeds a copy, and one copy among all plugins is elected
  when SKSE has loaded them (`Scheduling/TaskFramework.h`). CS is its renderer: other plugins' tasks and loops together get at most half of the
  workers, and none of the frame lanes. No call of `Executor` waits for another
  plugin's work: they share only the scheduler's queues, whose locks last for one push or pop.
- **Three known exceptions to the wait rule.** With the console's volumetric lighting flags (TVL) on, the render thread takes `Renderer::Lock` to call the
  engine's effect. When another plugin's draws read an engine texture, the present waits until the copy they read is on the queue
  (`EngineMirrors::Refresh`). While another plugin hooks both the menus' `PostDisplay` and Present, its two hooks take turns
  (`ForeignDraws::SerializeForeignHook`). Don't add another.

[render-thread.md](./render-thread.md) describes the frame step by step.

## The rules

### Waiting and locking

1. **The render thread waits only for the GPU.** No lock another thread can hold for long, no future, no job join, no readback wait. If a
   value is not ready, draw with the last complete one. There is no "small" wait here: each one ties frame rates together.
2. **On the frame's path, cross-thread data is lock-free by construction.** One thread owns each piece of mutable state. It hands others an
   immutable value, published whole. Don't share a container behind a mutex, and don't clear and refill something another thread reads.
   This is a rule about frames, not a promise that CS has no locks. [Where a lock is allowed](#where-a-lock-is-allowed) says where one is right.
3. **Frames never wait for asynchronous work.** A texture, mesh, pipeline or graph build gates _readiness_: the object joins the scene
   when everything it needs is ready. Until then the frame draws without it, or with its previous version.
4. **Express "when X is ready" as a requirement in the state graph** (`Exact`, `LatestAtLeast`, `ReadyGate`, `LifetimeHold` in
   `ORGModuleServices/Async/ArtifactIdentity.h`). Don't write callback lists, pending lists or polls.
5. **No frame counts or time windows as a fix.** "Wait three frames" and "ignore this for 100 ms" hide an ordering fault. Find the hook, event
   or completion that says the thing happened. A limit is not a fix: a budget, a cache's age or a watchdog may be a number when the result is
   right for every value of it. Say so at the constant.

#### Where a lock is allowed

- **Where no frame waits for it**: registration at start-up, caches that only background jobs use, reports, the log.
- **On the render thread, only a lock that every holder keeps for a few instructions**, such as one push or one swap. No holder waits, calls the
  driver or the engine, or runs somebody else's callback while it has the lock. Say so in the comment at the mutex.

What is promised is that no thread stops the render thread for the length of its own work. A thread that the system suspends while it holds
such a short lock can still delay a frame, so what every frame hands over goes through `LatestSlot` or `EventQueue` and takes none.

#### The order of waits

**Wait only for a stage before your own, and never while you hold something an earlier stage takes.** A frame goes one way: engine jobs,
the snapshot, culls and late recordings, the submission thread, the GPU. The GPU's queue can hold work that waits for a value those jobs
lead to. So a job that waits for the GPU, or for a lock whose holder waits for a late recording, stops the game for good. Two cases
to know:

- ORG's sequencer is taken by every thread that submits. Nobody waits for a recording, a submission or the GPU while holding it.
- The engine and plugins make textures and buffers on any thread. Making one submits its first contents (`Creations` in
  `src/RenderGraph/Native/NativeDeviceInternal.h`) and never waits for them. A texture the graph tracks can go through the context instead
  (`Immediate`: made off the render thread, or without contents), which waits for its oldest submission when all of its 64 slots are in use. The code
  that hands the resource to a graph checks that they are in.

Development builds stop at a wait that breaks this (`org::runtime::NoteLateWait`). Call it ahead of a new blocking wait of this kind.

### Reading and writing the game

6. **Read engine memory only in the hook that sees it written, or in a snapshot capture.** Everything downstream reads CS's records.
   Don't walk the scene each frame to look for changes. See [engine-mirror.md](./engine-mirror.md). The hidden bits have
   [an exception](#the-one-exception-to-rule-6). Don't add another.
   `tools/check-engine-reads.py` counts the reads that don't say where they run. Such a read is not a race by itself: much of the older code that
   runs in the game half has no mark. The number may only fall, so mark yours (`CS_ENGINE_READ`, `CaptureScope`, `ThreadSide::ExpectGame`).
7. **Write engine state only through `GameThread::Write`.** The menu runs on the render thread, so a settings callback must not
   write engine state directly.
8. **An engine writer that CS replays or replaces reports through the same Scene Writer Framework (SWF) hook family**
   (`NotifyWritten`, `Write`). A private side channel would miss other mods' writes.
9. **Engine objects are released on the game thread.** Hold one with `Snapshot::EngineRef`, and add a row to the holder table. Never wait to be the
   last holder. See [lifetimes.md](./lifetimes.md).
10. **An engine patch checks the bytes it replaces.** A patch the renderer needs is fatal on a mismatch. An engine fix (`src/EngineFixes`) is
    optional: it logs why it was refused, and the game goes on. Detours of the engine's handle methods must keep `OuterCaller` working
    ([mod-compatibility.md](./mod-compatibility.md)).
    CS drives the frame, so most of the engine's render functions are never entered, and a hook on one is silent. Port its work instead. A
    hook that does run is declared beside its install with `NativeHooks::Reached` (`src/Utils/NativeHooks.h`), and its thunk calls `Fired`.
    `tools/check-native-hooks.py` fails without that.
11. **Only the game's own poll acquires or releases DirectInput devices.** Two threads doing it can hang on refocus.

#### The one exception to rule 6

The hidden sweep (`SceneRenderer/EngineAccess/Capture/HiddenSweep.h`) reads the hidden bits of up to 256 child slots of the live scene graph
in every game update, and goes round the attached world that way. While an eighth or more of the bits it reads are wrong, as after a mod hid or showed
the whole world, it reads up to 4096 slots an update instead. It is a poll, which rule 6 forbids.

**Why the rule is bent here:**

- **No hook can see the store.** The engine's own stores to the bit are patched. But a plugin that calls CommonLib's `SetAppCulled` has the store
  compiled into its own code, so there is no function to hook and no engine instruction to patch.
- **Asking the authors isn't enough.** They can report their stores
  ([mod-compatibility.md](./mod-compatibility.md#reporting-writes-through-swf)), and should. Many plugins make such stores, some are no
  longer updated, and each would have to be found first.
- **A wrong bit is easy to see and stays.** An object that a mod shows is missing, or one that it hides stands there, until something else captures it
  again.
- **The read is safe and small.** It runs on the main thread at the main tick's idle point (`MainTick::AddIdle`), where none of the engine's jobs runs.
  It has a fixed limit per update. It holds no engine object and follows no address from an earlier update: it goes down from the root again and compares.
- **Nothing is drawn from it.** The scene lane compares what was read with the mirror. Only a bit that differs goes on, as an ordinary hidden event.

It does not run where the engine would draw. That looks like a quiet moment and isn't one: the actor animation job of the same update usually still runs
then, and attaches armour and weapons to the graph without asking whether another thread walks it.

**What the exception does not allow:**

- reading another field this way. The hidden bit is one load from an object that the walk is at anyway, and it can't be half written;
- reading from another thread, or at another point of the update;
- a walk without a limit, or one that catches up after a pause;
- code that relies on when the sweep comes. It repairs a record, up to a round late. A change that has to be seen on time needs a hook or a report.

### Frames and values

12. **A render may repeat a snapshot or skip one.** Step world state once per snapshot (`GameStep()`, `StepOnce`), and visible game-timed
    motion (wind, clouds) every render (`PresentationClock::StepGameTime`). Take "previous frame"
    values from the last _render_.
13. **Blend positions, never input.** Values the game updates at its own rate are presented through `Presented<T>` and `PresentationClock`.
    Mouse and gamepad rotation is applied late and never blended.
14. **Cull with the camera that is drawn.** Work that depends on the view runs on the render side from `FrameCamera::View()`. Don't widen a frustum
    or add a guard angle to cover late camera movement.
15. **Read a `CS::Setting` with `.Adopted()`** in code that runs in a frame. The plain value may already belong to the next frame. A setting that
    decides what is built (a client's key, a program's defines, a texture's size), or that must change in the same frame as one that does, is a
    `CS::Setting`. A plain member is fine for a value that only a commit reads: the menu and the commits run on the same thread. Code on another
    thread takes it from the snapshot or an `AdoptedSetting`.

### The graph

16. **Declare every access and let the graph synchronize.** No barrier and no delay to order one pass after another. Passes of
    one anchor that touch the same resource run by their `order`, so `order` states which result a reader gets. Don't use it to hide an access
    you did not declare.
17. **Recordings are kept.** A pass is recorded once and replayed. Per-frame values go through a latch, work that is on or off through a run gate.
18. **Rebuilds in play are the exception.** Use gates by default. A per-frame value in a client's key rebuilds the graph every frame. Game state may
    trigger a rebuild only if it changes rarely and doesn't flip back and forth, the feature can appear a few frames late, and the
    rebuild removes a large group of passes, or barriers with a measured cost. An effect chain that exists in one worldspace can qualify.
    Rain that starts doesn't. The build runs off the render thread and a later revision adopts it.
19. **Work submitted early may read only memory allocated before it was submitted.** A batch can be submitted ahead of the signal it waits for. A chunk
    made after that submission is not visible to it.
20. **Pipelines live while the scene uses them.** Precompiling only warms the caches. An object's pipelines are a requirement for it to join the scene.

### Failing

21. **A setup or shader failure is fatal**, with the port's name in the message. Nothing else would draw the work. A
    feature the user switched off is not a failure: it records nothing.
22. **No new switch that brings back an old path.** The default is the best implementation, and the old one is deleted. A switch that only counts or logs is fine.
23. **No exception handling that hides a crash, and no bounds check that hides a bad index.** Fix the producer.

## Which helper to use

Look here before you write a queue, a cache or a thread.

| You need to                                            | Use                                                                                                                                                            | Where                                                                                                 |
| ------------------------------------------------------ | -------------------------------------------------------------------------------------------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------- |
| Add a fullscreen, compute, copy or clear pass          | `AnchorPasses::Builder`                                                                                                                                        | `src/RenderGraph/AnchorPasses.h`                                                                      |
| Give a feature graph work                              | A `Port<T>` and `Frame::DeclareClient`                                                                                                                         | [the feature template](../new-feature-template/NewFeatureReadme.md), [org-passes.md](./org-passes.md) |
| Draw scene objects from your own cameras               | A view set                                                                                                                                                     | [view-sets.md](./view-sets.md)                                                                        |
| Send a constant to the GPU each run                    | A latch (`RenderGraph::MakeLatch`)                                                                                                                             | `src/RenderGraph/Fatal.h`                                                                             |
| Turn a pass on or off per run                          | `RunGate`                                                                                                                                                      | `src/RenderGraph/RunGate.h`                                                                           |
| Give a pass a larger CPU object per run                | `RunSlots<T>`                                                                                                                                                  | ORG `Render/RunSlots.h`                                                                               |
| Upload data each run                                   | `RenderGraph::AcquireStaging`                                                                                                                                  | `src/RenderGraph/FrameStaging.h`                                                                      |
| Make a texture that follows the render or display size | `Frame::DeclareTexture2D` with `RenderSized` or `DisplaySized`                                                                                                 | `src/RenderGraph/Frame/Declare.h`                                                                     |
| Know whether last run's result can be blended in       | `Frame::TemporalHistory`                                                                                                                                       | `src/RenderGraph/Frame/TemporalHistory.h`                                                             |
| Dispatch over a list that can pass 65535 groups        | `RenderGraph::LinearGroups`, with `LinearThread` in the shader                                                                                                 | `src/RenderGraph/LinearDispatch.h`, `Common/LinearDispatch.hlsli`                                     |
| Let another epoch read a resource                      | `PublishedResources::Publish`, once at setup                                                                                                                   | `src/RenderGraph/PublishedResources.h`                                                                |
| Read a result back from the GPU                        | `org::RunReadback`                                                                                                                                             | ORG `Render/RunReadback.h`                                                                            |
| Copy game data for the render side                     | A snapshot block (`Snapshot::RegisterCapture`)                                                                                                                 | `src/Snapshot/FrameSnapshot.h`; [the walkthrough](./org-passes.md#game-data-for-a-pass)               |
| Carry data that belongs to one frame's ticket          | A ticket part (`RegisterTicketPart`, `TicketPartOf`)                                                                                                           | [render-thread.md](./render-thread.md)                                                                |
| Hand over the newest value                             | `LatestSlot` with its rule: `WholeValue` if older ones may be lost, `Joined<&Join>` if each holds changes since the last, which are then put together in order | `src/RenderGraph/Async/LatestSlot.h`                                                                  |
| Hand over events that must all arrive                  | `EventQueue`                                                                                                                                                   | `src/RenderGraph/Async/EventQueue.h`                                                                  |
| Run work off the frame                                 | A lane (`Frame::MakeLane`, `JobLane`) or `Frame::Detach`                                                                                                       | `src/RenderGraph/Async/Lanes.h`                                                                       |
| Read or write a file, or decode a picture              | `Util::FileLane`, with `Util::FileRead` for the newest read of one owner. Keep the last result until it is done                                                | `src/Utils/FileLane.h`                                                                                |
| Free something once the GPU is done with it            | The retirement clock, or `Snapshot::Retire` for engine objects                                                                                                 | `src/RenderGraph/Async/Retirement.h`, `src/Snapshot/Retire.h`                                         |
| Write engine state from any thread                     | `GameThread::Write`                                                                                                                                            | `src/Utils/GameThread.h`                                                                              |
| Read an engine object                                  | `CS_ENGINE_READ`, in a capture                                                                                                                                 | `src/Snapshot/EngineReads.h`                                                                          |
| Assert which thread owns some state                    | `ThreadSide::OwnedBy<Side, T>` for a value, `ThreadSide::ExpectRender`, `ExpectGame` for code                                                                  | `src/Utils/ThreadOwned.h`, `ThreadSide.h`                                                             |

- **Don't use `std::atomic<std::shared_ptr>` for a new per-frame hand-off.** MSVC's version takes a lock. `LatestSlot` does not. It is fine for a value that
  changes when something is built or a setting changes.
- **Don't start a thread.** Use a lane on the shared executor. If you really need one, give it an OS name
  where it is created.

## Shaders

The rules are in [shader-rules.md](./shader-rules.md). These cause the most trouble:

- Every shader must build to SPIR-V and to DXIL. Check it with `python tools/check-dual-target-shaders.py <file>`.
- Every texel a pass declares as written must be written, or cleared first. Memory is aliased, so an unwritten texel holds another texture's data.
- Mark an index that differs between pixels or threads with `NonUniformResourceIndex`.
- On AMD's RDNA2, an early return on `a == X || b == Y` can be miscompiled. [AGENTS.md](../../AGENTS.md) gives the form to use.

## Before you hand over a change

| Check                           | Command                                                                                                                                                              |
| ------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Everything that needs no build  | `pre-commit run --all-files`: include layers, hooks on the engine, engine addresses, holders and lifetimes, reads and writes of game state, translations, formatting |
| It compiles                     | `./BuildDevFast.bat`                                                                                                                                                 |
| Shaders build for both backends | `python tools/check-dual-target-shaders.py <file>`                                                                                                                   |
| All variants of a shader build  | `python tools/validate-shaders.py --from-source --filter <file>`                                                                                                     |
| Constants C++ and shaders share | `python tools/check-shader-constants.py` (`--verbose` lists the pairs): scalars with a `Mirrors` comment. It doesn't read struct layouts, vectors or arrays |
| Shaders of separate downloads   | `python tools/check-separate-shaders.py`                                                                                                                             |
| Menu text and debug sections    | `python tools/check-hardcoded-ui-strings.py --check`, `python tools/check-debug-sections.py`                                                                         |
| It works in game                | Start it on Vulkan, at a save near your change                                                                                                                       |

All of them must pass.

For the game check:

- **Check one thing at a time.** One load, one place. Use more only for different scenes or code paths.
- **A flicker lasts one frame.** A single screenshot misses it: look at consecutive frames. The usual cause is CS state that the game and
  render threads both touch.
- **Turn on the check for your kind of change:** `CS_DCLF_MIRROR_STRICT=1` for engine reads, `CS_ORG_NATIVE_VALIDATION=1` for barriers and
  descriptors, `CS_ORG_SHUFFLE_PASSES=<seed>` for missing declarations, `ORG_LATCH_OWNER_CHECK=1` for latch writes.

[debugging.md](./debugging.md) picks a tool for each symptom.
