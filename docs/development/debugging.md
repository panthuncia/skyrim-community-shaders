# Debugging

Where to start when something looks wrong, is slow, or crashes, and how to prove a fix. This page picks the tool. The linked pages
hold the details.

Switches go in the environment, in `CommunityShaders.env` beside `CommunityShaders.log`, or in DCLF's ini
([how switches are read](./dclf-validation.md#how-switches-are-read)). Those that only tests read are not in Release builds. Use
`Dev-Fast` or another non-Release build.

## The workflow

1. **Say what is wrong in one sentence**, with the place, the mode and the graphics card.
2. **Look whether it is known:** the project's issues, and [issues that come from other mods](./mod-compatibility.md#known-issues-that-come-from-other-mods).
3. **Find the shortest way to show it:** a save near the place, as few steps as possible, the same way every time.
4. **Find out which modes show it** (next section). That alone often names the half of the code at fault.
5. **Measure it** with the tool for that kind of problem ([Pick the tool](#pick-the-tool)), so "better" is a number.
6. **Change one thing at a time.** Use switches and toggles first, then code.
7. **Show that the fix works:** the same steps that failed now pass, in every mode the change touches. Look at the pictures yourself.

Before each try, know what its result will tell you that you don't know yet. One mode is enough when the code is the same in all
of them.

## The modes, and what a difference means

The "Graphics API" settings choose the mode for the next start. The switches override them.

| Mode                    | Set by                                                    | What runs                                                              | Use it for                                                    |
| ----------------------- | --------------------------------------------------------- | ---------------------------------------------------------------------- | ------------------------------------------------------------- |
| Vulkan                  | `CS_ORG_NATIVE_BACKEND=vulkan`                            | The render graph on its own render thread                              | The default                                                   |
| DirectX 12              | `CS_ORG_NATIVE_BACKEND=d3d12`                             | The same on D3D12                                                      | Tells a Vulkan or driver fault from one of ours               |
| Lockstep, on either API | "Multithreaded engine" off, or `CS_ORG_NATIVE_LOCKSTEP=1` | No render thread: input, update and render in order on the main thread | The compatibility mode; tells a threading fault from a port's |

- Right in lockstep only: the render thread, the simulation lane, presentation interpolation, or a race between the game
  and render threads.
- Wrong on one API only: the backend (BasicRHI), a shader's compile for that API, or the driver.
- Wrong in every mode: a port, a feature, the engine or another mod. Switch features off first, then start the game without Community
  Shaders.

## Pick the tool

| You see                                                  | Start with                                                                                                          |
| -------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------- |
| A wrong picture that stays                               | Screenshots in two modes; [Wrong pictures](#wrong-pictures)                                                         |
| Something flashes for a frame or two                     | [Flicker](#flicker)                                                                                                 |
| Something is missing or wrongly placed in DCLF's drawing | `CS_DCLF_PARITY=1` and a [diagnostic capture](./diagnostic-capture.md)                                              |
| Wrong values on the GPU                                  | [Looking at GPU data](#looking-at-gpu-data)                                                                         |
| Wrong order, barriers or waits in the graph              | The [schedule window](./render-graph-schedule.md)                                                                   |
| Vulkan or D3D12 misuse suspected                         | `CS_ORG_NATIVE_VALIDATION=1`; [validation](./dclf-validation.md#the-vulkan-validation-layer)                        |
| Stutter, low frame rate                                  | [Performance](#performance)                                                                                         |
| Growing or high memory                                   | [Memory](#memory)                                                                                                   |
| A crash, hang or lost device                             | [Crashes, hangs and lost devices](#crashes-hangs-and-lost-devices)                                                  |
| The game stops at an address lookup                      | [Address Library audit](#address-library-audit)                                                                     |
| A problem on a player's machine                          | Ask for a [diagnostic capture](./diagnostic-capture.md): one zip with logs, settings, timings and the scene's state |

## Wrong pictures

- Compare with a picture of a good build from the same save, place, hour and weather, with time and AI stopped.
- Two starts of one build differ too (eye adaptation, wind, NPCs). Check that a difference repeats before you call it a defect.
- Look at an intermediate target instead of the frame: the Texture Viewer, or a capture's pictures of what each pass wrote
  (`tools/capture/capture.py contents <zip> <pass> --pictures <dir>`).
- Switch features off one at a time in the menu, and DCLF's parts with its toggles.
- Iterating on a shader needs no restart: [hot reload](./dclf-hot-reload.md). To show that a refactored shader is unchanged, see
  [shader-workflow.md](./shader-workflow.md#verifying-refactors).
- On AMD's RDNA2 cards, read the rule on `||` guards in `AGENTS.md` first: that compiler fault looks like bad data.

## Flicker

A fault that lasts one frame is missing from most screenshots. Look at consecutive frames: record the window at the frame rate the
game runs at, and step through the recording.

- Hold the camera still first. What still flickers does not depend on motion.
- Flicker in the multithreaded engine that is gone in lockstep is usually state that the game and render threads both touch.
- Look at earlier targets (normals, the shadow mask) to find the first pass that flickers.
- Some of it is real motion: an object that passes close to the eye, fire, a fight.

## Looking at GPU data

To look at a texture in the running game, open the **Texture Viewer** on the menu's Shader Debug page. It lists every render graph
texture by name and shows any mip, slice and channel with a value range. A pass of your own needs nothing for this but a texture
name. Greyed out textures share their memory within a frame: use a frame capture for those, and for DCLF's own buffers and images.

From the least effort to the most:

1. **Existing reports.** `CS_DCLF_STATS=1` logs DCLF's counts every 300 frames, and `CS_DCLF_PARITY=1` compares what it
   draws with what it should ([switches](./dclf-validation.md#switches)).
2. **The schedule.** `CS_ORG_GRAPH_RESOURCES_FRAME=<n>` writes every epoch's passes, barriers and cross-queue waits at frame n, and
   the [schedule window](./render-graph-schedule.md) shows them in the running game.
3. **A diagnostic capture,** from the menu button. It times every pass, has a picture of what each one wrote, and audits the
   placement rows, palettes and textures the frame draws with.
4. **A readback of your own,** for a value no report has. Write the value to a small buffer in the shader and copy it out with
   `org::RunReadback` (`extern/OpenRenderGraph/include/Render/RunReadback.h`).
    - The copy belongs to the graph's kept recordings, and the CPU reads it when the same slot runs again, some frames later.
      Nothing waits for the GPU. Never add a map or a flush that waits: it hides the timing faults you are looking for.
    - Every result has a stamp that says which run wrote it. Compare it before you believe a value.
    - Examples: `Diagnostics/Draws/CullCounters.cpp` (DCLF) and the wrapper in `PostProcessing/PostEffect.h`.
    - Keep it in your branch only, or behind a switch.
5. **RenderDoc** captures the next frame from its panel in the menu, if your version supports the device's descriptor extensions.
6. **The driver's shader code,** when the HLSL is right and the result isn't: `BASICRHI_VK_DUMP_ISA=<folder>`.

In a running game, the DevBench tools (`communityshaders.*`) change settings, reload pipelines and read the schedule. They suit
exploring. For anything you want to compare, change one setting and start again: a script that steers the game from outside races
the frames.

## Performance

1. **Get the numbers right first** ([Timing runs](./dclf-validation.md#timing-runs)). No validation, no parity, nothing else busy on
   the machine, the same card, and alternating runs: A, B, A, B. Two runs of the same build can differ by more than your change.
2. **Frame rate:** the same save, place, hour and weather, with no frame limit, after the picture has settled.
3. **Find the side.** A long frame with little render thread time is the GPU's or a wait. A diagnostic capture's `frames.csv` and
   `gpu-summary.txt` show both.
4. **CPU:** Tracy or AMD uProf over a part of the session. Single long frames are in a capture's `frames.csv`.
5. **GPU:** [Nsight Perf](./nsight-perf.md) for counters per pass on NVIDIA. For AMD and Intel, a diagnostic capture can add an RGP profile or the driver's
   counters per pass ([GPU captures](./diagnostic-capture.md#amd-and-intel-gpu-captures)).
6. **Uneven motion at a good frame rate:** a diagnostic capture's `motion/` folder ([the bundle](./diagnostic-capture.md#the-bundle)).

Report what your change adds or saves in its own passes, hooks or jobs. A whole frame includes the engine and hides it.

## Memory

- A diagnostic capture's `memory.json` says whether it is video memory, shared memory or the process's own.
- The process's own: `capture.py memory` names the owners and the growth over the session ([system memory](./diagnostic-capture.md#system-memory)).
  To find a leak, run with `CS_MEMORY_PROFILE=1`, take a `memory-json` step at the same place after two loads, and compare them with `memory.py profile`.
- Video memory over budget makes passes slow without any error. The cost follows how much a resource is read and written each frame, not
  its size: small targets that a ray march or a multi-tap filter samples many times per pixel cost most, sampled textures little.
- `[Memory]` lines in the log: a load or a preparation was refused memory, waited, and got it or gave up. BasicRHI's `refusal` warnings name
  the resource, the heap that refused it and the number of allocations. To make a texture or a buffer off the render thread, use
  `RenderGraph::WithMemory` (`src/RenderGraph/MemoryWait.h`), so a full card makes it wait instead of ending the game.
  `BASICRHI_LOCAL_BUDGET_MIB` makes the Vulkan device refuse video memory past a limit, and with
  `BASICRHI_LOCAL_BUDGET_ONLY=1` system memory does not step in.
- What CS still holds after a world's end, and which caches grow: the holder table's census and checks
  ([lifetimes.md](./lifetimes.md)).

## Crashes, hangs and lost devices

**First copy the log folder** (`Documents\My Games\Skyrim Special Edition\SKSE`): the next start writes a new log.

| You have                         | Look at                                                                                                               |
| -------------------------------- | --------------------------------------------------------------------------------------------------------------------- |
| A crash                          | The `[CRASH]` lines, the crash logger's file, `CommunityShaders.dmp`: [CPU crashes](./dclf-validation.md#cpu-crashes) |
| A hang                           | `CommunityShaders-Hang-<time>.txt`, the stuck thread first: [Hangs](./dclf-validation.md#hangs)                       |
| A lost device                    | The last errors in `CommunityShaders.log`, then [GPU crashes](./dclf-validation.md#gpu-crashes)                       |
| A message box that ends the game | It names the rule that was broken. These stops are deliberate.                                                        |

- `DXVK_DEBUG=hang` records how far the GPU got. Set it before you try to catch a lost device: without it the loss says nothing.
- Then do the same with `CS_ORG_NATIVE_VALIDATION=1`.
- Leave the menu's "Crash dump (RGD)" mode off unless you need it: AMD's crash capture can freeze or crash the game at start.
- The GPU memory ledger names memory that was reused or freed while the GPU still used it. `ORG_GPU_LEDGER=2`
  turns all of it on, and its findings are `[GPULEDGER]` lines; a device loss or a GPU stall also leaves `GpuLedger-<n>.json` beside
  the log. It is only in builds with `CS_GPU_LEDGER` (Dev-Fast and debug builds). For a fault that needs full speed, compare
  with `ORG_GPU_LEDGER=1` and `0`. `extern/OpenRenderGraph/docs/gpu-memory-ledger.md` describes the checks and the report.
- `ORG_GPU_LEDGER_HANDLES=1` (with `ORG_GPU_LEDGER=2`) also checks the textures and buffers that passes read through descriptors. Use it for a page fault or
  a lost device after textures were replaced (a resize, an upscaler change), and for garbage that looks like another texture. `[GPULEDGER] handle of a dead
resource` names the pass, the binding and the slot: a kept list was not recorded again when its texture went.
- If it finds nothing and a freed texture is still read, the index didn't come from a pass's declared views, or the shader didn't use the index that we gave it.
  The second is a known fault of NVIDIA's D3D12 driver, with a workaround (`ORG_NV_STABLE_SLOTS`):
  [how to tell](./render-graph.md#hazard-nvidias-d3d12-driver-keeps-old-descriptor-indices).
- `ORG_RELOCATION_POISON=1` and `BASICRHI_VK_VIEW_REF_POISON=1` turn late reads of freed memory into visible faults.
- An intermittent fault needs many tries. At one loss in twenty, 14 clean tries are a coin toss and about 60 are 95 % sure. Run the
  unfixed build again at the end, to show that it still fails.
- If the render graph itself is suspected, reproduce it in OpenRenderGraph's own tests, without the game.

## Address Library audit

`tools/re/address_audit.py` checks every Address Library id the source uses against each runtime's library before a game runs.
CommonLib stops the game at the lookup of an id the running library lacks, and a 1.7.104 id that is only missing on 1.7.104
shows up on that runtime alone. The GOG build (1.6.1179) takes every AE branch, so it looks up every AE id; its library names a few
functions by other ids.

```bash
python tools/re/address_audit.py --library-dir "<MO2 instance>/mods/Address Library for SKSE Plugins/SKSE/Plugins"
python tools/re/address_audit.py --se version-1-5-97-0.bin --ae versionlib-1-6-1170-0.bin --ae17 versionlib-1-7-104-0.bin \
    --gog versionlib-1-6-1179-0.bin
python tools/re/address_audit.py --forms-only   # no libraries: only that every id use is in a form the tool reads
```

`CS_ADDRESS_LIBRARY` (folders separated by `;` on Windows) also names where the bins are. A runtime with no library is skipped
with a note, `--require se,ae,ae17,gog` makes that an error, and `--list` prints every id use with its runtimes.

- **What it reads.** `REL::RelocationID`/`RELOCATION_ID` (SE, AE; AE 1.7.104 looks up the AE id), `REL::VariantID`, DCLF's
  `Engine::Offset { {ae}, {se}, {ae17} }` (1.7.104 falls back to the AE id when `ae17` is empty), helpers whose integer
  parameters are named `a_se`/`a_ae`/`a_ae1799` (or template parameters `Se`/`Ae`) and reach a lookup, the struct tables in its
  `TABLES` list, bare `REL::ID(n)` with the runtimes `BARE_IDS` gives it, and SceneWriterFramework's per-runtime hook tables.
- **Unread uses fail.** A lookup with an id the tool cannot read (a non-literal argument outside a helper or a listed table, a
  bare `REL::ID` not in `BARE_IDS`, an `Engine::Offset` id that is not a literal or a file constant) is reported as unread, so a
  new form is added to the tool before it can hide a miss. Helper calls whose ids are not literals (or a literal plus a bounded
  loop index) are not read.
- **Where it runs.** The `address-audit` pre-commit hook and `tests/test_address_audit.py`
  (PR Python tests) check the forms everywhere, and the ids too where `CS_ADDRESS_LIBRARY` is set. CI has no libraries: they
  are not in the repo.
- **A miss.** Find the function or global on that runtime (Ghidra, or a byte match against the other
  runtime's code) and give its id: `Engine::Offset`'s third slot, or `Util::VersionedRelocation::ResolveID(se, ae, ae1799)`.
  There is no exemption list; a bare `REL::ID` behind a runtime branch lists only the runtimes that reach it in `BARE_IDS`.
  A miss on GOG alone: pick the GOG id in the source when `Util::Runtime::IsGog()`, and name the pair in `GOG_RENAMED`.
- `--commonlib` also lists CommonLib's own ids that a library lacks. It is information only: most of those functions are never
  called, and as many are missing from AE 1.6.1170's library as from 1.7.104's.

## Reporting a result

Give the build, the mode, the graphics card, what you saw and what you did **not** test. File an issue for a defect you leave open,
with the steps that show it.
