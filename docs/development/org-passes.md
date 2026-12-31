# Writing and scheduling render graph passes

How to put GPU work on the render graph (OpenRenderGraph, ORG): how a pass is built, where it runs in the frame, how it is recorded, and the rules
that keep it correct. To add a feature, start from [the feature template](../new-feature-template/NewFeatureReadme.md), a small port that compiles.
Most features need only sections 1 to 8. Section 15, "Advanced", has the layer below: latches, run gates, client keys and pass classes. Read it when
a pass doesn't fit the builder, or when you change a port that uses them.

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
changes. The builder of section 3 takes care of this: what a pass's `prepare` gives each frame reaches the GPU without a new recording.

**Across epochs.** Every graph uses one resource sequencer. A read in a later epoch waits for the write in an earlier one.

**Threads.**

| Code                                     | Thread                                                           | May read                              |
| ---------------------------------------- | ---------------------------------------------------------------- | ------------------------------------- |
| Setup, a client's make, `prepare`        | the render owner (`FrameAnchors::IsRenderOwner`)                 | CS state, snapshots, adopted settings |
| A `Custom` pass's `declare`              | where the graph is built, off the frame                          | what the pass was made with           |
| A `Custom` pass's `record`               | a recording worker                                               | its arguments and constant captures   |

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

`src/RenderGraph/AnchorPasses.h` makes passes from descriptions. The kinds of passes, `Bind` and what a `prepare` takes come from the submodule
`extern/ORGModuleServices` (OMS), and each field is explained there: `Passes/PassList.h` and `Passes/PassRuns.h`. CS's `Builder` gives the result to
a frame anchor's client. In the client's make (section 4), fill a `Builder` and call `Finish` last:

```cpp
using namespace RenderGraph::AnchorPasses;
const auto main = FrameAnchors::EngineTexture(FrameAnchors::Colour(RE::RENDER_TARGETS::kMAIN));

Builder builder(FrameAnchors::Anchor::PostComposite, "cs.new-feature");
builder.Add(Dispatch{ .name = "saturation",
	.program = program.Get(),
	.bindings = { Bind::Uav(main), Bind::Constants<SaturationConstants>() },
	.prepare = [](Run<SaturationConstants>& a_run) {
		a_run.Dispatch({ .Saturation = settings.Saturation.Adopted() }, Util::RenderDispatchCount());
	} });
a_client.active = [] { return settings.Enabled.Adopted(); };
builder.Finish(a_client);
```

- **`bindings`** declares what the pass uses, one `Bind` for each entry of the shader's resource list, in its order. The graph takes the barriers from
  it. Besides `Srv`, `Uav` and `Constants<T>` there are `Shared` (CS's shared constants), `Published` (another feature's resource), `Handle` (a
  sampler) and views of a mip, an array or a cube.
- **`prepare`** runs every frame the client is active. Each `Dispatch` call is one dispatch with its constants and thread groups. A frame on which it
  calls nothing costs nothing. If the size never changes and there are no constants, leave `prepare` out and set `.groups`.
- **An inactive client's passes don't run.** `Copy` and `Clear` are the exception: without a `prepare`, they run whenever their stage does.
- **`Finish`** fills in the client's `id`, `passes` and `commit`, and registers the textures and buffers of your own that the passes name.

| Pass       | For                                                | `prepare` takes and calls                        |
| ---------- | -------------------------------------------------- | ------------------------------------------------ |
| `Dispatch` | a compute shader                                   | `Run<T>&`, `a_run.Dispatch(constants, groups)`   |
| `Draw`     | a fullscreen pixel shader                          | `DrawRun<T>&`, `a_run.Draw(constants)`           |
| `Copy`     | a texture into one of the same size and format     | `CopyRun&`, `a_run.Copy()`                       |
| `Clear`    | a texture with a UAV                               | `ClearRun&`, `a_run.Clear()`                     |
| `Custom`   | anything else                                      | `RecordRun<Data>&`, `a_run.Record(data)`         |

Without constants, write `Run<>&` and `a_run.Dispatch(groups)`. The other types follow the same pattern.

**Several dispatches in one pass.** Set `.steps` to the most that `prepare` makes and call `Dispatch` for each, with constants of its own. There is no
barrier between them, so none may read or write what another writes. `Bind::Step` is the dispatch's number, and `Bind::PerStep` gives each its own view,
such as a mip. A dispatch that reads what another wrote is a pass of its own.

### The constants

Declare the struct once, in a small `.hlsli` next to the shader, and include it from the shader and from the C++ file:

