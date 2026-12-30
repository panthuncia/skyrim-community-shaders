# Writing and scheduling render graph passes

How to put GPU work on the render graph (OpenRenderGraph, ORG): how a pass is built, where it runs in the frame, how it is recorded, and the rules
that keep it correct. To add a feature, start from [the feature template](../new-feature-template/NewFeatureReadme.md), a small port that compiles.
Most features need only sections 1, 2, 4 and 6 to 8, because `AnchorPasses` (section 3) writes the pass classes for you.

- [engine-rules.md](./engine-rules.md): the threads, the rules every change follows, and which helper to use.
- [render-graph.md](./render-graph.md): how CS runs the graph.
- [shader-rules.md](./shader-rules.md) and [shader-workflow.md](./shader-workflow.md): the shaders.
- [debugging.md](./debugging.md): finding problems.

## 1. The mental model

**The graph.** Each pass declares the resources it reads and writes. The graph orders the passes and places every barrier and every wait between
queues. A pass records only its own work.

**Stages and anchors.** The frame is cut into epochs, each with its own graph. The ones that hold features' passes are CS's stages, listed in the
recipe table (`src/RenderGraph/Frame/RecipeTable.h`). A stage is a list of steps. Each step is a point in the frame, called an anchor
(`FrameAnchors::Anchor`), and names the clients whose passes run there.

**Clients.** A feature registers a client (`FrameAnchors::ClientDesc`): an id, its passes, the resources to register, and callbacks.

**Kept recordings.** Command lists are recorded once and submitted again every frame, until a setting, a size, a client or a resource's version
changes. So a pass's commands must not contain per-frame values. Those reach the GPU through latches and run gates, which the recording points at
(section 6).

**Across epochs.** Every graph uses one resource sequencer. A read in a later epoch waits for the write in an earlier one.

**Threads.**

| Code                                     | Thread                                                           | May read                              |
| ---------------------------------------- | ---------------------------------------------------------------- | ------------------------------------- |
| Setup, a client's key, make and `commit` | the render owner (`FrameAnchors::IsRenderOwner`)                 | CS state, snapshots, adopted settings |
| A pass's `Declare` and `Prepare`         | where the graph is built or its revision prepared, off the frame | what the pass was made with           |
| A pass's `Record`                        | the graph host's thread, or a recording worker                   | its arguments and `a_recording.Run()` |

## 2. The rules

1. **Declare every access** and let the graph place the barriers. Never write a barrier to order one pass against another.
2. **A hidden dependency is declared, not timed.** When a pass hands another a value while recording, or uses a resource through a raw descriptor,
   declare the use, or call `KeepOrder()` on both. Never fix an ordering fault with a frame count or a delay. Find the hook, event or declaration that
   is missing.
3. **Name everything.** Resources are `"Feature::Name"`, clients `"cs.<feature>"`, passes `"cs.<feature>.<step>"`. RenderDoc, the schedule and the logs
   show the names.
4. **A setup failure is fatal.** `Port<T>::BeginSetup` and every setup factory end the game with the port's name, so don't check them.
5. **Clamp settings when they load.** They become part of a client's key or a program's defines, and a broken `.ini` must not crash the game.

## 3. Writing a pass

### From a description

`src/RenderGraph/AnchorPasses.h` makes the common passes: `Draw` (a fullscreen pixel stage), `Dispatch`, `Copy` and `Clear`. A `Builder` collects
them, and `TakeOrFatal` returns the list for `ClientDesc::passes`:

```cpp
using namespace RenderGraph::AnchorPasses;
const auto main = FrameAnchors::EngineTexture(FrameAnchors::Colour(RE::RENDER_TARGETS::kMAIN));

Builder builder(FrameAnchors::Anchor::PostComposite, "cs.new-feature", 0, latch, gate);
builder.Add(Dispatch{ .name = "saturation",
	.program = program.Get(),
	.bindings = { Bind::Uav(main), Bind::Latch(0) },  // in the order of the shader's resource list
	.gate = 0 });
a_client.passes = builder.TakeOrFatal("New Feature");
```

