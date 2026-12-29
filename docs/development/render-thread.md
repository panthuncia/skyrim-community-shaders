# The render thread

Community Shaders draws the game on a thread of its own. The game thread updates the world and hands over snapshots. The render thread draws them at its own rate.
This page explains the split, the rules that keep it correct, and how to test it. The headers named here document each part in detail.

## 1. The model

Each game update runs on the game thread. Where the engine would draw (`Main::DrawFrame`), CS does this instead:

1. It copies what drawing needs into a **snapshot** (`Snapshot::FrameSnapshot`), which never changes after that.
2. It runs the frame's **game half**: everything that must read or write engine state. Its product is the **ticket** (`FrameTicket`), which travels with the snapshot.
3. It publishes both. The newest wins.

The **render thread** takes the newest snapshot and draws it. If there is no new one, it draws the last one again (a **repeat**). If two arrive between two
renders, the older one is **skipped**. It reads only the snapshot, the ticket and its own state. Neither thread waits for the other.

Engine objects that a snapshot names are kept alive until the GPU is done with them, then released on the game thread.

The engine's renderer is not called.

### Presentation interpolation

There are three rates: the render thread, the game's main passes (player, camera, input), and the simulation lane (NPCs, physics), which runs at a rate of its own.
Drawing the newest sample of each would show the difference as stutter. So a render draws each source one of its own periods late, blended between its last two
samples.

- **Two clocks** (`Snapshot/PresentationClock`): one for the main passes and one for the lane.
- **What is blended**: positions, transforms, bones, lights. A jump of more than 1,024 units draws the newest sample. Nothing is extrapolated.
- **What is not**: mouse and gamepad look. It is applied late, at the render, so it stays immediate.
- **Where**: the sampling job stores samples per ticket, and each render's upload job blends them (`SceneRenderer/Gpu/Blend`). The blend's kernels (SSE to AVX-512) all
  give the same bits, and a CPU test checks that.
- **The eye.** Rows are absolute. Each render subtracts the position of the camera it draws with.
- **The setting** is "Motion Interpolation" (`CS_MOTION_INTERP` overrides it). A snapshot carries it, so it never changes within a frame.

The cost is a delay: one main pass for the player and the camera position, one lane step for NPCs.

### The input thread

The mouse and the gamepad are read on a thread of their own (`Input/InputThread`), so look input reaches a render without waiting for a game update. The mouse comes from
Raw Input, and the game's own mouse read is served from the same totals (`Features/CameraLatencyFix/InputTap`). If Raw Input is lost too often, the thread reads the
game's DirectInput mouse instead. The keyboard stays on DirectInput.

### Routed and unrouted frames

A **routed** update draws the world to the screen (`RenderThread::Routes`). Everything else is **unrouted** and renders on the thread that produces it, while the
render thread is **parked**:

| Frame                                                                          | Who draws it                                     |
| ------------------------------------------------------------------------------ | ------------------------------------------------ |
| The world, unpaused                                                            | the render thread                                |
| The world under a menu that pauses, the map, a book, or a menu with a 3D scene | the game thread, with the interface drawn inline |
| The main menu, or a menu that freezes its background                           | the game thread, inside `Main::DrawFrame`        |
| A loading screen                                                               | the thread that runs it                          |
| A movie                                                                        | the movie's thread                               |

A park happens when the route changes, or as the game closes, and lasts at most one render. Several threads can ask at once, and each waits for the frame's end (`Native/ParkGate.h`). It is the only time the threads wait for each other. Code that needs "the thread that renders now" asks
`FrameAnchors::IsRenderOwner()`.

**Lockstep** (the "Multithreaded engine" setting off, or `CS_ORG_NATIVE_LOCKSTEP`): there is no render thread. The game thread runs both halves in order, without
interpolation and without the simulation lane.

### The game closes

`src/GameExit.{h,cpp}` owns the end. The process ends at the entry of `Engine::Shutdown`, before the engine frees anything: the render thread, the workers and the
driver's threads never see freed memory, and nothing waits for them one by one. The engine's queued saves, its preferences and CS's settings are written first. Code that must run at the end registers
with `GameExit::OnExit`, since the exit handlers don't run.

`RenderThread::StopForClose` is the one place that stops the render thread for this. The frame in progress ends. If the render thread waits for the player in a file dialog, it stays there.

## 2. Where things live

Paths are under `src/`.

