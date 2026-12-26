# Porting a feature from D3D11

For developers with a working Community Shaders feature written for D3D11. It says what changes for your code, in what order to work, and which
mistakes are easy to make. For a feature that does not exist yet, start from [the feature template](../new-feature-template/NewFeatureReadme.md).

Read [engine-rules.md](./engine-rules.md) first. Keep [org-passes.md](./org-passes.md) open for passes and resources, and
[shader-workflow.md](./shader-workflow.md#dual-target-shaders-vulkan-and-d3d12) for shaders.

## What changes for your code

There is no D3D11 device. A render graph draws the frame on Vulkan or D3D12, on a render thread, while the game thread already runs the next update.

Your D3D11 code still compiles. `globals::d3d::device` and `context` are handles that answer many calls. That is the first trap: **the context keeps
your binds and drops your draws and dispatches.** Nothing crashes. Your effect is just missing.

| In your D3D11 feature                                       | Here                                                                      |
| ----------------------------------------------------------- | ------------------------------------------------------------------------- |
| `context->Dispatch` or `Draw` in `Prepass()` or a hook      | A render graph pass, recorded once and replayed                           |
| A constant buffer updated each frame                        | A latch, written by the client's `commit`                                 |
| `if (enabled) Dispatch(...)`                                | A run gate, or the client's `active`                                      |
| `new Texture2D(...)`, made again after a resize             | `Frame::DeclareTexture2D` with `RenderSized` or `DisplaySized`            |
| Two history textures that swap                              | A `History` texture                                                       |
| `register(t#)` in a shader                                  | A resource list (`Common/OrgResources.hlsli`)                             |
| A texture bound at `t##` for `Lighting.hlsl`                | A published graph texture, registered with the scene renderer             |
| A hook on `SetupGeometry` or `SetupMaterial`                | A value in the object's record. The hook does not run for scene objects   |
| Reading `RE::Sky`, the player or the calendar while drawing | A snapshot block, captured on the game thread                             |
| `Util::CompileShader`                                       | `RenderGraph::Programs::Queue`                                            |
| `Map` and wait for a result                                 | `org::RunReadback`, which arrives some frames later                       |
| A mutex or a thread of your own                             | One owner that publishes whole values                                     |
| "Skip it if setup fails"                                    | A setup failure stops the game. Switched off by the user is not a failure |

## What kind of port it is

List every place where your feature touches the GPU, the game or a shared shader. Most features are a mix, and each part is ported on its own.

| Your feature                             | The port is                                               | Copy (under `src/Features/`)                                               |
| ---------------------------------------- | --------------------------------------------------------- | -------------------------------------------------------------------------- |
| Runs compute or fullscreen passes        | A port class with one client                              | `IBL/IBLPasses.cpp`, `SubsurfaceScattering/SubsurfaceScatteringPasses.cpp` |
| Is a post-processing effect              | A stage in Post Processing's chain                        | `PostProcessing/Passes/Vignette.cpp`                                       |
| Keeps a history or reads results back    | The same, with `History` resources                        | `PostProcessing/Passes/HistogramAutoExposure.cpp`                          |
| Makes a texture that scene shaders read  | The above, plus an integration for the scene renderer     | `DrawcallLimitFix/Integrations/IBL/`, `.../TerrainShadows/`                |
| Changes how an object or material shades | Shader edits, plus an integration that supplies the value | `.../ExtendedTranslucency/`, `.../LinearLighting/`                         |
| Changes the engine's rain, water or sky  | A change to the family that replaces those draws          | `DrawcallLimitFix/Features/Precipitation/`, `Water/`, `Sky/`               |
| Draws scene objects from its own camera  | A view set                                                | [view-sets.md](./view-sets.md)                                             |

The scene renderer is Drawcall Limit Fix. It draws the world itself, so the engine does not draw the trees, walls and actors your hooks used to see.
Ask about each hook: **does the function I hook still run?** A hook on game logic does, on the game thread. The engine's own rendering
(`Main::RenderWorld`, `Main::RenderPlayerView`, `Main::RenderWaterEffects`) is not called.

## The order of work

### 1. Take pictures of the original

This build has no D3D11 mode, so your reference is the build your feature was written for: an older Community Shaders release or your old branch. Run
it, take pictures where the feature matters, with the same save, weather and time, and keep them. Every later question ("is it too dark?") is answered
by comparing.

### 2. Port the shaders

Replace the `register(...)` declarations with one resource list; the body stays. Then check that it builds for every backend:

```bash
python tools/check-dual-target-shaders.py "features/My Feature/Shaders/MyFeature/MyCS.hlsl"
```

- **The push block holds 32 words**, one per resource. Per-frame values go in a latch.
- **A latch struct has the same layout in C++ and HLSL.** No member may cross a 16-byte row. Put a `static_assert` on its size.
- **Headers bring resources.** Each one a header declares must be in your list, as `EXTERN` or `UNREAD`.
- **Write every texel you declare as written.** Textures share memory, so an unwritten texel shows another texture's contents. On D3D11 it kept its
  old value, and your shader may rely on that without anyone knowing.
- [shader-rules.md](./shader-rules.md) lists forms that some GPUs miscompile.

### 3. Write the port class

Put the GPU work in `src/Features/MyFeature/MyFeaturePasses.cpp`, shaped like the template's. For each dispatch or draw, decide:

1. **Where it runs.** `Prepass()` becomes the `Prepass` anchor, `EarlyPrepass()` becomes `EarlyPrepass`, and so on. Add the client to that step in
   `src/RenderGraph/Frame/RecipeTable.h`.
2. **What it reads and writes.** Declare all of it.
3. **What each value depends on.** Every frame: the latch. On or off with the weather or the place: a run gate. A setting that picks other shaders or
   passes: the client's key. The resolution: a declared texture.

A per-frame value in the key rebuilds the graph every frame. Look for `built` in `CommunityShaders.log` if frame times jump.

`SetupResources` then only calls `MyFeaturePasses::Get().Setup()`. `Prepass()` and the other callbacks still run just before their anchor, but most ports
don't need them.

**Delete the D3D11 code**: textures, buffers, samplers, states and views, draws and dispatches with their binds, `Util::CompileShader` calls, and
hooks that only served them.

### 4. Move the engine reads

The game thread changes the sky, the player and the weather while your pass is prepared. Copy what you need in a snapshot capture and read the block
in `commit` ([the four steps](./org-passes.md#game-data-for-a-pass)). Writing to the engine goes through `GameThread::Write`, also from your menu
code, because the menu runs on the render thread.

The render thread can draw one game update several times, or skip one. So look at everything that moves with time:

| The value                                        | Step it with                                                                                |
| ------------------------------------------------ | ------------------------------------------------------------------------------------------- |
| World state in game time (wetness, collision)    | `Snapshot::GameStep()`, or `StepOnce` when the step may miss a frame                        |
| Visible motion in game time (wind, clouds)       | `Snapshot::PresentationClock::StepGameTime`                                                 |
| Only visual (lens adaptation, glare)             | `Snapshot::VisualDelta()`                                                                   |
| "Previous frame" for a history or motion vectors | What the last _render_ used, kept by the port                                               |
| Blends with its own last result                  | `Frame::TemporalHistory`: valid only without a gap, a cut, a teleport, a load or a new size |
| Depends on the camera                            | `FrameCamera::View()`, the camera that is drawn                                             |

### 5. Reach the scene shaders

Skip this if nothing in `Lighting.hlsl`, `Effect.hlsl`, `Water.hlsl`, `RunGrass.hlsl` or `Particle.hlsl` uses your feature.

**These shaders have several builds**: one for the scene (`DCLF_BINDLESS`) and one for models in menus (`CS_ORG_BINDLESS` alone), where the world's
features are off. Check your code in each. An edit recompiles everything that includes the file, which can take minutes, so collect such edits.

**A texture for every pixel** is a frame texture:

1. The port publishes it at setup under a fixed id (`PublishedResources::Publish`). It must be `History` or `Persistent`. A texture from a file uses
   `RenderGraph::PublishFileTexture`.
2. An integration in `src/Features/DrawcallLimitFix/Integrations/MyFeature/` calls `RegisterFrameTexture` with the register and that id, and joins
   `IntegrationList.cpp`.
3. The register goes in `src/Features/DrawcallLimitFix/Features/Manifest.cpp`, which fails the build when two features claim the same one.

A register the scene's shaders read and nobody registered stops the game.

**Settings** in `FeatureData` reach every build without extra work.

**A value for each object or material** needs a registration (`src/SceneRenderer/Api/Feature.h`) that matches where it comes from:

| The value comes from                          | Use                                                                           |
| --------------------------------------------- | ----------------------------------------------------------------------------- |
| The material                                  | `RegisterMaterialContributor`                                                 |
| The mesh's extra data                         | `DeclareGeometryExtra`, read in the join rules with `LightingJoinView::Extra` |
| A flag that picks a shader branch             | `RegisterLightingKeyBits`; the key has few spare bits                         |
| Something that changes per object during play | `RegisterShadingField`                                                        |

It must be known when the object joins the scene. If something sets it later, report the write
([engine-mirror.md](./engine-mirror.md#adding-a-value)), or the scene renderer keeps the old value.

### 6. Test it

Look at a place that shows your feature, in each mode ([how to choose one](./debugging.md#the-modes-and-what-a-difference-means)):

1. **Vulkan.** Does it look like your pictures?
2. **Vulkan in lockstep** (one thread). Wrong here too: the port. Right only here: threads, snapshots or a hook that no longer runs.
3. **D3D12.** Wrong only here: a barrier, a descriptor or the shader's DXIL build.
4. **`CS_ORG_NATIVE_VALIDATION=1`**, then **`CS_ORG_SHUFFLE_PASSES=<seed>`**. They find accesses you forgot to declare.
5. **What players change:** resolution, upscaler, each setting during play, a cell change, a load, a menu that pauses.

Look at consecutive frames of anything that moves. A flicker often lasts one frame, and a single picture misses it.

**A port can land in parts.** A part that is missing must be off, never half working: no resource, no shader define, no hook, and a line in the menu
that says so. Keep loading its settings, so a user's preset survives.

## What goes wrong

| What you see                                               | Usual cause                                                                                                                 |
| ---------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------- |
| Nothing is drawn, and there is no error                    | A D3D11 draw is left, or the work sat in a hook that no longer runs. Look for tripwire lines in the log that name your code |
| A lookup table or first fill stays empty                   | It ran before its source was ready, or in a run that was never submitted. Open its gate while a `Frame::OneShot` is due     |
| Wrong only when the frame rate is above the update rate    | A repeated snapshot counted as a new frame                                                                                  |
| The effect resets again and again during a weather change  | The history restarts on each change of a parameter. Restart it only on a real break                                         |
| A hitch when the weather or the place changes              | That state is in the client's key. Use a gate                                                                               |
| It trails the camera when you turn                         | It uses the captured camera, not the drawn one                                                                              |
| A layer covers the whole screen, or highlights clip in HDR | The texture took the scene's format: one without alpha, or with 8 bits. Use the format your D3D11 texture had               |
| Noise at the edges or in the first frame                   | Texels never written, or a transient read before its first write                                                            |
| Right in the world, wrong in the inventory or on the map   | The menu build of the shader was not changed                                                                                |
| Objects flicker or vanish at their edges                   | The depth build and the colour build compute different positions                                                            |
| The game stops at startup and names your client            | It is not in the recipe table                                                                                               |
| The game stops and names `OrgHandle_...`                   | A header's resource is missing from the shader's list                                                                       |
| Neighbouring features break after you grew a shared struct | Others copy that struct whole into their latches. Search for its name and size                                              |

## Before you open a pull request

The checklists in [the feature template](../new-feature-template/NewFeatureReadme.md#before-you-open-a-pull-request) and
[org-passes.md](./org-passes.md#14-checklist-for-a-new-pass) apply. For a port, also:

- [ ] It matches the reference pictures on Vulkan and D3D12, or you can explain each difference.
- [ ] No D3D11 draw, dispatch or resource is left, and no tripwire line in the log names your code.
- [ ] Nothing on the render thread waits or reads engine memory.
- [ ] The picture is the same when the frame rate is far above or far below the update rate.
- [ ] Settings and presets from the D3D11 version still load.
- [ ] The pull request says what is not ported.
