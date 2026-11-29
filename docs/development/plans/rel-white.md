# rel-white: the washed-out exteriors (2026-11-28)

## The fault
From the 20:56 runs on, every graph-mode run drew the exteriors white and flat: white albedo, flat normals, only AO and
depth shading (mean lightness about 157 against 125). Guest and native both. Interiors and plain D3D11 were fine.

## Cause
`SameState` (`Core/Gpu/Pipelines/DrawPipelinesImpl.h`) decides whether two DCLF pipelines share a state class. It
compared two vectors of `(const char* name, value)` pairs, and that comparison includes the name pointers. Each vector
comes from its own `StateFields` lambda instantiation. /O2 pools string literals (/GF), so the pointers matched. Dev-Fast
builds with /Od and no /GF, so every literal had two addresses and no two pipelines were ever equal. Every pipeline
became its own state class: the main latch grew to 2048 classes, against 64 in a good build. The exterior GPU-driven
Lighting draws then wrote nothing to the G-buffer.

Interiors use the CPU pipeline by default (`Toggles.h`: `interiorCpu = true`, `exteriorCpu = false`), so only
exteriors broke. `dclf:pipeline cpu` renders the bad build correctly.

Why it showed at 20:56: the director's Dev-Fast tree was reconfigured then (rel/stall added source files). The
reconfigure rebuilt every object, and the full rebuild exposed the bug. Before that, the director's incremental DLLs
passed. Every freshly built Dev-Fast DLL fails at any revision, 6ed2ce702 included. Every /O2 build passes.

## How it was found (runs, all native-vulkan+quick unless named)
- Not the environment. The shared shader store, the lab slots, the MO2 profile, the saves and the game folder are
  unchanged or not involved. `BASICRHI_VK_MODULE_IDENTIFIERS=0` still fails (rel-white-noid). Locking the weather
  (SkyrimClear) still fails (rel-white-wx). `CS_DCLF_SHADER_DEBUG=0` still fails (rel-white-nodbg). Turning about 30
  features off in three groups still fails (rel-white-offA/B/C, rel-white-nosky).
- rel-latency's /O2 stage passed quick, guest+quick and cadence-drop-cells on the same store. The `CS AB dir` stage
  differs from it only in `CommunityShaders.dll`.
- Fresh Dev-Fast builds in this worktree fail at ab72e4f14, 3db121038 and 6ed2ce702 (rel-white-devfast, -b3db, -b6ed).
- DCLF's CPU pipeline renders correctly; GPU again is white (rel-white-dclf, rel-white-toggle).
- Dev-Fast objects linked against /O2 extern libraries: fails (rel-white-hybrid). The CS objects at /O2: passes
  (rel-white-o2).
- Bisected by linking mixes of /Od and /O2 objects, with no recompiles: the DCLF unity batches, then batch 7, then
  MainPipelines.cpp alone (rel-white-mixA3, -b0-26 ... -not7 ... -f-odMain). `#pragma optimize("", off)` over the whole
  file still passes, so the cause is no optimization. /Od with /GF passes (rel-white-fnJ-odgf).

## Fix
- `SameState` compares the field names by their text, not their pointers, with the values.
- PhysicalSky's global `TextureManager` (`PhysicalSky/Ndf.h`) is renamed `NdfTextureManager`. It clashed with Effects11's
  global `TextureManager`; their destructors collided at link. That only matters at exit, so it is not this fault.
- A scan of every object for same-named COMDAT functions with different bodies finds nothing else.
  `RenderGraph::Port<T>::Get` differs only in its code, not its behaviour: one static per port.

- The same pattern elsewhere, `const char*` literals compared or keyed by pointer: `FrameDriver::NoteHosted` (host
  report rows) and the call-site dedupe in `ThreadSide.cpp` and `Snapshot/Publication.cpp` now compare the text. All three
  are diagnostics. Left alone: `TerrainVariation::meshTextureCache` (keys are engine `BSFixedString` pointers, interned
  on purpose) and `EnginePrimaryCull`'s reason map (a report; at worst a reason appears on two rows).

## Verification (Dev-Fast build of this branch)
- native-vulkan+quick: passed (rel-white-fix-native-vulkan+quick).
- guest+quick: passed (rel-white-fix-guest+quick).
- native-vulkan+cadence-drop-cells: passed, shots looked at (rel-white-fix-native-vulkan+cadence-drop-cells).
- Skipped native-d3d12-quick: nothing here touches ORG, BasicRHI or the device. D3D12 pipelines also go through SameState,
  and the fix can only merge classes that are really equal.

Nothing was purged or restored: the caches were never the cause. The shared store and the lab are as the other leads
left them.

## Open items
- `land-cocs` passes with white exteriors: it has no shot references ("unchecked shots"). A reference set for it would
  have caught this at 20:57.
- A cold shader store run never saves its first shot ("the previous shot was not saved after 60 s", rel-white-cold and
  dir-coldstore-quick2). The shot renders but its readback never completes. Not investigated.
- With thousands of state classes the GPU path drew nothing and logged nothing. A class count far above the pipeline
  count's expected classes should be visible in the log. Decided by the agent, to confirm: not added here.