| What                                                                                              | Where                                                                     |
| ------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------- |
| The snapshot, its blocks and events                                                               | `Snapshot/FrameSnapshot.h`                                                |
| Publishing and adopting: `RegisterCapture`, `Building()`, `Current()`, `GameStep()`, `StepOnce()` | `Snapshot/Publication.{h,cpp}`                                            |
| The drawn camera, jitter, the previous camera                                                     | `Snapshot/FrameCamera.{h,cpp}`                                            |
| Clocks and blends                                                                                 | `Snapshot/PresentationClock.{h,cpp}`, `PresentationTrack.{h,cpp}`         |
| What the engine's draw did that game code reads: stage events, visibility, fades                  | `Snapshot/SideEffects.{h,cpp}`                                            |
| Late releases of engine objects                                                                   | `Snapshot/Retire.{h,cpp}`                                                 |
| Marked engine reads and their checks                                                              | `Snapshot/EngineReads.{h,cpp}`                                            |
| The interface, recorded on the game thread and replayed                                           | `Snapshot/UiCommandStream.h`, `EnginePorts/Scaleform/`                    |
| The render thread, routing, parking                                                               | `RenderGraph/Native/RenderThread.{h,cpp}`                                 |
| The frame's order, in two halves                                                                  | `RenderGraph/Native/RenderScene.{h,cpp}`: `PrepareRouted`, `RecordRouted` |
| Device and present pacing                                                                         | `RenderGraph/Native/NativeDevice.cpp`, `Native.h`                         |
| Graph and settings revisions                                                                      | `RenderGraph/Frame/Revision.{h,cpp}`                                      |
| DCLF's ticket and halves                                                                          | `SceneRenderer/Render/FrameTicket.h`, `FrameDriver.{h,cpp}`               |
| Rows sampled per ticket and blended per render                                                    | `SceneRenderer/Gpu/FrameValues.{h,cpp}`                                   |
| The hold after a load, until the scene is ready                                                   | `SceneRenderer/Render/LoadHold.{h,cpp}`                                   |
| Tasks for the game thread, writes to engine state                                                 | `Utils/GameThread.{h,cpp}`                                                |
| Checks of which thread touches what                                                               | `Utils/ThreadSide.{h,cpp}`, `Utils/ThreadOwned.h`                         |
| The simulation lane and what it publishes                                                         | `Simulation/Lane/Lane.h`, `Simulation/Publication.h`                      |

Three names that don't explain themselves:

- **Tripwire** (`EnginePorts/Tripwire/`): the stand-in for the engine's D3D11 device. Its handles report a use nobody ported.
- **Skeleton** (`EnginePorts/Skeleton/`): the engine's own clears and depth copies, as graph passes. It has nothing to do with bones.
- **Holders** (`Snapshot/Holders.h`): the list of everything in CS that holds engine objects, and when each lets go ([lifetimes.md](./lifetimes.md)).

## 3. One routed update, step by step

**Game thread** (`MainUpdate_DrawFrame` in `Snapshot/Publication.cpp`):

1. **Capture.** Core fields, cameras, menus and events, then each registered capture fills its block.
2. **Side effects.** CS's own engine writes, the decal queue, the actors' pre-cull.
3. **Route.** An unrouted update parks the render thread and takes the path in the table above.
4. **Game half** (`RenderThread::GameFrame`). DCLF makes the ticket, shadow casters are selected, lights are captured, and the interface is recorded.
5. **Seal.** The stage events that let the engine's later jobs start.
6. **Other plugins' hooks on `Renderer::End`** run, once per update, as plugins expect.
7. **Publish.** A snapshot that nobody took is superseded: its events and its ticket's parts are merged into the next.
8. **Other plugins' hooks on the swap chain's Present** run, once per update. One that waits delays only the next update.
9. **Pace.** Wait for the next slot of the "Update Rate Cap".

**Render thread** (`RenderThread::RenderHalf`), in a loop:

1. **Pace the present**: wait until the GPU has finished an earlier frame, then the Reflex sleep.
2. **Adopt** the newest snapshot or keep the current one, take the newest settings and graphs, and run the frame clock.
3. **Make the render's state**: the camera, then each feature's `BeginRender`. The first shared constants of the render come after it. Later points of
   the render write only the fields that change within it (`State::UpdateSharedData`).
4. **Record and submit** the frame: DCLF's frame start from the ticket, then shadows, depth, world, post-processing.
5. **Replay the interface.**
6. **Present.** Each feature's `Reset` runs after it. State for the next render does not belong there: the next snapshot is not adopted yet.

## 4. The rules that keep it correct

Breaking one of these shows as a one-frame glitch, a device loss or a hang, often only on repeats or after a load. [engine-rules.md](./engine-rules.md) has the rules for the
whole engine. These are the ones about the two threads.

