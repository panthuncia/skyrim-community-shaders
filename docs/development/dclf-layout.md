# DCLF code layout

This page says where Drawcall Limit Fix's code lies, which contracts its features build on, and which rules
it follows. How DCLF works is in [dclf-architecture.md](./dclf-architecture.md). Switches and checks are in
[dclf-validation.md](./dclf-validation.md).

`SceneRenderer` is the renderer's core. DCLF is the name for what is built on it: the kinds of objects, the views, and the feature in the menu.
The feature keeps its old name because settings, switches and the log use it.

## The target

There are two trees. `src/SceneRenderer/` is the core: the scene, its tables, the passes every view shares. It knows no feature.
`src/Features/DrawcallLimitFix/` holds everything that names a kind of object, a view or another CS feature.

```
src/SceneRenderer/
  Api/            the contracts features build on. They include no other part of the renderer
  Extensions/     the core's side of the contracts: the registries, and typed access to the core's types
  Runtime/        kept state, the scene's graph
  EngineAccess/   everything that touches the engine's memory layout
    Capture/        the hooks on the engine's writers, and what they record
    Family/         support for the engine's own draw families
  Settings/       switches, the pipeline setting and the cull mode
  Scene/          the scene, without the GPU
    Coordinator/    tracked entries, slots, the scene pass, the DCLF set
    FrameView/      the render thread's view of the scene
    Model/          records, tables, the publication, the mirror, eligibility
  Handoff/        which scene entries DCLF has whole; the list of shadow views
  LatePoses/      nodes that a plugin hides between the shadow maps and the main view
  Observe/        hook points for diagnostics
  Shading/        the material port, constants, descriptors
  Gpu/            FrameValues, pooled buffers, textures
    Pipelines/      shader programs and pipelines
    PlacementRows/  the placement rows, billboards among them
  Render/         the frame: IndirectDraws, the frame driver
    Snapshot/       the snapshot builder        Payload/    the tables a frame draws from
    Revision/       shapes and recordings       Epochs/     commits and submissions
    Passes/         the core's passes           Resources/  buffers and GPU layouts
    Main/ Shadow/ Views/ DrawFamilies/          one folder per kind of draw
    Direct/         the CPU-driven pipeline     Readback/   what comes back from the GPU

src/Features/DrawcallLimitFix/
  Features/       one folder per object class, view or stage. FeatureList.cpp names them all
  Integrations/   one folder per CS feature whose data DCLF's draws read. IntegrationList.cpp names them all
  Schedule/       Frame.cpp: every epoch of the frame and its passes, in order
  Native/         the depth pass and the world pass that replace the engine's
  Diagnostics/    checks, reports, captures

src/Features/DrawcallLimitFix.h, .cpp    the shell: the CS feature class, its hooks and its menu
```