```hlsl
// Included by SaturationCS.hlsl and NewFeaturePasses.cpp.
struct SaturationConstants
{
	float Saturation;
};
```

The build puts every feature's `Shaders` folder on the C++ include path. HLSL and C++ must place each field at the same offset, and the compiler checks
it: no field may cross a 16-byte row, so order the fields or add padding ones. A matrix is `RowMatrix` (`Common/ConstantFields.hlsli`).

`Bind::Constants<T>()` belongs to a `CBUFFER` entry of the shader's list, which the shader reads with `ORG_CB(Name).Field`. `Bind::Latch<T>()` belongs
to a `LATCH` entry, which it reads with `Name.Field`. Both hold the same values. Use `CBUFFER` in new shaders, since it reads faster.

### A pass of your own

`Custom` is for work the other kinds don't cover. It has three functions:

```cpp
builder.Add(Custom{ .name = "clear",
	.kind = FrameAnchors::PassKind::Render,
	.declare = [target](org::PassBuilder& a_pass) { return a_pass.RenderTarget(target).View(); },
	.prepare = [state](RecordRun<ClearColour>& a_run) {
		if (state->pending)
			a_run.Record({ state->colour });
	},
	.record = [](const org::DeclaredViewToken& a_target, const ClearColour& a_colour, org::PassRecordContext& a_recording) {
		// the commands, through a_recording.Commands()
	} });
```

- **`declare`** names every access (the table of methods is in section 15, "A pass class") and returns what `record` needs of it, any value type.
- **`prepare`** asks for the work, and hands over the frame's data. `RecordRun<>` has none.
- **`record`** makes the commands. It runs on a worker, after `prepare`. It may use its arguments and captures that never change, and nothing else. It
  must not wait, make graph resources or build programs. What it binds that the graph does not own stays alive through `a_recording.Retain(owner)`.

A `record` that opens a render pass on textures that can be resized needs the size of the versions it is recorded with. Name the textures in `.sized`, and
take a `const FrameAnchors::Texture::Size&` before the recording. The terrain depth's clear does (`src/Features/TerrainBlending/TerrainBlendingPasses.cpp`).

It is recorded again on every frame that asks for it. `.kept = true` submits the first commands again instead. Set it only when `record` depends on
nothing but its bindings and that size; a pass with data can't have it. Register the textures that only a `Custom` declares in `a_client.registerResources`, before
`Finish`. Cloud Shadows (`src/Features/CloudShadows/CloudShadowsPasses.cpp`) has a complete one.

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

`RenderGraph::Frame::DeclareClient(id, make)` (`src/RenderGraph/Frame/Declare.h`) is the one way to register. A client whose passes or programs follow
a setting or a size also has a key (section 15). The make fills the `FrameAnchors::ClientDesc` (`src/RenderGraph/FrameAnchors.h`):

| Field                | What it does                                                                                                  |
| -------------------- | ------------------------------------------------------------------------------------------------------------- |
| `active`             | Whether the client works this run. Off, no `prepare` runs and its passes do nothing.                          |
| `declared`           | The same for a whole frame, read at its start. Off, its passes record only barriers.                          |
| `registerResources`  | Registers resources of the client's that `Finish` can't see: indirect arguments and what a `Custom` declares. |
| `executed`           | Called after the stage with this run's values was submitted.                                                  |

`Finish` sets the rest: `id`, which is `"cs.<feature>"` and must be in a step of the recipe table, or the game stops and names it, then `passes`,
`commit` and `sharedConstants`. Set your fields before you call it.

A hook that several clients work at calls `FrameAnchors::Run(anchor)`, and `active` answers whether each has work. Code that knows whose work it
has calls `FrameAnchors::Tap(id)`; that client needs no `active`. Both return whether a client's work was taken.

### Where it runs and in what order

1. **Pick the anchor**, the builder's first argument. `enum class Anchor` in `src/RenderGraph/FrameAnchors.h` lists them, each with where it runs.
2. **Add the client id to that anchor's step** in `RecipeTable.h`. When a step is full, raise `kMaxNames`.
3. **Set the order.** Passes that touch the same resource keep their authored order: the steps in recipe order, then each step's passes by order
   number. A builder numbers its passes in the order you add them, from its third argument on.
   Independent passes may run in any order.

### Conditions

