# rel-writes: engine writes and live reads left on native's render side

Lead `rel-writes`, branch `rel/writes` (base `org_integration` 44aa8dcd9), stage `rel-writes`. RTX 5080, Dev-Fast.
Handoff section 7, items 4, 5 and 6 (post-race's leftovers, decision 261).

## 1. What each site did, who else touched it, and where it went

| Site | What it wrote or read | Other side | Fix |
|---|---|---|---|
| Volumetric Lighting `EarlyPrepass` -> `ApplyEngineVL` | `bEnableVolumetricLighting`, the High preset size, and `SetVLQuality` (the VL descriptor's size at +0x30, then it releases and recreates the engine's two VL accumulation targets through the renderer), on the render side every time the wanted quality changed | game side: ORGVolumetricLighting's capture reads `bEnableVolumetricLighting` every update; `CaptureEngineValues` reads the descriptor's size every update | Native never gives the engine its VL settings: CS draws the volume (declared from the adopted settings), and nothing native reads the engine's VL targets except the console's TVL path. The capture takes VL on or off from CS state instead (`VolumetricLighting::NativeEnabled`, adopted settings and the captured cell, `ThreadSide::ExpectGame`). Guest unchanged. |
| Unified Water `BSWaterShader_SetupGeometry` | `gFlowMapSize`, `gDisplacementMeshFlowCellOffset`, the water property's flow and cell fields, per engine water draw | game side: DCLF's water capture (`ReadGame`) reads those globals | Native never draws through the engine's water shader (DCLF's water port computes the same values from `GetFlowRewrite`, and they override the globals whenever the hook would have written them). The hook now writes nothing in native. `TESWaterSystem_UpdateDisplacementMeshPosition` already runs game-side in native (the water update is in WaterEffects' capture). |
| Physical Sky lightning: thunder | `TESForm::LookupByID`, `BSAudioManager::GetSoundHandle`, `Play`, `Stop`, `IsPlaying` on the render side | engine audio, the game's own weather sounds (game thread) | The render side still times the thunder; the sound calls go through `GameThread::Run` (inline where the game thread renders, guest included). The handles live in a game-side list (`ThunderSounds`, `ExpectGame`). |
| Physical Sky lightning: ground pick (found by the sweep) | `TES::Pick` (a Havok ray) and `TES::GetLandHeight` in `BuildChannel` on the render side, for grounded strikes | the game's physics world | The pick runs on the game thread (`RequestGroundPick` when the source is selected, `PickGround`), published as an immutable result (atomic `shared_ptr`) keyed by the event's generation. The candidates are drawn from the event's seed in the same order, and `BuildChannel` draws the same randoms, so replays pick the same ground. Promotion waits (in the phase machine, never a thread wait) until the result for this generation arrived. |
| Physical Sky storms: `LookupByID` in `Reset` | references resolved on the render side and dereferenced (`Get3D`) by the culls' hooks on the game thread | game thread culls | The replacement carries form ids; the game side's capture looks them up when the published spec changes (`ResolveSkyReplacement`, `ExpectGame`) and publishes the resolved replacement the culls read. Guest: the capture runs before DrawFrame's culls, so the culls see the same replacement as before. |
| Landscape Seams Fix `Reset` | `GetRefCount`, `DecRefCount` on engine land geometry (the last release runs engine destructors) on the render side, every render | geometry the engine drops on cell detach (game and loader threads) | Moved into `State::WriteCsEngineState`: guest still runs it at the frame's end (same order as before), native once per update after the capture. `ExpectGame`. |
| Skin `Prepass` geometry prune (found by the sweep) | erases entries holding `NiPointer<BSGeometry>`/`NiPointer<BSShaderProperty>` on the render side | engine geometry | `PruneGeometries`: native prunes at the capture (with `RevalidateOwners`), guest at Prepass as before. `ExpectGame`. |
| Horizon Fix `Prepass` -> `SyncPlugin` (found by the sweep) | calls the companion plugin's setters (band, blend degrees, water skirt radius and rim), which rebuild its world geometry | the plugin's own game-side state | The setter calls go through `GameThread::Run` (inline in guest and on the game thread); the applied-value bookkeeping stays where it was. |

## 2. Skin wetness (item 5)

`Skin::GetWetness` read the actor's stamina, actor values, `IsDead`, `IsInWater`, its water height (water objects) and position at
draw time, and stepped a fade cache keyed on the render frame count with `Snapshot::GameStep()`. In guest it runs at
`SetupGeometry` and DCLF's frame start. In native its only caller is DCLF's Advanced Skin shading field, captured with the frame
values' inputs in DCLF's game half (`FrameDriver.cpp`, `CaptureShadingFields`), not on the render thread as the handoff says: the
live actor reads were game-side but outside any capture scope, and the fade read render-side state (`GameStep()`, the render
frame count), which breaks rule 5. The first run of this change showed it: `Current()` logged an off-thread read from
`GetWetness` on the game thread.

Now `Skin::CaptureWetness` (the feature's capture, game side, under Skin's lock) walks the player and every actor in the process
lists with 3D, computes the same values, steps the fades by the update's game delta, and publishes `Skin::WetnessBlock` (new
`BlockId::SkinWetness`), sorted by actor. `GetWetness` looks the geometry's owner up in the block of the snapshot its side owns:
`Snapshot::Building()` on native's game side of a running split, `Current()` elsewhere. The owner is only a key.
Guest uses the same block: the capture runs right after the update's game logic, as the draws did, and the fades step once per
update as before. The prune rule is unchanged (over 1024 entries, drop actors not seen by the last capture).

