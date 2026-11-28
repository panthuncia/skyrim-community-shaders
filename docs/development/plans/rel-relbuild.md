# rel-relbuild: a clean Release build (handoff items 21-23)

Branch `rel/relbuild`, based on org_integration 44aa8dcd9.

| Commit | What |
|---|---|
| a8cb2d196 | fix(dclf): ShadowEpochs.h for per-file builds |
| 11d8fce1e | docs(test): CS_SNAPSHOT_CADENCE on the render thread |

## Item 21: the per-file Release build

`cmake --preset=Release -DBASICRHI_ENABLE_TRACY_CPU_PROFILING=ON`, then
`cmake --build build\Release --config Release --target AIO` (VS generator, /W4 /WX, LTCG), at below-normal priority.

The only compile failure was `Render/Shadow/ShadowEpochs.cpp`. Cause: `ShadowPayload.h` is not self-contained. Internal.h
includes it in a fixed order, after `ResourceAddresses`, `ConstantArena`, `StreamViews`, `GeometryDrawsOut` and the rest.
`ShadowEpochs.h` included `ShadowFrame.h` and `ShadowPayload.h` directly, and `ShadowEpochs.cpp` includes `ShadowEpochs.h`
first. So the payload header was parsed without its types, and `#pragma once` kept Internal.h from parsing it again. The
errors (`ShadowPayload` without `arena`, `ShadowInputs` without `addresses`) came from that. The unity build hid it because
an earlier file in the unit had already included Internal.h.

Fix: `ShadowEpochs.h` includes Internal.h. Every file that includes it (ShadowEpochs, ShadowCapability, ShadowCapture,
ShadowShape) is a Render-folder source that includes Internal.h anyway. No other errors and no warnings: once this compiled,
the plugin linked (LTCG) at the first try.

The AIO target then needed three things the worktree lacked. These are setup, not code:
- `extern/dxvk/build`: DXVK is its own meson build. Its nested submodules (Vulkan-Headers, SPIRV-Headers, dxbc-spirv and its
  spirv_headers, libdisplay-info, mingw-directx-headers) were not initialised in the worktree. I cloned them from the main
  checkout's copies and built DXVK with the main checkout's options
  (`-Dbuildtype=release -Dvsenv=true -Db_ndebug=true -Dcpp_args=/arch:AVX -Denable_d3d8/9/10=false`).
- `extern/Streamline/_artifacts`: the Streamline fork's plugin DLLs are a separate build. I copied them from the main
  checkout (same Streamline commit 0772934e6, clean).
- `extern/Streamline/external/{fidelityfx-sdk,xess}`: nested submodules (licence files, signed FSR DLLs), cloned from the
  main checkout.

After that the whole AIO target builds (exit 0) and `build/Release/aio` holds the plugin, DXVK and Streamline.
Proposal for the handoff: a fresh worktree needs `git submodule update --init --recursive` in `extern/dxvk` and
`extern/Streamline` and the Streamline artifacts before a Release AIO build. Worktree scripts (mkwt*.sh) could do that.

## Item 23: switch descriptions

`CS_SNAPSHOT_CADENCE` now says what the code does (Snapshot/Publication.cpp: `RendersThisUpdate`, `RoutedUpdate`, `Adopt`):
- repeat:N: the render thread keeps each routed snapshot until it rendered it N times, then takes the newest publish. An
  unrouted update runs Main::DrawFrame N times.
- drop:N: one update in N renders. The game thread publishes one routed update in N (the others' events go to the next one)
  and runs Main::DrawFrame for one unrouted update in N.

I read every other description in SwitchRegistry.cpp and switches.json. None says "one thread" or names a removed path. Every
registered switch is read somewhere, except the three Vulkan loader variables, which the loader reads.

## Item 22: Tracy CS zones

Not reproduced. The Release build has TRACY_SUPPORT on. A 6 s on-demand capture after the start mark (perf-tools/trun.sh,
native-vulkan+quick with the frozen scene) recorded 3,016,458 zones under 715 names, 457 of them CS zones: CS.Present.*
(1076 each), CS.Native.SwapchainPresent, CS.DCLF.* on the render thread and DCLF's pool, CS.State.*, and so on. I found nothing
in the code that gates CS zones after startup. Feature callbacks and engine zones check `TracyIsConnected` per call, and
the D3D11 GPU context only collects when connected. post-perf's 123-zone capture was a Dev-Fast /O2 unity build (build/Opt)
that I did not rebuild. Likely causes there, both decided by the agent, to confirm: the capture missed the world (one of the
paused-after-load runs post-perf saw), or a tracy-profiler GUI holding the client. If it comes back, capture with
`tracy-capture` and look at its console for a worker failure first.

## Test runs (Release DLL, staged with `--preset Release/Release`, sha256 2c4a2cf67ec6)

The log reads `branch: rel/relbuild* | hash: 44aa8dcd9`. The build ran before the two commits, and the dirty files are
exactly what a8cb2d196 and 11d8fce1e committed.

| Label | Config | Result |
|---|---|---|
| rel-relbuild-nvk | native-vulkan+quick | passed |
| rel-relbuild-guest | guest+quick | passed |
| rel-relbuild-d3d12 | native-d3d12-quick | passed |
| rel-relbuild-tracy2 | native-vulkan+quick with trun.sh's frozen-scene steps, Tracy capture | Tracy capture good. cs-test says "failed" because trun's steps replace the shot step, so this is not a test failure. Other builds were saturating the CPUs. |

rel-relbuild-tracy1 (capture started before the game) never connected and is not counted.

## Boundaries

No changes in rel-hang's or rel-writes' files.
