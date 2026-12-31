# Making a new feature

This folder is a small feature that works: it scales the saturation of the world with one compute pass on the render graph. Copy it, make sure
it runs, then change it into yours. CI compiles it with the plugin (`CS_BUILD_TEMPLATE`), so it matches today's interfaces.

If you have a feature written for D3D11, read [porting-features.md](../development/porting-features.md) as well.

Read [engine-rules.md](../development/engine-rules.md) first. [org-passes.md](../development/org-passes.md) explains every graph type used here.

Many ports in the tree write latches, run gates and a commit by hand ([org-passes.md](../development/org-passes.md), "Advanced"). Copy the template,
not a port. Real ports in the template's form are Volumetric Shadows (`src/Features/VolumetricShadows/`) and Cloud Shadows
(`src/Features/CloudShadows/`).

## What is in it

| File                                                         | What it does                                                                        |
| ------------------------------------------------------------ | ----------------------------------------------------------------------------------- |
| `NewFeature.h`, `NewFeature.cpp`                             | Settings, menu, lifecycle. No GPU code                                              |
| `NewFeature/NewFeaturePasses.h`, `.cpp`                      | The port: the program, and the client that puts the pass in the frame               |
| `New Feature/Shaders/NewFeature/SaturationCS.hlsl`           | The shader, written once for every backend                                          |
| `New Feature/Shaders/NewFeature/SaturationConstants.hlsli`   | The values the shader gets each frame. The shader and the port both include it      |
| `New Feature/Shaders/Features/NewFeature.ini`                | The version and release stage. The file name must be the feature's `GetShortName()` |

Don't create D3D11 resources or call the D3D11 context. There is no D3D11 device: the context drops every draw and dispatch.

## 1. Copy and rename

- `NewFeature.h`, `NewFeature.cpp` and `NewFeature/` go to `src/Features/`.
- `New Feature/` goes to `features/`. This folder carries the display name, because the feature's package is named after it.
- Rename the files and folders, then replace these names in them:

| Template         | Yours, for example | Used for                                   |
| ---------------- | ------------------ | ------------------------------------------ |
| `NewFeature`     | `FilmGrain`        | Classes, shader folder, short name, `.ini` |
| `New Feature`    | `Film Grain`       | Display name, feature folder               |
| `newFeature`     | `filmGrain`        | The instance in `globals::features`        |
| `new_feature`    | `film_grain`       | Translation keys                           |
| `cs.new-feature` | `cs.film-grain`    | The client's id                            |

## 2. Register it

1. `src/Globals.h`: `struct NewFeature;` with the other forward declarations, and `extern NewFeature newFeature;` in `globals::features`.
2. `src/Globals.cpp`: include the header, and add `NewFeature newFeature{};` in `globals::features`.
3. `src/Feature.cpp`: include the header, and add `globals::features::newFeature` to the list in `GetFeatureList()`.
4. `src/RenderGraph/Frame/RecipeTable.h`: add `"cs.new-feature"` to the `clients` of the step it runs in. The template uses the `PostComposite` step.
   Without this the game stops at startup and names the client.

A step holds at most `kMaxNames` clients. The compiler reports it when a step is full; raise the constant then.

## 3. Build and run it

1. `./BuildDevFast.bat`
2. `python tools/validate-shaders.py "features/New Feature/Shaders/NewFeature/SaturationCS.hlsl"`
3. Install the build and start the game on Vulkan, the default ([debugging.md](../development/debugging.md) says how to choose a mode).

Set Saturation to 0 and the world turns grey. Now you have a working starting point.

## 4. How the pass works

`MakeClient` in `NewFeaturePasses.cpp` describes the pass with four things:

- **`program`**: the shader, queued in `Setup`. Its `constantWords` is the size of the shader's resource list: one for each entry, but two for `LATCH`
  and three for `SHARED`.
- **`bindings`**: a resource for each entry of the shader's list, in the list's order. `Bind::Srv` is read and `Bind::Uav` is written. The render graph
  orders the passes from this, so an entry that is wrong here is wrong on screen.
- **`prepare`**: a function called every frame the feature is active. It gives the shader its constants and the number of thread groups. Call nothing in
  it, and the pass does nothing on that frame.
- **`active`** on the client: whether the feature has work at all.

`MakeClient` itself doesn't run every frame. Read settings and game data in `prepare`.

## 5. Add a second pass

Say you want to darken the picture after the saturation. The steps are the same for any pass:

1. **Write the constants**, `Shaders/NewFeature/DarkenConstants.hlsli`:

    ```hlsl
    // Included by DarkenCS.hlsl and NewFeaturePasses.cpp.
    struct DarkenConstants
    {
    	float3 Tint;
    	float Amount;
    };
    ```

    No field may cross a 16-byte row (four floats). The C++ build stops with a message if one does.

2. **Write the shader**, `Shaders/NewFeature/DarkenCS.hlsl`:

    ```hlsl
    #include "Common/OrgResources.hlsli"
    #include "NewFeature/DarkenConstants.hlsli"

    #define DARKEN_RESOURCES(X)                   \
    	X(UAV, RWTexture2D<float4>, MainColor, 0) \
    	X(CBUFFER, DarkenConstants, Constants, 0)
    ORG_PUSH_BLOCK(DARKEN_RESOURCES(ORG_HANDLE))
    DARKEN_RESOURCES(ORG_RESOURCE)

    [numthreads(8, 8, 1)] void main(uint3 dispatchID : SV_DispatchThreadID) {
    	MainColor[dispatchID.xy].rgb *= ORG_CB(Constants).Tint * (1.0 - ORG_CB(Constants).Amount);
    }
    ```