`Bind` has a kind for each entry a shader's list can hold: `Srv`, `Uav`, `Latch` (an offset in the client's latch), `Shared` (CS's shared constants),
`Published` (another feature's resource) and more. A `Dispatch` with `steps` makes several dispatches in one pass, for example one for each mip:
`Bind::Step` is the dispatch's number, and `Bind::PerStep` has a view or a constant for each. The passes record on workers, and per-frame values reach them only through the latch and the gate.

### One dispatch without a class

A compute pass outside the anchors that is a single dispatch is described with `org::services::MakeDispatchPass`
(`extern/ORGModuleServices/include/ORGModuleServices/Passes/DispatchPass.h`). `declare` declares the accesses and binds each view to the field of
the constant block that takes its index. `prepare` returns the run's program, constants, latch and group counts:

```cpp
org::services::DispatchPassDesc<MyConstants> desc;
desc.declare = [state](org::PassBuilder& a_builder, auto& a_views) {
	a_views.Bind(&MyConstants::rowsIndex, a_builder.UnorderedAccess(*state->rows).View());
};
desc.prepare = [state](const org::PassPrepareContext& a_preparation) {
	org::services::Dispatch<MyConstants> dispatch;
	dispatch.kernel = state->program;
	dispatch.Groups(::RenderGraph::LinearGroups(GroupsFor(a_preparation, *state)));
	return dispatch;
};
return org::services::MakeDispatchPass(std::move(desc));
```

What the dispatch depends on beyond the preparation's values goes in the optional `revision`.

### A pass class of your own

Write one when the work does not fit. It derives from `org::TypedRenderGraphPass<Derived, FrameData, Bindings>`
(`extern/OpenRenderGraph/include/RenderPasses/Base/TypedRenderGraphPass.h`), whose header comment is the contract:

```cpp
struct MyBindings { org::DeclaredViewToken input, output; };
struct MyFrame { std::shared_ptr<const ComputeProgram> program; bool operator==(const MyFrame&) const = default; };

class MyPass final : public org::TypedRenderGraphPass<MyPass, MyFrame, MyBindings>
{
public:
	MyBindings Declare(org::PassBuilder& a_builder);                              // what it reads and writes
	void Revision(std::vector<std::uint64_t>& a_out) const;                       // what Record depends on beyond its bindings
	MyFrame Prepare(const MyBindings&, const org::PassPrepareContext&) const;     // values for this recording
	static void Record(const MyBindings&, const MyFrame&, org::PassRecordContext&);  // the commands
};
```

- **`Declare`** runs at each graph build and returns the tokens `Record` needs. It is the only place a pass says what it touches.
- **`Revision`** appends what the commands depend on, mostly the address of the program (`FrameAnchors::RevisionOf`). While the words stay equal, the
  recording is kept. A pass without it is recorded every time, so every pass should have one.
- **`Prepare`** is optional.
- **`Record`** is static. It may run on another thread, and what it records is submitted many times.

`org::PassBuilder` (`extern/OpenRenderGraph/include/Render/PassBuilders.h`) has a method per access. Each returns a use, whose `.View()` is the token
for the shader's descriptor index:

| Use                                          | Method                                                               |
| -------------------------------------------- | -------------------------------------------------------------------- |
| Shader read, a mip or slice through the view | `ShaderResource(r, org::SrvView{...})`                               |
| Shader write or read-write                   | `UnorderedAccess(r, org::UavView{...})`                              |
| Clear by UAV                                 | `UnorderedAccessClear(r)`                                            |
| Colour target                                | `RenderTarget(r, org::RtvView{...})`, `RenderTargetClear(r)`         |
| Depth                                        | `DepthRead(r)`, `DepthReadWrite(r)`                                  |
| Constants                                    | `ConstantBuffer(r)`; `SharedConstants::Declare` for CS's shared ones |
| Copies                                       | `CopySource(r)`, `CopyDestination(r)`                                |
| Indirect arguments, vertices, indices        | `IndirectArguments(r)`, `VertexBuffer(r)`, `IndexBuffer(r)`          |

`r` is a graph resource, a versioned slot (`org::ResourceResolverAndRange(*slot)`), a `FrameAnchors::Texture` or a registered name. Other calls:

- `PreferQueue(org::QueueKind::Compute)` or `Graphics`. Most CS passes stay on graphics.
- `MayNotWrite()`: the pass skips its writes on some runs, so what it writes first must not share memory.
- `RecordAtExecution()`: record after the run's commit (section 5).
- `KeepOrder()`: the pass does something its declarations do not show.
- `InternalTransition(r, org::ResourceState{...})`: the pass itself leaves `r` in another state.

## 4. Scheduling a pass

### The setup

A feature's graph side is a port, a class deriving from `RenderGraph::Port<T>` (`src/RenderGraph/Port.h`). The feature calls its setup from
`SetupResources`:

```cpp
bool FooPasses::Setup()
{
	if (!BeginSetup())  // null once set up; fatal when the graph does not run
		return IsActive();
	auto state = std::make_unique<Impl>();
	// programs, resources, the client
	impl = std::move(state);
	return true;
}
```

### The client

`RenderGraph::Frame::DeclareClient` (`src/RenderGraph/Frame/Declare.h`) is the one way to register. It takes the id, what the registration depends on
(`Frame::DependsOn(Frame::Vars::DisplaySize(), setting, ...)`), a key function and a make function. A client that never changes takes only the id and
the make function. `Frame::DeclareKeyedClient` gives the frame the key its registration was made from.

- **The key** is what the registration depends on. Return `std::nullopt` for no client. An equal key does nothing; a new one registers the client
  again and builds its graphs. Never put a per-frame value in it.
- **The make** fills the `FrameAnchors::ClientDesc` (`src/RenderGraph/FrameAnchors.h`):

| Field                | What it does                                                                                                  |
| -------------------- | ------------------------------------------------------------------------------------------------------------- |
| `id`                 | `"cs.<feature>"`. It must be in a step of the recipe table, or the game stops and names it.                   |
| `passes`             | `PassDesc`s: `name`, `anchor`, `order`, `kind` (`Compute`, `Copy`, `Render`), `make`, `atExecution`.          |
| `registerResources`  | Registers the client's resources with the graph, at each build.                                               |
| `commit`             | On the render owner, each run: writes the run's latches and opens gates.                                      |
| `active`, `declared` | Whether the client works this run, or this frame. Off, its passes record only barriers.                       |
| `executed`           | Called after the stage with this commit's values was submitted. The signal that work reached the GPU.         |
| `sharedConstants`    | The stage copies CS's shared constant buffers into graph buffers for the client.                              |

A hook that several clients work at calls `FrameAnchors::Run(anchor)`, and `active` answers whether each has work. Code that knows whose work it
has calls `FrameAnchors::Tap(id)`; that client needs no `active`. Both return whether a client's `commit` ran.

### Where it runs and in what order

1. **Pick the anchor**: `PassDesc::anchor`. `enum class Anchor` in `src/RenderGraph/FrameAnchors.h` lists them, each with where it runs.
2. **Add the client id to that anchor's step** in `RecipeTable.h`. When a step is full, raise `kMaxNames`.
3. **Set the order.** Passes that touch the same resource keep their authored order: the steps in recipe order, then each step's passes by `order`.
   Independent passes may run in any order.

### Conditions

| What changes                                                                        | Where it goes                                                                                  |
| ----------------------------------------------------------------------------------- | ---------------------------------------------------------------------------------------------- |
| A value, every frame                                                                | The latch                                                                                      |
| Whether a pass has work, with the run or the game world (weather, location, combat) | A run gate. If memory matters, the texture also exists only while needed (`Frame::ExistsWhen`) |
| Whether the whole client takes part in a frame                                      | `declared`                                                                                     |
| Which passes or shaders there are, when the user changes a setting                  | The client's key                                                                               |
| Something that must happen once (a reset, a first fill, a capture)                  | A gate entry the commit opens while a `Frame::OneShot` is due                                  |
| A lookup table or map made again when its settings change                           | A gate entry the commit opens while a `Frame::KeyedBake` is due for the key                    |

- **A closed gate** gives zero groups or vertices, so the kept recording stays valid and does nothing (`src/RenderGraph/RunGate.h`).
- **A `OneShot`** (`src/RenderGraph/Frame/OneShot.h`) completes when the stage is submitted. After a dropped frame it is still due, and it is due
  again when the texture it wrote is replaced. Its work must give the same result if it runs twice. `CS_ORG_DROP_COMMIT_TEST=<n>` drops commits to
  test it.
- **A new key** builds several graphs again, off the render thread. The old ones draw until then, so the change shows some frames later. That is fine
  for a setting in the menu; game state should use a gate.

## 5. Recording: ahead, at execution, on workers

**Ahead** is the default. The stage is recorded when its revision is prepared, off the render thread. `Record` runs again only after a graph build, a
new version of a resource the pass declares, or changed `Revision` words.

**At execution** (`PassDesc::atExecution`). The pass is recorded after the run's commit. Use it when the commands themselves depend on the run: a draw
list of varying length, an ImGui frame. `SkipsAtExecution` lets it record nothing when there is no work. `kRecordKeyedBySkip` and
`RecordKeyAtExecution` let the graph keep the list while the answers stay the same.

**On a worker.** Passes recorded at execution are recorded on workers. The pass opts in with `static constexpr bool kRecordOnWorker = true;`. One that
waits for work the commit only started declares `WhenRecordable`. A late pass without the opt-in stops the game in development builds
(`CS_ORG_LATE_RECORD_STRICT=0` lets it record elsewhere).

`Record` must not wait, make graph resources or build programs. What it binds that the graph does not own stays alive through
`a_recording.Retain(owner)`.

## 6. Per-frame values

- **Latches** (`org::LatchBlock`, made with `RenderGraph::MakeLatch`): a small host-visible region per run. The commit writes with
  `latch->WriteValue(run, offset, value)`; `Record` finds it with `latch->At(a_recording.Run())`. A large block that a hot shader reads many times
  should bind the region's constant view (`Bind::Constants`, [shader-workflow.md](./shader-workflow.md#dual-target-shaders-vulkan-and-d3d12)).
- **Run gates** (`RenderGraph::RunGate::Create(name, entries)`): dispatch or draw counts. Every run starts with them closed. The commit opens
  entries with `OpenDispatch` or `OpenDraw`.
- **Run slots** (`org::RunSlots<T>`): one immutable CPU object per run, stored by the commit and taken by a pass recorded at execution. For data too
  large or irregular for a latch.
- **Staging** (`RenderGraph::AcquireStaging`, `src/RenderGraph/FrameStaging.h`): memory for a run's uploads.
- **Shared constants** (`src/RenderGraph/SharedConstants.h`): CS's FrameBuffer, SharedData and FeatureData. Set `sharedConstants` and
  bind `Bind::Shared()`.

Read a setting in the commit with `.Adopted()`, the value of the frame being drawn. Take the run inside the commit (`RenderGraph::RunGate::Current()`)
and never keep it to write later. `ORG_LATCH_OWNER_CHECK=1` reports a write from the wrong thread.

### Game data for a pass

The render side never reads engine memory. A pass that needs the weather, the player or the time gets it from the frame snapshot: the game thread
copies the values into a block once per update, and every render of that snapshot reads the same block.

1. Add an id to `Snapshot::BlockId` (`src/Snapshot/FrameSnapshot.h`).
2. Declare the block: plain values, no engine pointers.

    ```cpp
    struct Block
    {
    	static constexpr Snapshot::BlockId kId = Snapshot::BlockId::MyFeature;
    	float cloudiness = 0.0f;
    	bool operator==(const Block&) const = default;
    };
    ```

3. Register a capture in `PostPostLoad`, and read the engine in it through `CS_ENGINE_READ`. It runs on the game thread.

    ```cpp
    void MyFeature::PostPostLoad() { Snapshot::RegisterCapture(&MyFeature::Capture); }

    void MyFeature::Capture(Snapshot::Builder& a_builder)
    {
    	Block block{};
    	if (const auto* sky = CS_ENGINE_READ(Sky, globals::game::sky))
    		block.cloudiness = GetCloudiness(*sky);
    	a_builder.Set(std::move(block));
    }
    ```

4. Read it in the client's `commit` and write it to the latch. It is null before the first capture.

    ```cpp
    const Block* block = Snapshot::CurrentBlock<Block>();
    latch->WriteValue(RenderGraph::RunGate::Current(), 0, Constants{ .cloudiness = block ? block->cloudiness : 0.0f });
    ```

A render can repeat a snapshot or skip one. An animation that follows game time uses `GameStep()`, not a count of renders
([render-thread.md](./render-thread.md), "The rules that keep it correct"). `src/Features/AtmosphericOptics.cpp` is a complete example.

## 7. Resources

### Your own

`Frame::DeclareTexture2D` and `Frame::DeclareBuffer` (`src/RenderGraph/Frame/Declare.h`) make a slot whose size follows a variable, such as the render
size. A new size is a new version, made off the render thread, and needs no build. Passes declare the slot (`Versioned()`, or `BufferVersions()` for a
buffer). A resource of fixed size can be a plain `Texture2D`, `Texture3D` or `StructuredBuffer` (`src/RenderGraph/GraphResources.h`): register it with
`Register(graph)` in `registerResources` and declare `Graph()`. Each states its lifetime:

| `Lifetime`   | Contents                                                      | Shares memory        |
| ------------ | ------------------------------------------------------------- | -------------------- |
| `Transient`  | written before any read, every frame; read only in that frame | yes, unless exported |
| `History`    | read in a later frame                                         | never                |
| `Persistent` | written once, or when a setting changes                       | never                |

- A transient's first use in a frame must be a write. Before it, the memory holds another resource's data.
- A history is born zeroed, so it needs no clear pass. `Options::birth` sets other first contents (`Frame::Birth`).
- A reset is a flag in the constants with which the pass takes nothing from the old contents, never a new version: that needs the memory twice, often
  at the end of a load. Screen history has a helper for it, `Frame::TemporalHistory`. New versions are for a changed size or format.
- `Options::d3d11` adds D3D11 views, only for code that still takes one.
- A slot can have its next size before the pass is registered for it. So take a draw's render area from the bound version: `AnchorPasses::Draw`
  without a viewport does, and `FrameAnchors::Texture::PreparedSize` gives it in `Prepare`.

### The engine's

- Engine targets: `FrameAnchors::EngineTexture(FrameAnchors::Colour(RE::RENDER_TARGETS::kMAIN))`, or `Depth(...)`, `Cubemap(...)`.
- Another texture behind a D3D11 view: `FrameAnchors::ImportTexture("cs.d3d11.<name>", { .texture, .srv, .uav, .rtv })`. Import in a client's key or
  make, never mid-frame.
- A texture the engine loaded from a file: `DCLF::GpuTextures::ResolveBinding(srv)`, which returns a `Util::Resolved` (`src/Utils/Resolved.h`). Leave
  the draw out while it `Waits`, and use `OrNull` where an empty slot should read zero. Retain the binding in the recording. Never keep a result (a
  bake, a cached copy) that was drawn while a texture was waited for.

### Across epochs

A client's resources are known only in its own stages. To let a pass elsewhere read one, publish it at setup:
`PublishedResources::Publish(id, texture)`. render-graph.md, "Publishing a graph resource to other epochs", has the rules.

## 8. Shaders and programs

- **Building.** The program service (`src/RenderGraph/ProgramService.h`) builds programs, never the render thread.
  `RenderGraph::Programs::Queue(owner, ComputeProgram::Desc{...})` at setup returns a `Fixed<ComputeProgram>`; read it with `.Get()`. One that depends
  on settings is declared with `Frame::DeclareProgram` or `Frame::ProgramSet`, and the next revision waits for it. A failed build is fatal.
- **Kinds.** `ComputeProgram` and `RasterProgram`. A raster program is a fullscreen triangle by default.
- **Bindings.** A shader lists its resources with `Common/OrgResources.hlsli`, which turns the list into handles in the push block. In C++ a struct
  mirrors the block: a `ShaderBindings::Handle` per resource, then the constants. `Record` fills each handle with `a_recording.Index(token)`.
  `ShaderBindings::Words<Block>()` checks the 32-word limit when compiling. Samplers come from `ShaderBindings::Sampler(preset)`, or from `CreateSampler` for another description. Both share one sampler per description.
- **Blend factors are fixed in a kept recording.** When one follows a setting, return the factor in the pixel's alpha and blend by `SrcAlpha`.
- **Hot reload.** An edited shader reaches a running game ([dclf-hot-reload.md](./dclf-hot-reload.md)). The graphs are built
  again with the new pipelines, and one frame revision switches to them.

## 9. Barriers inside a pass

A pass with several steps may synchronize them itself, on resources it declared. It must leave every resource in its declared state.

- `a_recording.UavBarrier()` between a dispatch that writes a UAV and one that reads it. Terrain Shadows does this
  (`src/Features/TerrainShadows/TerrainShadowsPasses.cpp`).
- `a_recording.BufferBarriers({ tokens }, before, after)` for declared buffers.
- `Commands().Barriers(...)` with `InternalTransition` in the declaration when the pass moves a resource to another kind of access, as the Bink pass does
  between copying a chunk of a movie and drawing it (`src/EnginePorts/Bink/BinkGraph.cpp`).

## 10. Readback

`org::RunReadback` (`extern/OpenRenderGraph/include/Render/RunReadback.h`) copies small results to the CPU. They arrive some frames later, and nothing
waits. Each has a stamp naming the run that wrote it; compare it before you trust the value. Never add a map or flush that waits for the GPU.

## 11. Drawing scene objects

A pass that wants every object of some kind from its own cameras registers a view set with Drawcall Limit Fix instead of writing culling and draws.
See [view-sets.md](./view-sets.md).

## 12. Debugging

[debugging.md](./debugging.md) picks the tool, and shows [how to look at what a pass wrote](./debugging.md#looking-at-gpu-data).
[Finding a missing declaration](./render-graph-schedule.md#finding-a-missing-declaration) covers accesses you did not declare.
`CS_GPU_EVENT_TIMERS=<frames>` logs each pass's GPU time. Tracy zones (`ZoneScopedN`) mark CPU work.

## 13. Worked examples

- **A fullscreen pass:** `src/Features/PostProcessing/Passes/Vignette.cpp`, a whole effect in one function: an output image, a latch region for the
  constants, one draw. The pass class behind it is `FullscreenPass` in `src/RenderGraph/AnchorPasses.cpp`.
- **Compute passes that depend on each other:** `src/Features/LightLimitFix/LightCulling.cpp`. `build-clusters` writes the cluster buffers and
  `cull-lights` reads them; the graph places the barrier between them. The buffers follow the render size (`DeclareClusterBuffer`), matrices are in
  the latch, group counts are in the gate, and the results are published for DCLF.
- **A result from the last frame:** `src/Features/PostProcessing/Passes/HistogramAutoExposure.cpp`. The adaptation is a `History` buffer. Its first
  fill and its restart are `Frame::OneShot`s that open a reset dispatch. A readback shows the histogram in the menu.

## 14. Checklist for a new pass

- [ ] Every resource the pass touches is declared with the right access, and named.
- [ ] `Revision` covers everything `Record` depends on beyond its bindings and run.
- [ ] `Record` reads only its arguments and `Run()`. A late pass sets `kRecordOnWorker`.
- [ ] Per-frame values are in a latch, a gate or a run slot, written by the commit.
- [ ] The client id is in the recipe table's step for its anchor.
- [ ] Settings reach the pass through the commit, the client's key or a declared program, and are clamped when loaded.
- [ ] Transient resources are written before they are read; anything read next frame is `History`.
- [ ] No barrier orders this pass against another.
- [ ] A shuffled run (`CS_ORG_SHUFFLE_PASSES`) and a run with `CS_ORG_NATIVE_VALIDATION=1` are clean.