No live actor read is left on the render side, so there is no old site for the live-read detector to count. The geometry's user
data pointer is read as the key; it is set when the 3D attaches and does not change while a snapshot holds the geometry.

## 3. Effects11 grading lag (item 6, PR-a)

What guest does: the Sky::Update hooks (game side) call `CheckCommonData` first in a render frame, so guest's game side grades
update N with the factors of snapshot N-1, the last one built.

What native did since post-race: the game side skipped the update and used whatever the render side last set in
`SettingManager` (the snapshot the render thread last rendered: N-1, or older when renders lag at high caps).

Fix: `Effects11::GameSideFactors` (RAII, in `OnSkyUpdateColors` and the `SetDirectionalAmbientColors` hook) gives the game thread
its own time-of-day and weather factors, computed from `Snapshot::Building()` (the last built snapshot, exactly guest's N-1) with
the same `EffectManager::TimeOfDayInto` the render side uses. `SettingManager::ScopedFactors` makes that thread's reads blend by
them (thread-local, like the existing `ScopedWeatherBlend`), so the render side's shared factors are never touched from the game
side. It does nothing outside native's game side of a running split.

Code review of the remaining Effects11 races (no ENB preset in the lab, so untested in game):
- The shared factors in `SettingManager` are written under its lock (`SetTimeOfDayData`, `SetWeatherBlendFactors`); reads take the
  shared lock. With the scope above the game side no longer reads them.
- `enableEffect` (a bool the render side sets) is still read by the game-side hooks. It changes on full-screen menus and preset
  loads; one update of the old value is the only effect. Left.
- `presetActive` (decision 261's finding 7) is unchanged: toggle-only.
- `ScopedWeatherBlend` is thread-local, so `BlendGradedAmbient` on the game side cannot leak its forced blend into render reads.
- Point light grading (`OverridePointLightColor`) runs in LLF's `UpdateLights`, render side: it reads the render side's factors,
  as it should.

## 4. Sweep for other render-side engine access

A read-only sweep of every feature's `Reset`, `EarlyPrepass`, `Prepass`, `PostPrepass`, `ReflectionsPrepass` and `State::Reset`
(DCLF excluded) found, besides the items above:
- Fixed: the lightning ground pick, Skin's geometry prune, Horizon Fix's plugin setters (table above).
- Not this class / left: Grass Optimizations' `EndFrame` releases engine grass proxies, but it owns no grass in the graph modes
  (`ownsGrass` is false), so nothing is captured or released in native. LLF's fallbacks to live `shadowSceneNode` and the world
  camera run only without a native scene (guest). Editor and debug panels read live sky, TES and weather in ImGui
  (`TerrainShadows::DrawDebugSection`, `WetnessEffects::DrawWeatherAnalysis`, CS Editor's first data load): debug-only reads.
  Horizon Fix's `farWaterDistanceFn` getter is a read of the plugin's state per frame. Skin's `Observe` (render side) still walks
  the geometry's parents to find its owner when a draw first sees a geometry.

## 5. Runs (stage rel-writes)

Detector (`--set env.CS_SNAPSHOT_DETECT=1`), record-half reads of game-mutated objects per world frame:

| Config | Before (base 44aa8dcd9) | After |
|---|---|---|
| native-vulkan+quick | 0.02 (record-time 0.01, other 0.01) | 0.02 (same two one-time sites: GrassTables.cpp:451 INI, ScreenSpaceGI.cpp:830) |
| native-vulkan+native-tour | 0.00 (the same two sites) | 0.00 (the same two sites) |

The detector never counted the sites fixed here (they were writes, engine calls, or reads without `CS_ENGINE_READ`), so the numbers
do not move; the wetness reads now count as captures.

| Config | Label | Result |
|---|---|---|
| native-vulkan+quick | rel-writes-base-nvq-detect (base) | passed |
| native-vulkan+native-tour | rel-writes-base-tour-detect (base) | passed |
| native-vulkan+quick | rel-writes-nvq-detect (first build) | passed; logged an off-thread `Current()` read in `GetWetness` (fixed, section 2) |
| native-vulkan+quick | rel-writes-nvq-detect2 | passed; no ThreadSide or off-thread `Current()` line |
| guest+quick | rel-writes-guest-quick | passed |
| native-vulkan+update-cap30 | rel-writes-native-vulkan-update-cap30 | passed; burst 0.18 |
| native-vulkan+update-cap240 | rel-writes-native-vulkan-update-cap240 | passed; burst 0.68 |
| native-vulkan+cadence-drop-cells | rel-writes-cadence-drop-cells | failed: load-riverwood spike 141 (limit 35), see below |
| native-vulkan+cadence-drop-cells | rel-writes-cadence-drop-cells-2 | passed; every burst under 1.9 |
| native-vulkan+native-tour | rel-writes-tour-detect | passed; bursts 1.14, 1.28 |
| native-vulkan+native-river | rel-writes-river | passed; burst 1.31 (Unified Water) |
| sky-native | rel-writes-sky-native | passed with its shot references (Physical Sky) |

No run logged a ThreadSide line after the wetness fix. Every run had the CPUs saturated by other leads' builds (55-72 cl.exe).

The failed cadence run: after the coc into Riverwood the world drew with the weather's dim sunlight (sun watch: `sunDiffuse
2.565`) for 78 published updates before Physical Sky's light (29.2) arrived, and the burst caught the switch together with the
player starting to move (f077 to f078). The same dim interval follows every load in every run, base included: 4-5 publishes in
the director's runs, 27 in this lead's rerun, 70 after the save's load in the failed run. Nothing this lead changed is on that path
(no storms or lightning in the lab, Effects11 off); it looks like the async builds that switch the sky in, starved by the CPU load.
Left as an open item.

Skipped: native-d3d12-quick (no ORG, BasicRHI or device change); effects11 configs (no ENB preset in the lab).

## 6. Decisions, to confirm

- RW-a. Decided by the agent, to confirm: native never writes the engine's VL globals or quality. The console's TVL path (engine
  VL under the lock) then renders at the INI quality, not CS's. Nothing else in native reads them.
- RW-b. Decided by the agent, to confirm: guest reads Skin's wetness from the same game-side block as native (one path). The
  values are the same update's; an actor's fade now starts when it enters the process lists rather than when it is first drawn.
- RW-c. Decided by the agent, to confirm: native's game side grades the sky with the factors of `Snapshot::Building()`, the same
  snapshot guest's game side uses, through a thread-local factor scope. `enableEffect` stays the render side's bool.
- RW-d. Decided by the agent, to confirm: a grounded lightning strike's promotion waits for the game thread's pick (phase
  machine, a few frames at most). Thunder sounds and Horizon Fix's setters are posted with `GameThread::Run`; an ImGui-driven
  stop now lands at the end of the same update in guest instead of at once.

## 7. Open items

- After a load, native draws with the weather's dim sunlight until Physical Sky's light colours arrive; under CPU load that took
  up to 78 updates and failed one cadence-drop-cells run (section 5). Worth a look by whoever owns the sky's switch-in.
- The handoff says `GetWetness` ran on the render thread; in native it ran in DCLF's game half (section 2). Item 5's text should
  be corrected when it is closed.

- Skin's `Observe` walks a geometry's parents on the render side when a draw first sees it (owner lookup); an owner map in the
  wetness block's capture could replace it.
- Horizon Fix's `farWaterDistanceFn` is read per frame on the render side; a block value would remove it.
- Debug panels that read live engine state in ImGui (section 4).