| What changes                                                                        | Where it goes                                                                                         |
| ----------------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------- |
| A value, every frame                                                                | The constants `prepare` gives                                                                         |
| Whether a pass has work, with the run or the game world (weather, location, combat) | An `if` in `prepare`. If memory matters, the texture also exists only while needed (`Frame::ExistsWhen`) |
| Whether the whole client has work                                                   | `active`, or `declared` for a whole frame                                                             |
| Which passes or shaders there are, when the user changes a setting                  | The client's key (section 15)                                                                         |
| Something that must happen once (a reset, a first fill, a capture)                  | `prepare`, while a `Frame::OneShot` is due                                                            |
| A lookup table or map made again when its settings change                           | `prepare`, while a `Frame::KeyedBake` is due for the key                                              |

- **A `OneShot`** (`src/RenderGraph/Frame/OneShot.h`) completes when the stage is submitted. After a dropped frame it is still due, and it is due
  again when the texture it wrote is replaced. Its work must give the same result if it runs twice. `CS_ORG_DROP_COMMIT_TEST=<n>` drops commits to
  test it.
- **A new key** builds several graphs again, off the render thread. The old ones draw until then, so the change shows some frames later. That is fine
  for a setting in the menu; game state should use a gate.

## 5. Per-frame values

`prepare` runs on the render owner, just before the frame's work is submitted. The passes' functions run in the order you added them.

- **It may read** settings through `.Adopted()` (the value of the frame being drawn), snapshot blocks (section 6) and what the render side owns.
- **It may not** read engine memory, wait, lock or write engine state.
- **It outlives the function that made it.** Capture by value, or a pointer to what lives as long as the client.

**A value for several passes.** `EachRun` computes it once per run, before the first `prepare`. If it returns an empty optional, no pass of the builder
has work on that run:

```cpp
const auto sun = builder.EachRun([]() -> std::optional<Sun> { return FindSun(); });
builder.Add(Dispatch{ ...,
	.prepare = [sun](Run<RayConstants>& a_run) { a_run.Dispatch({ .Direction = sun->direction }, groups); } });
```

**A change that waits for the GPU's work.** A frame's work can be dropped after `prepare` ran, for example when a load starts. What must not be lost
with it goes in `a_run.AfterSubmit(fn)`, which runs once the work was submitted: marking a bake as done, or taking a queued upload off its list. A
`Frame::OneShot` and a `Frame::KeyedBake` do this for you.

## 6. Game data for a pass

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

4. Read it in `prepare`. It is null before the first capture.

    ```cpp
    .prepare = [](Run<Constants>& a_run) {
    	const Block* block = Snapshot::CurrentBlock<Block>();
    	a_run.Dispatch({ .Cloudiness = block ? block->cloudiness : 0.0f }, Util::RenderDispatchCount());
    }
    ```

A render can repeat a snapshot or skip one. An animation that follows game time uses `GameStep()`, not a count of renders
([render-thread.md](./render-thread.md), "The rules that keep it correct"). `src/Features/AtmosphericOptics.cpp` is a complete example.

## 7. Resources

### Your own

`Frame::DeclareTexture2D` and `Frame::DeclareBuffer` (`src/RenderGraph/Frame/Declare.h`) make a slot whose size follows a variable, such as the render
size. A new size is a new version, made off the render thread, and needs no build. Passes declare the slot (`Versioned()`, or `BufferVersions()` for a
buffer). A resource of fixed size can be a plain `Texture2D`, `Texture3D` or `StructuredBuffer` (`src/RenderGraph/GraphResources.h`), of which passes
declare `Graph()`. In a builder's pass, name either kind with `Bind::Srv(*texture)`, `Bind::Uav(*texture)` or `TextureOf(*texture)`, and `Finish`
registers it. Otherwise call its `Register(graph)` in `registerResources`. Each states its lifetime:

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
- **Bindings.** A shader lists its resources with `Common/OrgResources.hlsli`, which turns the list into handles in the push block. `constantWords` in the
  program's description is the size of that block: one word for each entry, but two for a `LATCH` and three for `SHARED`. The builder compares it with the
  bindings. Samplers come from `ShaderBindings::Sampler(preset)`, or from `CreateSampler` for another description, and are bound as
  `Bind::Handle(sampler.Index())`. Both share one sampler per description.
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

- **Passes that build on each other:** `src/Features/VolumetricShadows/VolumetricShadowsPasses.cpp` shrinks and blurs a shadow map, mip by mip, with
  fixed group counts and no `prepare`.
- **A copy on demand and a custom pass:** `src/Features/CloudShadows/CloudShadowsPasses.cpp`.
- **A fullscreen pass in the post chain:** `src/Features/PostProcessing/Passes/Vignette.cpp`, a whole effect in one function. The chain has a builder of
  its own (`src/Features/PostProcessing/PostEffect.h`).