| #   | Rule                                                                                                                                                                                                       | Why                                                                                          |
| --- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------- |
| 1   | Neither thread waits for the other. The render thread waits only for the GPU. Its other waits are [the known exceptions](./engine-rules.md#the-threads).                                                   | A wait ties the rates together, and can deadlock.                                            |
| 2   | Game logic stays on the game thread.                                                                                                                                                                       | The engine's CPU code is not thread-safe.                                                    |
| 3   | Never call the engine's render functions or read its bound GPU state. Port the work.                                                                                                                       | That code assumes the main thread and a renderer that is not there.                          |
| 4   | The render side reads only the snapshot, the ticket and its own state.                                                                                                                                     | The game thread already runs the next update.                                                |
| 5   | The game half never reads render-side state. It reads `Snapshot::Building()`. The render side may send back immutable messages, such as visibility.                                                        | The render thread replaces that state at any time.                                           |
| 6   | Shared state is published whole and immutable, or is an atomic. Never clear and refill.                                                                                                                    | A reader in the gap draws one frame without it.                                              |
| 7   | "A new game frame" is a new snapshot id. Slots and counters go by the render frame.                                                                                                                        | One update can be drawn several times, or never.                                             |
| 8   | World state steps once per snapshot (`GameStep()`, `StepOnce`). Visible motion on game time steps per render (`PresentationClock::StepGameTime`). Visual animation steps by render time (`VisualDelta()`). | A repeat must hold the world still, and a skipped snapshot must lose no time.                |
| 9   | "Previous frame" values come from the last render.                                                                                                                                                         | Otherwise TAA smears on repeats, and motion vectors jump after a skip.                       |
| 10  | A render draws its own ticket's rows, never a later ticket's.                                                                                                                                              | Later rows can be numbered differently. A mismatch reads past the rows and loses the device. |
| 11  | What a repeat reads and the game half can change is copied per render or per ticket.                                                                                                                       | The newest list can name rows this render never wrote.                                       |
| 12  | Events of skipped snapshots are merged into the next. A camera cut resets histories even if its snapshot was never drawn.                                                                                  | See `HistoryBreak()` and `Events::MergeOlder`.                                               |
| 13  | A ticket that is not drawn gives its scene fragment back (`ReturnPostedFragment`), and its parts fold into the next.                                                                                       | A lost fragment stops every later scene revision.                                            |
| 14  | Engine objects are held through `Snapshot::EngineRef` and released on the game thread ([lifetimes.md](./lifetimes.md)).                                                                                    | The last release runs the engine's destructor.                                               |
| 15  | A resource that a snapshot can read is replaced, never changed in place.                                                                                                                                   | A cache keyed by a pointer reads a released image.                                           |
| 16  | Code in a frame reads settings with `.Adopted()`. Writes to engine state go through `GameThread::Write`.                                                                                                   | The menu runs on the render thread.                                                          |
| 17  | Window calls from the render thread are asynchronous (`ShowWindowAsync`, `SWP_ASYNCWINDOWPOS`).                                                                                                            | The game thread owns the window, and a synchronous call waits for it.                        |
| 18  | A run's latches and gates are written only by the thread that holds the run's write window.                                                                                                                | Latch writes take no lock. `ORG_LATCH_OWNER_CHECK=1` finds a second writer.                  |

When you add a feature:

- Put its game inputs in a snapshot block (`RegisterCapture`) or a ticket part (`RegisterTicketPart`). Read them with `CurrentBlock<T>()` or `TicketPartOf`.
- Ask of every value: what happens when this render repeats, and when a snapshot was skipped?
- State written on one thread and read on the other is published whole. Mark who owns it with `ThreadSide`.

## 5. Testing and debugging

[debugging.md](./debugging.md) has the general workflow. For threading in particular:

- **Force repeats and skips.** `CS_SNAPSHOT_CADENCE=repeat:3` or `drop:3`. The "Update Rate Cap" at 30 or 240 does it as a player would. Lockstep hides cross-thread races.
- **Look at consecutive frames.** One screenshot misses a one-frame glitch.
- **Look at the first frames after a load**, and at the menus, which render on another thread.

| Check                             | How to turn it on        | What it says                                                                                                                      |
| --------------------------------- | ------------------------ | --------------------------------------------------------------------------------------------------------------------------------- |
| Engine reads by thread and site   | `CS_SNAPSHOT_DETECT=1`   | `[Snapshot]` tables at loads and at exit. The render half's reads of game state must stay near zero                               |
| Misplaced engine read             | on in development builds | `[Snapshot] misplaced engine read:`, once per site. Only marked reads are seen. `tools/check-engine-reads.py` counts the raw ones |
| Engine render calls               | the same switch          | `[EngineZones]` tables: calls of the engine's render functions per frame                                                          |
| `Current()` off the render thread | always                   | names the call site                                                                                                               |
| `ThreadSide`                      | always                   | one line per site that touches state from the wrong thread                                                                        |
| A revision that is never adopted  | always                   | what it waits for                                                                                                                 |
| Render thread statistics          | always                   | `[ORG native] routed updates:` lines: updates, renders, repeats and the longest wait by kind                                      |
