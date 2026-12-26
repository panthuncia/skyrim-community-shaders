# The render graph in Community Shaders

Community Shaders (CS) draws the whole game through [OpenRenderGraph](https://github.com/panthuncia/OpenRenderGraph) (ORG). CS makes the GPU device
itself, on Vulkan (the default) or D3D12. The engine gets D3D11 objects that only look like a device ([Tripwire handles](#tripwire-handles)). If the
graph cannot run, the game stops. No other path draws a frame.

This page says what exists, who owns it and in what order it runs. Other pages:

- [org-passes.md](./org-passes.md): how to write a pass. Start there if that is all you need.
- [engine-rules.md](./engine-rules.md): the threads, and the rules for code that runs in a frame.
- [render-thread.md](./render-thread.md): how game data reaches the render thread.
- [dclf-architecture.md](./dclf-architecture.md): Drawcall Limit Fix (DCLF), the scene renderer that draws the world with this graph.

## The parts

| Part                    | Where                                  | What it does                                                                                      |
| ----------------------- | -------------------------------------- | ------------------------------------------------------------------------------------------------- |
| BasicRHI                | `extern/BasicRHI`                      | The device, queues, command lists and memory, on Vulkan and D3D12.                                |
| ORG                     | `extern/OpenRenderGraph`               | The graph: passes declare what they read and write, ORG makes the order, barriers and memory.     |
| ORGModuleServices (OMS) | `extern/ORGModuleServices`             | Reusable parts over ORG: programs, the presenter, the ImGui backend, common passes.               |
| The runtime             | `src/RenderGraph/RenderGraphRuntime.h` | CS's one graph host, its epochs, frame pacing and deferred releases.                              |
| Frame anchors           | `src/RenderGraph/FrameAnchors.h`       | The points in a frame where a feature's passes run.                                               |
| The recipe              | `src/RenderGraph/Frame/RecipeTable.h`  | The whole frame as one table: stages in order, their steps, and the clients each step holds.      |
| Frame revisions         | `src/RenderGraph/Frame/Revision.h`     | How sizes, settings and graphs change between two frames.                                         |
| Native mode             | `src/RenderGraph/Native/`              | The device, the D3D11 stand-ins, the present, the render thread's loop.                           |
| Engine ports            | `src/EnginePorts/`                     | The engine's own rendering on the graph: targets, textures, buffers, ImageSpace, Scaleform, Bink. |

## How a frame runs

**Epochs.** A frame is a fixed sequence of epochs. Each epoch has a graph of its own, compiled once and kept. A frame prepares, records and submits it
again, and a pass whose inputs did not change keeps its command list. How ORG does this is in `extern/OpenRenderGraph/docs/persistent-epochs.md`. One
`ResourceSequencer` serves every graph, so a pass that reads what an earlier epoch wrote waits for that write, also over queues.

**Stages.** The recipe table names the epochs of each kind of frame. A stage is either one of DCLF's graphs or a CS stage, which holds features'
passes. A world frame runs these, in order:

| Stage          | Owner | What it draws                                                                              |
| -------------- | ----- | ------------------------------------------------------------------------------------------ |
| shadows        | DCLF  | shadow maps                                                                                |
| pre-depth      | CS    | reflections, early feature work, clears                                                    |
| depth          | DCLF  | the depth prepass, reflection faces, first person's depth                                  |
| pre-main       | CS    | the depth copy, shadow masks, light culling and other work the opaque draws read           |
| opaque         | DCLF  | the G-buffer                                                                               |
| deferred+water | CS    | screen-space effects, the deferred composite, water                                        |
| forward        | DCLF  | blended draws                                                                              |
| sun            | CS    | precipitation, glare, the sun's query, water that comes after them                         |
| first person   | DCLF  | first person's colour                                                                      |
| post+UI        | CS    | the upscaler, tonemap, post processing, frame generation, the interface, the present chain |

A loading screen, a main menu, a Bink movie and a frame of a paused world have only the last one.

**A CS stage is one submission.** It is a list of steps, each an anchor and the clients it holds. Reaching an anchor only _stages_ a run: the clients'
commits write their per-frame data. The stage's last step submits everything at once.

**Runs.** Each submission takes a run lease (`org::RunRef`): its upload lists, its latch memory, its statistics range. It goes back when the GPU is
done. An anchor can run any number of times in a frame, and no run waits for another one of its frame. The frame waits for the GPU only for pacing,
with `FrameClock::kSlots` (4) game frames in flight.

**Queues.** Compute passes may go to the async compute queue. On AMD they stay on graphics unless `CS_ORG_ASYNC_COMPUTE` says otherwise.

**The render owner.** One thread at a time runs anchors: the one that last began an engine frame. That is CS's render thread, or the main thread or a
loading thread when they draw. The start of each engine frame claims ownership (`FrameAnchors::ClaimRenderOwnership`), and
`FrameAnchors::IsRenderOwner` answers without taking it. A claim also hands over the right to write staged runs. Never keep a `RunRef` to write later
or from another thread; `ORG_LATCH_OWNER_CHECK=1` logs such a write.

**Graph builds** run off the render thread. The old graph draws until the new one is adopted at a frame's start (`src/RenderGraph/BuildManager.h`).

### Frame revisions

What recordings bind must change in one frame for every pass that uses it. A frame revision does that. Its inputs are new extents of declared
textures, new element counts of declared buffers, new contents of versioned buffers, staged graph builds, and changed frame-wide variables (render
size, settings). A worker lane makes the new versions and records the affected stages against them. When all of it is ready, one frame's Begin adopts
it whole. One revision is prepared at a time, and the newest input wins meanwhile. A new size therefore needs no code in a feature and no device wait,
apart from the [driver workaround below](#hazard-nvidias-d3d12-driver-keeps-old-descriptor-indices).

An import or a version may only change at that adoption point. Anywhere else it is a tap error (`TapError::OutsideAdoption`).

### Failures

An epoch that fails to build, prepare or submit stops the game (`RenderGraph::Fatal`) with the epoch's name and the error. A stage's failed build also
names its clients. A frame that would otherwise be drawn wrongly, such as work no stage took, is a **tap error**
(`src/RenderGraph/Frame/FrameDriver.h`). It stops the game only in builds with `CS_STOP_ON_MISMATCH`: Dev-Fast, the lab builds made from it, and Debug.
Every build that may reach a player (`ALL`, `PR`, `Release`, and so everything CI makes) leaves the work out, logs the error and shows a warning in
the menu. `CS_ORG_MISMATCH_FATAL=0` or `=1` overrides that for a run.

## Frame anchors: attaching feature passes

A feature attaches its passes to an anchor. The feature's group of passes is a _client_, declared once at setup with `Frame::DeclareClient` and named
at a step in the recipe table. [org-passes.md](./org-passes.md) shows how. The anchors, roughly in frame order:

| Anchor                                  | Where it runs                                                                               |
| --------------------------------------- | ------------------------------------------------------------------------------------------- |
| `ReflectionsPrepass`                    | `Deferred::ReflectionsPrepasses`: each reflection cubemap render                            |
| `SkyReflections`                        | a reflection face's sky, once per face (DCLF's sky)                                         |
| `EngineShadowClear`, `EngineFrameClear` | the engine's shadow and frame target clears                                                 |
| `EarlyPrepass`                          | `Deferred::EarlyPrepasses`, after the shadow maps                                           |
| `EngineDepthCopy`                       | the engine's copies of the main depth to `kPOST_ZPREPASS_COPY`                              |
| `DepthDone`                             | after the depth prepass, for Terrain Blending                                               |
| `Prepass`                               | `Deferred::PrepassPasses`, before the main pass's first opaque batch                        |
| `Sky`                                   | the main pass's sky, drawn just before DCLF's opaque draws                                  |
| `DeferredPasses`                        | `Deferred::DeferredPasses`, after the final depth copy                                      |
| `DeferredComposite`                     | the deferred composite                                                                      |
| `PostComposite`                         | the end of `Deferred::DeferredPasses`, for Effects11's rays                                 |
| `EngineDraws`                           | engine draws the graph makes: shadow masks, water, precipitation, blood, menu scenes, glare |
| `EngineCopy`                            | the engine's copy of `kMAIN` that refraction reads                                          |
| `EngineQueries`                         | the sun's occlusion queries                                                                 |
| `ImageSpace`                            | batches of the engine's ImageSpace effects                                                  |
| `VolumetricLighting`                    | the engine's volumetric lighting, once a frame                                              |
| `PostProcessing`                        | before the upscaler                                                                         |
| `Upscale`                               | the upscaler and the change to display size                                                 |
| `Tonemap`                               | the tonemap, with the FX runtime's and Post Processing's effects                            |
| `FrameGeneration`                       | after the end-of-frame effects: the frame without interface, frame generation's inputs      |
| `Interface`                             | each Scaleform display                                                                      |
| `Present`                               | CS's present hook, before the overlay                                                       |
| `Overlay`                               | CS's ImGui frame                                                                            |
| `HDROutput`                             | HDR's output composite                                                                      |
| `Capture`                               | screenshots                                                                                 |

`EngineQueries` is apart from `EngineDraws` because a query heap is reset and resolved in the pass: a client that runs without drawing would overwrite
counts nobody read yet.

- **Order.** In an anchor, passes run by order key, lowest first. The key only matters between passes that don't depend on each other. Leave gaps of 100.
- **Idle.** An anchor whose clients are all inactive submits nothing.
- **A client that left** still has passes in graphs built before it left. The anchors close its run gates at each run until those graphs are replaced,
  so its passes do nothing.
- **DCLF has a schedule of its own** (`src/Features/DrawcallLimitFix/Schedule/Frame.cpp`), because its passes follow scene revisions.

### Rebuilds during play

A rebuild costs CPU time and its change arrives some frames later. So first ask what triggered it and whether the trigger can go. New versions of
declared resources, values written in a commit and run gates need no build. A changed client key or pass list does.

Ask for one with `RenderGraph::Builds::Ask(wanted, why)`, from any thread; it is kept until the adoption point. Never call the host's
`RequestRebuild`. The log names each cause: search `CommunityShaders.log` for `built`. A build every frame mostly comes from a per-frame value in a
client's key.

### Engine draws the graph takes over

The engine's context keeps every bind and drops every draw and dispatch (`src/EnginePorts/Flush/Flush.h`), so work no client takes is not drawn. Each
dropped draw is logged once per caller. `CS_ORG_ENGINE_DRAW_TAP=1` makes it a tap error. A game draw outside the engine's known draw functions is one
already (`CS_ORG_ENGINE_CENSUS_TAP=0` logs it instead).

A family that draws the engine's work of a batch (sky, water, blood) uses `src/SceneRenderer/EngineAccess/Family/`. It declares its client once, at
setup, and gates each run. Before a run it asks whether an open stage holds the client (`Client::CanTake`), then runs it (`RunClient`). If either says
no, the batch is missing from the frame, which is a tap error. `RunDraws` holds a run's draws, so a family has no draw limit. What a run leases goes
to `FrameAnchors::HoldForRun`, which lets go when the GPU is done.

### Third-party GPU work

An SDK's GPU work (Streamline, FSR, XeSS) is recorded inside a graph pass, into the pass's own list. The pass binds the graph's descriptor heaps again
afterwards. Do new SDK work the same way. An SDK that reads descriptor heaps in a command buffer of its own, right behind an epoch that binds heaps,
computed from wrong descriptors on NVIDIA. Its output changed from frame to frame while its inputs were right, and an idle device hid it.

`RenderGraphRuntime::EmitCommands` records commands outside any epoch, between full barriers. It is for the few things that cannot be a pass.

## Graph-backed feature resources

`src/RenderGraph/GraphResources.h` has the types: `Texture2D`, `Texture3D`, `StructuredBuffer`. A feature mostly makes them through
`Frame::DeclareTexture2D` and `Frame::DeclareBuffer` (`src/RenderGraph/Frame/Declare.h`), which give a slot that gets new versions when its size
changes. Constants have no resource: they are latch data or push constants.

- **Lifetime.** `Transient` memory is shared with other transients, so the first use in a frame must be a write. `History` keeps its contents to the
  next frame. `Persistent` lives until its owner drops it.
- **Exports.** `Export` adds D3D11 views of the same memory, for code that still takes an `ID3D11ShaderResourceView*`. An exported resource never
  shares memory, because the graph cannot see that code's use.
- **Release.** The memory goes through `RenderGraphRuntime::ReleaseAfterGpu`, which holds it until the GPU has finished everything submitted so far.
- **Names** are `Feature::Name`. ORG reads the `::` as namespaces, and captures show them.

### Publishing a graph resource to other epochs

A client's resources are known only in its own stages' graphs. A pass in another epoch, such as DCLF's colour pass, can read one that is published
(`src/RenderGraph/PublishedResources.h`).

- `PublishedResources::Publish(texture)` registers it with every graph under its name. Nothing is copied; the sequencer orders the reader after the
  writer.
- A reader earlier in the frame than the writer sees the last frame's contents.
- Only `History`, `Persistent` or exported resources can be published. A shared transient has no contents outside its epoch's run.
- Publish every id at setup, also for a feature that is off: its texture is then one texel. A new id after the first graph build is fatal, because the
  passes that would read it were built without it.
- `PublishedResources::ShaderResourceIndex` gives the descriptor index of the whole resource.

## Static geometry

The engine's static vertex and index buffers (`src/EnginePorts/Buffers/EngineBuffers.h`) lie in one `org::RangePool`,
`RenderGraphRuntime::GeometryPool()`. Objects are packed into pages. When cells go, they leave holes, so the pool moves objects out of pages with many
holes. Large objects have a buffer of their own and never move. What follows:

- **The D3D11 buffer holds the object; a reader of its bytes holds the range.** `Engine::Buffers::Resolve` gives the range, its descriptor and its
  address, which are right as long as the range is held. A moved object gets another range with the same bytes.
- **A shader needs the view and the byte offset.** A buffer does not start at byte 0 of its view. A read past its end returns another object's bytes
  and nothing catches it.
- **Bytes are named by `Contents()`.** A move keeps that number and a write changes it. Key anything made from the bytes by it. Code that keeps an
  address asks the pool what moved (`ReadMoves`).
- **A range given to code that holds no lease** (`HandOut`) never moves again.
- **Development builds check** that each address sent to the GPU lies in a held range
  (`src/Features/DrawcallLimitFix/Diagnostics/Draws/LeaseCheck.cpp`). `ORG_RELOCATION_POISON` and `ORG_RELOCATION_OVERLAP_CHECK` help to find who kept
  an old one.

**Resources the graph writes don't move.** ORG also compacts video memory, by moving textures nothing writes any more. An older recording may still
read the old copy, which is as good as the new one. With a written resource, such a recording would write to the old copy and the write would be lost.
So a memory block with one written resource in it is never given back. Allocate large, long-lived written resources early and together.

## Hazard: driver frees on a thread the GPU waits for

**Rule.** ORG's host thread and the render thread never free driver memory. Frees go to the runtime's deleter thread (`org::Runtime::RetireDetached`,
`DestroyDetached`).

**Why.** On Windows, freeing a GPU address can wait for the GPU inside the kernel. The GPU may be waiting for a timeline value that only later work
gives, and the host thread or the render thread prepares that work. A free on either one is then a deadlock. It showed on AMD's driver, when many old
graphs' resources retired in one frame.

For the same reason a deletion waits for more than ORG's own queues: values signalled outside ORG are noted with `Runtime::NoteExternalPoint`, and a
batch is not sealed while a submission holds values it has not published (`Runtime::AssignmentScope`).

**Reading a slow free.** One over 100 ms logs `ORG runtime: freeing <kind> '<name>' (<bytes> bytes) took N ms`, with where it was marked, the timeline
values it waited for and where they stand. `A sealed point is not reached` means the object was retired while the GPU still used it.
`Every sealed point was reached` means the free waited for something else, such as other queued work or paging. A free still running after a second
logs `the deleter thread has been in one free for`. The allocator frees under its own locks, so a blocked free can also block other threads'
allocations.

## Hazard: NVIDIA's D3D12 driver keeps old descriptor indices

**What the driver does.** Shaders get textures as descriptor indices in root constants. The driver makes versions of a shader with the constants'
values built in. After a size change our lists push the new textures' indices, and the driver can still run a version with the old ones. The shader
then reads a destroyed texture and the device is lost. In a build with `CS_GPU_LEDGER`, `ORG_GPU_LEDGER=2` with `ORG_GPU_LEDGER_HANDLES=1` shows the
pushed words in the device loss report: only new indices, and a fault on an old texture. It has not been seen on Vulkan or other vendors.

**The workaround**, only on NVIDIA with D3D12 (`OpenRenderGraph/DriverWorkarounds.h`): a revision that changes the display or render size makes its
new textures and buffers in the descriptor slots of the ones they replace. An index that is built in then names the new texture. The slots may only be
written while nothing reads them, so the adoption waits until the GPU has finished (`WriteKeptSlots` in `src/RenderGraph/Frame/RevisionAdopt.cpp`).
That is one long frame per size change. The frame placement that follows from the size change does the same. The log line is
`NVIDIA D3D12 driver workaround`.

**What it does not cover:** slots that change for another reason, such as a transient made per registration, streamed textures or a growing buffer. So
declare a transient of the render size with `DeclareTexture2D` and a Transient lifetime, not per registration, when its memory goes away after a size
change.

**Rule.** The workaround is no cover for a stale index of ours. The ledger compares the resource a slot names, not the slot's number, so it still
finds a list that should have been recorded again.

**Testing a later driver.** Run with `ORG_NV_STABLE_SLOTS=0` and change the upscaler's quality many times while other programs load the CPU. If the
device survives a long series, the workaround can go. Its header says what depends on it.

## ImGui on the graph

CS's menu and overlays are ImGui frames drawn by a graph pass at the `Overlay` anchor: OMS's backend (`ORGModuleServices/ImGui/ImGuiBackend.h`) behind
the adapter `src/RenderGraph/ImGuiBasicRHI.h`. It draws onto the interface's target (`Engine::UiTargets`), which is the framebuffer, or HDR's UI
texture. An `ImTextureID` may be a D3D11 view; the adapter resolves it to a graph texture. Draw callbacks (`ImDrawList::AddCallback`) are not run.

## GPU timers from the graph

The graph's own timestamp queries are the only GPU timers. The profiler (the menu's profiling window and the performance overlay) shows each pass as
`<stage> / <pass>`. `CS_GPU_EVENT_TIMERS=<frames>` logs them every that many frames in development builds, as `[GpuEvents]` lines. Kept recordings are
timed as a whole unless `CS_ORG_RECORDING_TIMESTAMPS=1`. Upload lists are not in any pass's time.

To see what the graph executes (passes, barriers, waits between queues), use the [schedule inspector](./render-graph-schedule.md).

## Native mode

CS makes the device, answers the engine's D3D11 calls and presents. This is the only mode; the code is in `src/RenderGraph/Native/`.

### Startup

1. **Switches.** Turning Drawcall Limit Fix off (`CS_DCLF=0`, or its name in `CS_DISABLE_FEATURES`) is an error. The engine's draws are dropped and
   DCLF draws the world, so nothing would be left.
2. **Checks.** No other mod may have loaded a DXVK DLL as the game's D3D11.
3. **Device, swap chain, handles.** At the game's `D3D11CreateDeviceAndSwapChain`, CS makes a BasicRHI device on the adapter the game chose and a
   borderless swap chain. The engine gets tripwire handles and writes them into its own fields.
4. **Engine init.** CS checks that those fields still hold its handles. If another module replaced one, the error names it.
5. **Render graph.** `RenderGraphRuntime::Initialize` puts the graph host on the device.

From the checks on, each part logs an `[ORG native] stage` line, so a start that stops shows how far it got.

### What the engine's D3D11 calls do

The engine still makes textures, buffers and states through its device handle. The handle makes BasicRHI objects:

- **Textures and buffers** are real GPU resources that the graph imports. `STAGING` and `DYNAMIC` ones have upload or readback memory. A texture the
  graph tracks gets its barriers from the graph.
- **Views, states, shaders and layouts** only keep their description, which the ports read.
- **The context** keeps binds and does copies, clears, `Map`, `UpdateSubresource` and mip generation. `Map` waits for the GPU only if the GPU still
  uses that memory. Draws and dispatches do nothing.
- **Queries** measure nothing. Events answer when the GPU is done, and occlusion counts are zero.
- **The swap chain** gives its one back buffer. Fullscreen calls change nothing.

A call the handle does not answer fails and is logged with the caller.

### Present

`Native::Present` runs at the end of CS's present chain. OMS's `Presenter` copies the finished back buffer into the swap chain image and presents it.
Both go through the submission thread, behind the frame's epochs, so the copy follows the frame's last write by queue order. On D3D12 it first waits
for the swap chain's frame-latency object, because D3D12's Present does not wait for it.

Other plugins may draw overlays through D3D11. They get a side device, DXVK on Vulkan and D3D11On12 on D3D12 (`src/EnginePorts/Tripwire/ForeignDraws.h`). What
they draw goes into a texture that CS draws over the frame.

### Native mode on D3D12

The Graphics API menu, or `CS_ORG_NATIVE_BACKEND=d3d12`, picks D3D12. The rest of the code is the same, except:

- Shaders are built to DXIL instead of SPIR-V.
- The system's D3D12 runtime is used when it is new enough, else the Agility SDK the package ships. When neither works, the game runs on Vulkan and a
  warning says so.
- D3D12's Common layout cannot be a render target, depth or UAV, so an engine texture that rests in Common is imported for the graph's exclusive use.

`CS_ORG_NATIVE_VALIDATION=1` turns on the Vulkan validation layer or the D3D12 debug layer.

### Memory write validation

Memcheck (`extern/BasicRHI/memcheck/`, installed by `src/RenderGraph/Validation/Memcheck.cpp`) checks that a pass writes only what it declares. It
needs a build with `CS_ORG_MEMCHECK` (off in the `Release` and `PR` presets) and Vulkan. `ORG_MEMCHECK` turns it on:

- **`guards`** leaves a filled pad after each allocation (`ORG_MEMCHECK_GUARD` bytes) and checks the pads each frame. Copies, clears and attachments
  are checked against the pass's declaration. The frame runs as usual.
- **`content`** does the same, and in the frames of `ORG_MEMCHECK_FRAMES=<from>-<to>` runs one command list at a time and hashes every device-local
  buffer after each. Passes are not batched and there is no async compute, so a finding names one pass. Such a frame takes seconds.

A finding is a log line, `[MEMCHECK] error: <kind> in pass '<pass>'`, and an entry in `findings.jsonl` in `CommunityShaders-Memcheck\<time>` beside
the log:

| Kind                 | Meaning                                                                          |
| -------------------- | -------------------------------------------------------------------------------- |
| `command-undeclared` | a copy, clear or attachment outside the pass's declared writes                   |
| `undeclared-write`   | a buffer changed outside them                                                    |
| `static-write`       | a sealed resource changed                                                        |
| `third-party-write`  | an undeclared write in a pass marked third-party                                 |
| `guard`              | a damaged pad; the allocations on both sides are named                           |
| `unannotated-write`  | a write by a list outside ORG's passes; a warning unless `ORG_MEMCHECK_STRICT=1` |

`ORG_MEMCHECK_STOP=first` ends the game at the first error. `ORG_MEMCHECK_SELFTEST=1` makes one deliberate bad write, to check that the tool finds it.
Texture contents, host-visible memory and D3D12 are not covered.

## Tripwire handles

The objects in the engine's `ID3D11*` fields are tripwire handles (`src/EnginePorts/Tripwire/Tripwire.h`). A handle counts references, answers its own
interfaces and returns its description. Every other method fails harmlessly and logs its caller once, as module and offset, so the log's tripwire
lines name code that still expects a real D3D11 device. `CS_ORG_TRIPWIRE_LOG=1` adds reports with counts.

- A wrapping handle has another object behind it and forwards calls to it. The device, context and swap chain wrap nothing; native mode answers them.
- `Tripwire::GraphResourceOf(pointer)` gives the ORG resource behind a handle.
- The last release can come from any thread. The ORG resource goes through `ReleaseAfterGpu`, so the memory outlives the GPU's use.
- Never give a handle to another D3D11 device, such as the one for other plugins' overlays. It takes the object for one of its own class and crashes.

`tools/generate-tripwire-interfaces.py` makes the method lists (`TripwireInterfaces.inl`) from the Windows SDK's headers. A list that does not match
the SDK does not compile.

## Switches

`src/Utils/SwitchTable.h` lists every switch with its description. Read one only through `src/Utils/Switches.h`; each is read once and kept for the
session. A value comes from the environment, `CommunityShaders.env` or `CommunityShaders-DCLF.ini`, both beside `CommunityShaders.log`, with one
`NAME=value` per line.

The ones used most for the graph:

| Switch                                | Effect                                                                            |
| ------------------------------------- | --------------------------------------------------------------------------------- |
| `CS_ORG_NATIVE_BACKEND=vulkan\|d3d12` | The graphics API, over the menu's choice.                                         |
| `CS_ORG_NATIVE_VALIDATION=1`          | API validation. `SARP_D3D12_GPU_VALIDATION=1` adds GPU-based validation on D3D12. |
| `BASICRHI_VK_CRASH_MARKERS=1`         | GPU crash markers and fault reports on Vulkan.                                    |
| `ORG_FRAME_PLACEMENT=0`               | Each graph packs its own transients, instead of one layout for the whole frame.   |
| `CS_ORG_DROP_COMMIT_TEST=<n>`         | Drops a stage's work every nth commit, to test work that must happen once.        |

## Building

`cmake/RenderGraph.cmake` builds ORG and its libraries from the submodules in `extern/` (`git submodule update --init` fetches them). They are
required. Set `CS_ORG_ROOT` to another folder with the same layout to build against a local copy.