- **Compute passes with a commit of their own (section 15):** `src/Features/LightLimitFix/LightCulling.cpp`. `build-clusters` writes the cluster buffers and
  `cull-lights` reads them; the graph places the barrier between them. The buffers follow the render size (`DeclareClusterBuffer`), matrices are in
  the latch, group counts are in the gate, and the results are published for DCLF.
- **A result from the last frame:** `src/Features/PostProcessing/Passes/HistogramAutoExposure.cpp`. The adaptation is a `History` buffer. Its first
  fill and its restart are `Frame::OneShot`s that open a reset dispatch. A readback shows the histogram in the menu.

## 14. Checklist for a new pass

- [ ] Every resource the pass touches is declared with the right access, and named.
- [ ] Per-frame values come from `prepare`, which reads adopted settings and snapshots, not the engine.
- [ ] A `Custom`'s `record` reads only its arguments and captures that never change.
- [ ] A change that must not be lost with a dropped frame is in `AfterSubmit` or a `OneShot`.
- [ ] The client id is in the recipe table's step for its anchor.
- [ ] Settings are clamped when loaded.
- [ ] Transient resources are written before they are read; anything read next frame is `History`.
- [ ] No barrier orders this pass against another.
- [ ] A shuffled run (`CS_ORG_SHUFFLE_PASSES`) and a run with `CS_ORG_NATIVE_VALIDATION=1` are clean.
- [ ] A pass class (section 15): `Revision` covers everything `Record` depends on beyond its bindings and run, and a late pass sets `kRecordOnWorker`.

## 15. Advanced

### Keys

A client whose passes, programs or sizes baked into passes change takes a key: `Frame::DeclareClient(id, dependencies, key, make)`. The dependencies are
what the key function reads (`Frame::DependsOn(Frame::Vars::DisplaySize(), setting, ...)`). `Frame::DeclareKeyedClient` gives the frame the key its
registration was made from.

- Return `std::nullopt` for no client. An equal key does nothing; a new one registers the client again and builds its graphs.
- Never put a per-frame value in it.
- Building takes some frames, off the render thread, and the old graphs draw until then. That is fine for a setting in the menu. What changes with the
  game's state is decided in `prepare`, or with a gate.

### Latches, run gates and a commit of your own

`prepare` is made of these. Use them directly when one block of constants feeds many passes, when a decision covers many passes at once, or when a
client's work is not one run per frame (`repeats`, `maxInstances`), which `Finish` refuses.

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

Take the run inside the commit (`RenderGraph::RunGate::Current()`)
and never keep it to write later. `ORG_LATCH_OWNER_CHECK=1` reports a write from the wrong thread.
- **A closed gate** gives zero groups or vertices, so the kept recording stays valid and does nothing (`src/RenderGraph/RunGate.h`).

In a builder, pass the client's latch and gate to its constructor. Bindings name the latch with `Bind::Latch(offset)` or `Bind::Constants(offset)`, and
passes name their gate entry:

```cpp
Builder builder(FrameAnchors::Anchor::PostComposite, "cs.new-feature", 0, latch, gate);
builder.Add(Dispatch{ .name = "saturation",
	.program = program.Get(),
	.bindings = { Bind::Uav(main), Bind::Latch(0) },
	.gate = 0 });
a_client.id = "cs.new-feature";
a_client.passes = builder.TakeOrFatal("New Feature");
a_client.commit = [latch, gate](const FrameAnchors::Point&) {
	latch->WriteValue(RenderGraph::RunGate::Current(), 0, SaturationConstants{ ... });
	gate->OpenDispatch(0, groups.x, groups.y, 1);
};
```

The client then sets `id`, `passes`, `commit`, `registerResources` and `sharedConstants` (`builder.ReadsSharedConstants()`) itself. A pass without a gate
runs whenever its stage does, also while its client is inactive.

**Mixing.** One client may have passes of both kinds, one kind per pass. End with `Finish`, which runs the client's own commit before the first
`prepare`. A pass with a `prepare` may also read the client's latch at an offset, for a block that many passes share.

### Recording: ahead, at execution, on workers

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

### A pass class

Write one when a `Custom` does not fit, for example because it must be recorded ahead of the frame. It derives from `org::TypedRenderGraphPass<Derived, FrameData, Bindings>`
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
- `RecordAtExecution()`: record after the run's commit ("Recording", above).
- `KeepOrder()`: the pass does something its declarations do not show.
- `InternalTransition(r, org::ResourceState{...})`: the pass itself leaves `r` in another state.
