# post-race: CS state shared by the game and render threads

Lead `post-race`, branch `post/race` (base `org_integration` b3673b6fd, post-sun merged), stage `post-race`. RTX 5080, Dev-Fast.

Two one-frame corruptions in a row came from one kind of bug: CS-owned state written by one thread while the other reads it.
F2 (post-f2: the CPU fade stage copied `PortalViews::Encoded()` while the game thread's walk rewrote it) and the render with no
sunlight (post-sun: Physical Sky's `Reset` cleared Sky Sync's light colours while the game thread's Sky::Update read them). The
live-read detector does not see these: it covers engine reads only. Guest runs both halves on one thread, so they never show there.

This lead swept every feature for the rest of this kind and fixed the clear ones.

## 1. Which thread runs what (native, routed frames)

| Render thread | Game thread |
|---|---|
| `Feature::Reset` (State::Reset at the render frame end) | Main::Update: Sky::Update and its hooks (Sky Sync, Effects11's `OnSkyUpdateColors` and `SetDirectionalAmbientColors`, Procedural Aurora, Linear Lighting's ambient detour), weather, actors, PlayerCamera, cell attach and detach, UI events (MenuOpenClose handlers) |
| `EarlyPrepass`, `Prepass`, `PostPrepass`, `ReflectionsPrepass` (Deferred) | feature `Capture(Snapshot::Builder&)` |
| FrameAnchors and render-graph passes, the post chain, upscalers | `Snapshot::SideEffects` (AfterCapture: `State::WriteCsEngineState`, LODBlendRingFix, SunShadowMaskFix, Subsurface's character light; AfterRenderHalf) |
| Renderer::Begin's OnBegin (menus adopted, Upscaling's jitter), WaterEffects::Render, volumetric lighting | the game frame (`RenderThread::GameFrame`) and DCLF's game half: `PrepareFrame` with the shadow casters (`CalculateAndDrawShadowCasterLights`, so the engine's culling-process hooks and Interior Sun's `DirShadowLightCulling`), LLF's `CaptureLights` |
| ImGui (`DrawSettings`, debug sections, editors, settings edits), the Present hook | the input poll (Upscaling's present-mode preference, Reflex) |
| draw-time shader hooks (SetupGeometry, GetRenderPasses while recording) | |

When the render thread is parked (menus, loads, unrouted updates) the game thread runs both, in guest's order.

## 2. Findings

| # | State (writer / reader) | Writer | Reader | Effect | Fix |
|---|---|---|---|---|---|
| 1 | Effects11 common data: `CheckCommonData` (Effects11.cpp:1046) -> `EffectManager::UpdateCommonData` (EffectManager.cpp:769) clears and refills `commonData`, weather ids, timer, `pointLighting`, `enableEffect`; a static non-atomic `FrameChecker` keyed on the render frame count picks the caller | game (Sky::Update hooks: Hooks.cpp `Sky_UpdateColors`, `Sky_SetDirectionalAmbientColors`) when it calls first in a render frame | render (`GetCommonBufferData`, `WantsTonemapOwnership`, the FX chain) | one frame of zeroed ENB constants (weather 0, timer stepped twice); the game side also read `Snapshot::Current()` and `FrameCamera::Post()` off-thread, and Post could build the camera under the render thread | fixed (653af57cd): the game side returns before the update while the render thread renders and uses what the render side last made; `UpdateCommonData` checks it runs render-side |
| 2 | Effects11 `WeatherManager::locationWeatherMap` (WeatherManager.cpp:138) cleared and refilled | render (ImGui: the editor's Revert/Reload, a preset switch -> `ReloadAllWeatherSettings`) | game (`Effects11::Capture` -> `GetEffectiveWeatherID`) | crash: a lookup during the rehash; needs a `_locationweather.ini` and location weather on | fixed (21f5c6c32): built locally, published once as an atomic `shared_ptr` of an immutable map |
| 3 | Interior Sun's replacement job arrays, room list and cell (InteriorSun.cpp `ClearArrays`, `PopulateReplacementJobArrays`) | render (`EarlyPrepass` cleared them) | game (`DirShadowLightCulling`: the engine's directional shadow cull in PrepareFrame's shadow casters, when DCLF does not cull the sun whole) | crash or a broken cascade cull in a sunlit interior, in the first frames after a load (the whole-cull fallback) | fixed (7d94dd71d): the clear moves to the game side's `Capture`; the cull tests its own cell, not the render side's `isInteriorWithSun`; both array users check they run game-side |
| 4 | Physical Sky's storm replacement (`CloudStormManager` references, node names, textures, `active`; Storm.cpp) and `cbData.enabled` | render (`Reset` -> `UpdateCloudStorm` clears and rebuilds them on a worldspace or texture change) | game (`BSCullingProcess::AppendVirtual` and `BSEffectShaderProperty::GetRenderPasses` hooks via `IsReplacedSkyGeometry`, from the shadow casters' culls) | crash on a vector cleared under the cull; one frame of vanilla storm geometry; needs authored storm instances | fixed (f094575c4): an immutable `Replacement`, published at `Reset`'s end with the light colours (atomic `shared_ptr`; none without a sky) |
| 5 | Skylighting `queuedResetSkylighting`, Dynamic Cubemaps `resetCapture[2]` (plain bools) | game (LoadingMenu close events) | render (`BeginOcclusionFrame`, `NextCaptureConstants`: read, then clear) | a lost reset after a load: the old cell's probes or cubemap blended in for a few seconds | fixed (3e2056d17): atomics; cubemaps take theirs with `exchange`, Skylighting clears its flag when the reset starts |
| 6 | `SunShadowMaskFix::sunLightMask`: zeroed, then bits ORed in | game (SideEffects AfterCapture -> WriteCsEngineState) | cull workers (`GetRenderPasses`, read up to three times a geometry) | objects without sun shadow bits for a frame if a cull overlaps the update; native runs no main accumulator today, so latent | fixed (1d59ebd39): built locally, stored once into an atomic, read once per geometry |
| 7 | Linear Lighting `configuredLinearLighting`/`configuredACEScg`, Effects11 `presetActive` | render (the shader reload callback from `Reset`) | game (the `SetDirectionalAmbientColors` detour, Sky::Update) | one frame of wrong ambient conversion, only on the toggle | left: a bool that flips on a settings toggle |
| 8 | LLF light editor overrides (`LightEditor::ApplyOverrides`, from `ProcessLight` in `CaptureLights`) | render (ImGui edits the selected light) | game (CaptureLights) | a torn override for one frame while editing | left: editor only, cosmetic |
| 9 | Unified Water flowmap (`Flowmap::RegenerateAndLoadFlowmap`: Reset, then rebuilt in place) | render (the debug section's Regenerate button) | game (`TESWaterSystem_UpdateDisplacementMeshPosition`; thread inferred) | displacement flow UVs wrong while it regenerates | left: debug button only |
| 10 | LLF `localShadowCasters` and its lookup map | game (the rotation hooks in the shadow casters) | render (`UpdateLights`) | crash | left: those hooks install only when local shadows do not follow DCLF (CS_DCLF=0); native draws with DCLF |
| 11 | Upscaling's presentation requests (`PresentationRevision::Request` writes `asked*` outside its mutex) | game (input poll) | render | presenter bookkeeping; only on a vsync or cap change with revisions off | left: low risk |
| 12 | Terrain Helper's extended slot textures (raw SRVs staged, bound after the lock) | game (land load) | render (draw) | a released SRV on a reload in between; the texture manager usually keeps it alive | left: low risk |
| 13 | TruePBR's default land texture set (`Prepass` retry writes a form field) | render | game, loaders | none: one pointer store, normally done at DataLoaded | left |

Checked and safe (handed off by a snapshot block, a ticket, a lock or an atomic, or touched by one side only): Sky Sync (its own
state is game-side and reaches the render side through `SkySync::Block`; the light colours since post-sun), Physical Sky's lightning
(`ownsWeather` is atomic, the rest render-side), Procedural Aurora (atomic visibility), Procedural Sun, Wetness (block), Rain
Refraction, Cloud Shadows (block), Volumetric Lighting and Shadows, Water Effects, Unified Water's caches (atomic `shared_ptr`, mutex)
and LOD cull (game only), Water Reflection Cubemap Fix, Exponential Height Fog, View Atmosphere, IBL, Terrain Shadows (block), Terrain
Blending, Terrain Variation (mutex), Grass Collision (block, atomic publish), Grass Optimizations (off in native), Tree Wind (block),
LLF lights (`Scene::Prepared`), particle lights (mutex), LightAttach (lock), Landscape Seams Fix (shared mutex), LOD Blend Ring Fix
(game only), Upscaling's jitter (render only), Reflex and Streamline (atomics), Post Processing's cinematic camera (block), Subsurface
(adopted settings), Skin (mutex), TruePBR's material maps (mutex), SSGI (atomic), Texture Streaming (mutex), VRAM Budget (atomics),
Screenshot (atomics, GameThread::Run), State's per-frame members (render only), the menu flags (adopted at Begin; the game readers are
bools), Menu's input queues (mutex), Deferred (render only). DCLF was not swept: post-f2 did, and post-stamp owns its programs
publication.

Not this class, noted for their owners:
- `Skin::GetWetness` (Skin/Runtime/Wetness.cpp) reads live actor state (stamina, IsInWater, water objects) at draw time on the render
  thread. It is an engine read the live-read detector should count; it wants a per-actor input in a Skin block.
- Engine state written or called on the render thread: Volumetric Lighting's `ApplyEngineVL` writes engine VL globals in
  `EarlyPrepass`; Unified Water's `BSWaterShader_SetupGeometry` writes `gFlowMapSize` and the displacement offset that DCLF's water
  capture reads game-side (if SetupGeometry still runs in native); Physical Sky's lightning plays thunder and its storm update calls
  `TESForm::LookupByID` in `Reset`; Landscape Seams Fix's `Reset` drops engine geometry references.
- `LinearLighting::gameGammaDefine` is handed out as a `string_view` while a render-side reload may reassign it (shader workers).

### The director's candidate: native-interior load-out, f169

Run `1128-090857-s7-devloss8-native-interior-s7-devloss8-c-int2`, burst load-out. f169 is render 3 of snapshot 3960. One stone wall
behind ivy (x 150-300, y 100-200) is not drawn and the bright background shows through it (spike 31.4). Renders 1 and 2 of that
snapshot draw it, and so does the next fresh render (f170). Only the one object is missing, so it is a cull verdict, not a pool of
values.

Likely cause (inferred, not proven): DCLF's `StampFrustum` (Direct/Cull.cpp:346 and the same test in BuildDrawsCS.hlsl) treats a
far, fade-tested lane whose root has no serviced verdict as "in view last frame" only when its last stamp is `stamp - 1`. The stamp
is the scene frame, and the next game half advances it too. A late repeat that overlaps the next update (render 3 rather than 2) can
see a gap of 2, and drops the lane for that one render. post-f2 already listed this as open. Cull stamps are post-stamp's area, so I
sent post-stamp the evidence and did not edit those files. post-stamp fixed it in 0330d1fb1 on post/stamp: both culls now take "in view last frame" from the stamp of the last render that stamped (19% of renders followed one that was not stamp - 1). f169 itself is not confirmed: that needs a native-interior run with post/stamp merged.

## 3. The checks (dfbe5aa28)

`Utils/ThreadSide.h`: `ExpectRender(what)` logs once per call site when it runs on another thread while the render thread renders.
`ExpectGame(what)` logs once when it runs on the render thread. Neither does anything in guest or while the render thread is parked
(one thread runs both sides then). Cost: a thread-local read and an atomic load. Placed on Effects11's `UpdateCommonData`, Physical
Sky's `Reset`, Sky Sync's `Update` and Interior Sun's job arrays. Like post-f2's PortalViews check, they would have named F2 and the
missing sun.

`Snapshot::Core()` and `Effects11::FrameBlock()` pass their caller's location to `Current()`'s off-thread check, so a game-side reader
through them is logged at its own line, not the wrapper's.

No new switch.

## 4. Runs (stage post-race)

| Config | Label | Result |
|---|---|---|
| native-vulkan+quick | post-race-nvq | passed; no ThreadSide or off-thread Current() line |
| guest+quick | post-race-guest-quick | passed (Effects11, Physical Sky, Interior Sun and the reset flags are shared code) |
| native-vulkan+flicker-scenes | post-race-native-vulkan-flicker-scenes | passed; worst spike 8.58 (river, 1 tile), the rest under 0.7 |
| native-vulkan+cadence-drop-cells | post-race-native-vulkan-cadence-drop-cells | passed; every burst under 1.5 |
| sky-native | post-race-sky-native | passed with its shot references |
| native-vulkan+native-tour | post-race-native-vulkan-native-tour | passed; bursts 0.31 and 0.71 |
| native-vulkan+update-cap30 | post-race-native-vulkan-update-cap30 | passed; burst 0.74 |

None of the runs logged a ThreadSide line or an off-thread `Current()` line.

No run showed a flicker that this lead fixed: the races fixed here need an Effects11 preset, a location weather file, authored storms
or a sunlit interior, and the lab has none of these. The Effects11 path is the most likely to show: one frame of zeroed ENB constants
per race. The lab instance has no ENB preset (`enbeffect.fx` is missing), so Effects11 stays off and the `effects11` config cannot
exercise the fix.

Skipped: update-cap240 (the code paths are the same as cap30), cloud-shadows and rain (no change to Cloud Shadows, Wetness or
precipitation; Skylighting's change is to one flag only), native-d3d12-quick (no ORG, BasicRHI or device change).

## 5. Decisions, to confirm

- PR-a. Decided by the agent, to confirm: native's game side does not update Effects11's common data. The Sky::Update hooks grade
  with the time-of-day and weather factors from the render side's last update, which is one snapshot older than guest's. This is
  the smallest change that ends the race. A cleaner split (the game side computes its own factors from the sky it updates) can
  come later if the grading lag ever shows.
- PR-b. Decided by the agent, to confirm: the ThreadSide checks only log (once per site) and are always on, like post-f2's.
- PR-c. Decided by the agent, to confirm: Interior Sun's arrays are cleared at the game side's capture, not at the next cull, so
  they release the old cell's rooms on the same update as before.

## 6. Open items

- Findings 7-13 above are left on purpose (toggle moments, editor or debug buttons, or paths native does not run).
- The f169 wall (the director's candidate) is post-stamp's 0330d1fb1. Confirm it with a native-interior run once that merges.
- Proposed for the live-read detector's owner: count draw-time engine reads such as `Skin::GetWetness` on the render thread.
- The ThreadSide checks cover one container per feature fixed here. A general generation stamp on game-half containers was not
  added: as post-f2 found, the containers differ too much.

Proposed decision-log entry: "A sweep of every feature's hooks for CS state shared by native's game and render threads
(post-race) found more of the F2 and missing-sun kind. Effects11's Sky::Update hooks updated its common data on the game thread
under the render thread's readers. Effects11's location weather map was rebuilt by the editor while the capture read it. Interior
Sun's shadow-cull arrays were cleared by the render side's EarlyPrepass. Physical Sky's storm replacement lists were rebuilt by
Reset while the shadow cull's hooks read them. Load-end reset flags and the sun shadow mask were read and written without atomics.
Each now publishes once (atomic shared_ptr of an immutable value), stays on its owner side, or is atomic. ThreadSide::ExpectRender
and ExpectGame log a use on the wrong thread once per site. Snapshot::Core passes its caller's location to the off-thread
Current() check."