3. **Include the constants** in `NewFeaturePasses.cpp`, below the other include in the unnamed namespace:

    ```cpp
    #include "NewFeature/DarkenConstants.hlsli"
    ```

4. **Queue the program.** Add `RenderGraph::Programs::Fixed<ComputeProgram> darken;` to `Impl`, and in `Setup`, before the client is declared:

    ```cpp
    state->darken = RenderGraph::Programs::Queue("NewFeature",
    	ComputeProgram::Desc{ .source = "NewFeature/DarkenCS.hlsl", .constantWords = 2 });
    ```

5. **Add the pass** in `MakeClient`, after the first `builder.Add` and before `builder.Finish`:

    ```cpp
    builder.Add(Dispatch{ .name = "darken",
    	.program = darken.Get(),
    	.bindings = { Bind::Uav(main), Bind::Constants<DarkenConstants>() },
    	.prepare = [](Run<DarkenConstants>& a_run) {
    		a_run.Dispatch({ .Tint = { 1.0f, 0.9f, 0.8f }, .Amount = 0.5f }, Util::RenderDispatchCount());
    	} });
    ```

That is all. Both passes write `MainColor`, so the graph runs them in the order you added them and places the barrier between them. To give the first
pass's result to the second in a texture of its own, see org-passes.md, "Resources".

## 6. Make it yours

| You want to                                          | Do this                                                                                                                                                         |
| ---------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Run at another point of the frame                    | Pick another anchor (`enum class Anchor` in `src/RenderGraph/FrameAnchors.h` lists them, each with where it runs). Change it in the `Builder` and in the recipe |
| Read depth, normals or albedo                        | `Bind::Srv(FrameAnchors::EngineTexture(...))`. `src/Features/SubsurfaceScattering/SubsurfaceScatteringPasses.cpp` reads several                                 |
| Keep a texture of your own                           | `Frame::DeclareTexture2D`, and bind it with `Bind::Uav(*texture)` (org-passes.md, "Resources")                                                                 |
| Use CS's camera and shared data                      | Add `SHARED` first in the shader's list and `Bind::Shared()` first in `bindings`, three words. `src/Features/IBL/IBLPasses.cpp` does                             |
| Use game data (weather, player, time)                | Capture it in a snapshot block (org-passes.md, "Game data for a pass"). Never read engine memory in `prepare`                                                   |
| Pick shaders or passes by a setting                  | Give the client a key (org-passes.md, "Keys"). Never put a per-frame value there                                                                                |
| Turn passes on and off with the weather or the place | An `if` in `prepare`, not the key (org-passes.md, "Conditions")                                                                                                 |
| Change a value every frame                           | Add it to the constants struct, and give it in `prepare`                                                                                                        |
| Draw with a pixel shader, copy, clear                | `Draw`, `Copy`, `Clear`, or `Custom` for anything else (org-passes.md, "Writing a pass")                                                                        |
| Draw scene objects                                   | A view set ([view-sets.md](../development/view-sets.md))                                                                                                        |
| Explain it in a bug report                           | Keep `DescribeState` up to date (below)                                                                                                                         |

### Its part of a diagnostic capture

A player's capture zip already has the settings, the log and every frame's passes. `DescribeState` adds what those can't show: the state on
the CPU that explains what the feature decided. Good entries are why it is off, the mode it chose and what it fell back from, whether its history
was reset, and the inputs of its constants. Leave out settings, textures and long lists.

`RegisterSnapshot` runs it at the start and the end of the capture's window, on the thread you name: `Thread::Render` for what the port and the
menu use, `Thread::Game` for engine data and what a game hook writes. It returns text. Don't keep an engine pointer in it, and don't wait.

## Rules the template already follows

- **Settings are `CS::Setting<T>` and bound in the constructor.** `prepare` reads them with `.Adopted()`, which is the drawn frame's value.
- **Settings are clamped when they load.** A broken settings file must not crash the game.
- **All text goes through `T(...)`.** Then run `python tools/extract-i18n.py --write` and `python tools/sort-i18n.py --write --prune-extra`.
- **A setup failure is fatal.** `BeginSetup`, `Queue` and `Finish` stop the game with the port's name, so nothing checks them again.
- **Switched off costs nothing.** `active` returns false and the pass does no work.
- **New features start as `Alpha = True`, `Version = 0-1-0`.** The next stage is `Beta = True` with `0-2-0`. A change to the settings' structure needs a version bump.

## Before you open a pull request

- [ ] It builds, and the shader builds for every backend.
- [ ] It works on Vulkan and on D3D12 (the menu's graphics API setting, or `CS_ORG_NATIVE_BACKEND=d3d12`).
- [ ] It works after a resolution or upscaler change, a loading screen and a cell change.
- [ ] Turning it off in the menu removes its effect. Settings save and load.
- [ ] A GPU-heavy feature can be switched off by the user.
- [ ] A diagnostic capture (Settings, Diagnostic Capture) holds the feature's file, and it says why the feature is off when it is.
- [ ] The checks in engine-rules.md, "Before you hand over a change", show nothing new.