DCLF's shaders are in `features/Drawcall Limit Fix/Shaders/` (a feature's own passes) and `package/Shaders/SceneRenderer/` (the core's).

Where to put new code:

- It handles one kind of object, or one view: a folder in `Features/`.
- It gives DCLF's draws a value or texture of another CS feature: `Integrations/`.
- Two features need it, and it names neither: `SceneRenderer/`, behind a contract in `Api/`.

## The extension points

A feature is an `Api::Feature` (`SceneRenderer/Api/Feature.h`): a name and an install function. The shell calls `Extensions::InstallFeatures` once, before DCLF's
threads start. Features install in the list's order, then the integrations. The install function registers the feature's parts through `Api::InstallContext`.
After that the registries are read-only.

An invalid registration stops the game at install with a message: an unknown pass key, two features on one register, a second producer where only one is allowed.
`Features/Manifest.cpp` checks at compile time that the C++ constants that features, Core and the shaders share fit together. It reads no shader:
`tools/check-shader-constants.py` compares the scalar constants that carry a `Mirrors` comment with the C++ ones, and refuses a shader constant with a C++
constant's `k` name and no comment. It doesn't read struct layouts, vectors or arrays: a `Must match` comment there is for the reader.
The culling's structs and constants have one declaration, `package/Shaders/SceneRenderer/BuildDrawsLayout.hlsli`, which `GpuLayouts.h` includes too.
Grass's are in its `GrassLayout.hlsli`, which `GrassLayout.h` includes.

The headers in `Api/` include no other part of the renderer. Engine types appear only in callbacks' arguments, declared and not included. The core defines the contexts that callbacks get in companion headers under `SceneRenderer/Extensions/`. Each
contract's header documents its thread and lifetime.

**Loops over every object never call a feature.** They read what it registered as data. A coordinator component's hooks are called per change, never per object per frame.

| Header in `Api/`                                                   | What a feature can add                                                                                                         |
| ------------------------------------------------------------------ | ------------------------------------------------------------------------------------------------------------------------------ |
| `ObjectContributors.h`                                             | the objects DCLF takes: techniques, geometry types, category roots, entry classes, and material ports for other shaders        |
| `Materials.h`, `MaterialWrites.h`                                  | a CS feature's part of `SetupMaterial`, and notes that a material was written in place                                         |
| `EngineEvents.h`                                                   | event channels for its engine hooks, reports of moves, observers of the owned fade roots                                       |
| `CoordinatorComponents.h`, `TableFamilies.h`                       | state on the scene lane that follows the members, and columns of its own in the tables                                         |
| `EntryRanges.h`                                                    | parts of an index list that an entry draws, such as LOD segments                                                               |
| `LightRecords.h`                                                   | nothing: it gives a CS feature the published values of the scene's lights                                                      |
| `RayScene.h`                                                       | nothing: it gives a pass outside DCLF the ray scene ([ray-scene.md](./ray-scene.md))                                           |
| `Epochs.h`                                                         | the frame's epochs and the engine points they are submitted at, which passes and views name                                    |
| `ClassifyInputs.h`                                                 | a fact about the world that classification reads                                                                               |
| `FrameValues.h`                                                    | rows sampled in every frame, palette rows                                                                                      |
| `ShadingFields.h`                                                  | per-object values that belong to an owner                                                                                      |
| `FrameBindings.h`                                                  | what every draw reads at a fixed register: buffers, textures, data from the CPU                                                |
| `Commits.h`                                                        | its part of a commit's frame data                                                                                              |
| `SceneResources.h`, `Payload.h`                                    | GPU buffers held with the scene's tables, and data built with each payload                                                     |
| `Passes.h`                                                         | a render graph pass, placed by the schedule                                                                                    |
| `DrawFamilies.h`                                                   | an instanced draw family (tree LOD, grass), or the shader programs of a material port                                          |
| `MainRanges.h`, `DeferredRanges.h`                                 | an ordered range after the opaque draws (decals), or objects that a CS stage draws later (water)                               |
| `Views.h`, `ViewCommon.h`                                          | a view of the scene ([below](#the-view-contract))                                                                              |
| `ShadowViews.h`                                                    | shadow views ([below](#the-shadow-view-contract))                                                                              |
| `CullInputs.h`                                                     | the buffers of the main cull, such as the portal programs                                                                      |
| `Reports.h`                                                        | lines in the periodic report                                                                                                   |

What only one feature can answer is not registered. Core declares a function in `SceneRenderer/Api`, the feature defines it, and the linker
connects them. The function itself answers for a feature that is switched off or not installed.

- `RootStates.h`: the fade states (`Features/Fades`)
- `LightVolumes.h` (`Features/LocalLights`), `SunVolume.h` (`Features/Shadows/Sun`) and `DepthPyramid.h` (`Features/GpuOcclusion`)
- `VertexStreams.h`: the second vertex stream (`Features/Faces`)
- `AncestorValues.h`: a value of a node above the object (`Integrations/LightLimitFix`)
- `LatePoses.h` (`Integrations/ImprovedCamera`)
- parts of `ObjectContributors.h`: a tree's shading (`Features/TreeWind`), the roots of mesh particles (`Features/Particles`), and what
  Subsurface Scattering, Extended Translucency and TruePBR decide for a Lighting object
- parts of `MainRanges.h` (the near twin, `Integrations/TerrainBlending`) and `EngineEvents.h` (ordered child lists, `Features/Decals`)

A feature that needs an engine hook in place before DCLF's own hooks names it in `Api::Feature::earlyHooks`.

## The view contract

A view draws the one scene from another camera (`Api/Views.h`). The water reflection and the first person are views. [view-sets.md](./view-sets.md) explains how to add one
for a feature of your own.

- **Data.** `ViewContribution` names which objects take part, the pipelines, the faces, the target, the set phase and the view's bit. Each view has a bit of its own.
- **`covered`** is asked once a frame on the render thread: whether the view is drawn.
- **`ViewWork`** runs the feature's work at a `ViewPoint`, such as the frame start or the depth commit.
- **Resolved once.** `Extensions::ResolveViews` turns the registrations into tables at the end of the install. The scene pass and the builds read the tables.
- The feature starts work through `IndirectDraws`' view functions (`SetUpView`, `SubmitViewEpoch`, `ViewCovered`). It never includes the core's implementation.

## The shadow-view contract

All shadow views are drawn by one engine: one epoch, one payload, one set of buffers (`SceneRenderer/Render/Shadow/ShadowEngine.h`). It draws:

- **The shadow lights' views** (`Handoff/ShadowView.h`): the sun's cascades, spot and point lights and focus shadows. `Features/Shadows` makes them with their
  cameras and hands each to `IndirectDraws::CaptureShadowView`.
- **Occlusion maps** (`OcclusionMapContribution` in `Api/ShadowViews.h`): the sky map and the precipitation mask, with their camera, target and rule for what occludes.

For the colour pass, `Api::SampleSunCascades` gives the cascades it tests, and `Api::SampleLightVolumes` the local lights' volumes.

Casters are sorted by the engine's render mode and not by light, so a light has no phase or view bit of its own.

## The schedule

`Schedule/Frame.cpp` is the whole frame on one page. It lists:

- **Epochs** (`Api::EpochDef`): an id, a graph segment, the shape its passes draw, and its pass keys in order.
    - `sharesWith`: the epoch draws the shape of an earlier epoch. `forward` draws `main.colour`'s.
    - `hostedBy`: another epoch runs this one's passes. The reflection and first person's depth sit in `main.depth`, with keys such as `reflection/view.faces`.
    - `claims`: a frame draws the scene only when this epoch has a recording.

The order in which a frame runs the epochs is the recipe table's (`src/RenderGraph/Frame/RecipeTable.h`), with CS's own stages.

A pass is an `Api::PassDef`, registered with a key. Its key's prefix names the owner (`core.*`, `view.*`, `fades.*`). `make` returns the graph pass, or null when it
is not needed. The `diag.*` keys are places where diagnostics can add passes.

**To add a pass:** register the `PassDef`, and put its key in the epoch's list where it belongs. **To add an epoch:** add a `RenderGraphRuntime::Segment` with its place
in the recipe table, an epoch row, and a call that submits it at its point of the frame. A row that breaks the rules fails the build (`Valid` in `Frame.cpp`), and a key
that nobody registered fails the install with a message.

## The rules

1. **Includes point one way.** `tools/layer-rules.txt` names the layers, what each may include, and the includes that still break the rule with the reason
   they stay. `python tools/layer-check.py` checks it (pre-commit). `Api/` includes no other part of the renderer. `SceneRenderer/` includes no port. The rest of
   CS reaches DCLF through the shell and the renderer through `Api/`.
2. **A dependency installs first.** `FeatureList.cpp` lists a feature after the ones whose registrations it needs. A feature that includes many others is hard to
   move, so share through `Api/` or `SceneRenderer/` where you can.
3. **The top levels are closed.** Every file is in one of the folders above, but for `SceneRendererNames.h`.
4. **Passes reach the graph through the schedule.** Its executor adds the passes. `Schedule/` includes only `Api/` and the graph runtime's header. The schedule alone
   decides where a pass runs, so a feature names no `RenderGraphRuntime::Segment`.
5. **Features stay out of the core's implementation.** Include the self-contained headers you use, not `Render/Internal.h`, `Render/Impl.h`, `Render/Impl/` or
   `Render/Passes/PassesInternal.h`. `tools/layer-check.py` checks this one too (the `renderer-internals` layer).
6. **A port defines nothing in `SceneRenderer`.** Its own names go in `DCLF::Features::<Name>`. Some fade, shadow and main view passes still break this.

Only rules 1 and 5 have a check. Reviews look at the others.

The contract is one way: the core never includes a part of `Features/DrawcallLimitFix`. The parts are not plugins, and they change together with the core. They
include its self-contained headers: `Api/` to register, `Extensions/` to pass data, and `Render/` for the types a pass is recorded with.

## What the core knows of features

Some code names a feature's subject and still belongs to the core:

- **The cull shader.** `package/Shaders/SceneRenderer/BuildDrawsCS.hlsl` holds every feature's cull logic: portals, fades, light masks, cascades, decal order. It is
  one dispatch per view and phase. A cull pass per feature would walk the scene list again.
- **The slot enums** (`DrawFamily`, `ProgramFamily`, `OcclusionMap`): the core's vocabulary, which features fill. A new slot is a
  change of the core.
- **Refraction's pipeline**, which the pipeline lane builds beside the others.
- **Billboards' turn and skins as one mesh**: they are part of every row's sampling and of every skin's geometry slot.
