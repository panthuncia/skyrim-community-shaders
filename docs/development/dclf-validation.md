# DCLF validation

How to check a change to DCLF, the scene renderer: its switches, the parity checks, the lines its reports print, how to test, and what to do after a crash.
[debugging.md](./debugging.md) helps you pick a tool. [dclf-architecture.md](./dclf-architecture.md) describes the renderer.

## Switches

`src/Utils/SwitchTable.h` lists every switch with its values. DCLF's features register some themselves (`RegisterSwitch`), described at that call.

### How switches are read

- Everything reads through `src/Utils/Switches.h`. The environment wins, then `CommunityShaders-DCLF.ini` beside the log, a flat
  `NAME=value` file.
- `CommunityShaders.env`, also beside the log, is written into the environment at load. A variable that is already set wins. The Vulkan loader and
  DXVK read only the environment, so their variables go there.
- The files exist because Mod Organizer 2 gives the game an environment of its own: variables a launcher sets may never arrive.
- A switch keeps the value it had when first read. A few only give a menu setting its first value, and the menu changes that live.
- Release builds read switches of the kind `Test` as unset.
- The log's `[DCLF] switches:` line lists what is set. `UNKNOWN (read by nothing)` is a misspelt or removed `CS_DCLF_*` name.
  `[DCLF] featureset: REDUCED by` names switches that turn part of DCLF off. A validation or timing run must say `full`.

### Probes and diagnostics

The ones to know first:

| Switch                      | Effect                                                                                                                                                           |
| --------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `CS_DCLF_PARITY=1`          | [Parity checks](#parity-checks)                                                                                                                                  |
| `CS_DCLF_STATS=1`           | The full report every 300 frames. `CS_DCLF_PROFILE` adds times of the scene phases (and slows them)                                                              |
| `CS_DCLF_SHRINK=eager`      | Buffers give memory back at the first chance, to test shrinking                                                                                                  |
| `CS_DCLF_RELEASE_GUARD=1`   | Counts engine objects whose last reference is dropped on DCLF's threads. Their destructors can take a collision object out of Havok's world, which crashes there |
| `CS_DCLF_COVERAGE_STRICT=1` | An engine object that DCLF doesn't draw is an error                                                                                                              |
| `CS_DCLF_STAGE_DUMP=<dir>`  | The compile inputs of every shader stage, to compile them outside the game                                                                                       |
| `CS_DCLF_PORTAL_DUMP=1`     | The lines below                                                                                                                                                  |

### Portal dump lines

`CS_DCLF_PORTAL_DUMP=1` logs the main camera's walk through an interior's rooms, every 300 walks. A [diagnostic capture](./diagnostic-capture.md)
always takes one, into `portals.txt`. Each line starts with `[DCLF] portal dump <frame>:`, then:

| Line                                              | Holds                                                                                                      |
| ------------------------------------------------- | ---------------------------------------------------------------------------------------------------------- |
| `graph <address>: ...`                            | The numbers of rooms, portals and occluders; the eye, the near point and the view mask                     |
| the walk                                          | Each step in order: the portals crossed or refused, and why                                                |
| `occluder <n> ...`                                | Its place and size, and its state before and after the walk                                                |
| `program <n> = ...`                               | What a room, a shared node or unbound space is tested against, or `not reached`                            |
| `program <n> stream:`, `op`, `set`                | The test as compiled: portal and occluder tests with where they jump to, and the plane sets                |
| `roots at the judge ...`                          | How many roots each program got                                                                            |
| `root ...`, `chain`, `the engine's cull from ...` | A sample of roots: the program and why, the nodes above it, and how the engine's list culls would reach it |
| `every root: ...`                                 | With `=2` and in captures: a line per root, with its room and program                                      |

`=2` also logs `[DCLF] room placement:` lines, one per reference that is placed in a room. The engine's own walk doesn't run while DCLF's is
in, and the lines say so.

### Switches for one run

| Switch                                 | Effect                                                                                                                                                                                |
| -------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `CS_DISABLE_FEATURES=<short name>,...` | Those features are off for this run. The saved settings stay. Shaders compile on demand then, so wait before you judge a picture. Set it in the environment, not in a file that stays |
| `CS_DCLF_PIPELINE=gpu` or `cpu`        | Draws are culled and recorded by the GPU, or by the CPU, in every cell. The default takes the GPU outdoors and the CPU indoors                                                        |
| `CS_DCLF_CULL=off` or `frustum`        | GPU culling off, or without occlusion                                                                                                                                                 |
| `CS_DCLF_TEX_STREAM_DELAY_MS=<ms>`     | [Texture streaming](./texture-streaming.md#switches): late windows                                                                                                                    |

## Parity checks

The normal path trusts its producers and checks nothing. A check is an observer that is installed at load (`SceneRenderer/Observe/Observation.h`).
`SceneRenderer/Observe/Policy.h` names the only places where one changes the main path: with parity on, entries whose detach was missed are dropped,
and a record that names a freed slot is made harmless.

`CS_DCLF_PARITY=1` runs these:

| Check                                   | Compares                                                                                          | A fault's tag                                                                                                                                                                                                                                                                                                                 |
| --------------------------------------- | ------------------------------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Set parity (`SetParity.cpp`)            | The set of objects with what the GPU drew, read back some frames later                            | `<- SET PARITY`: drawn by nobody, drawn outside the set, or in only one of depth and colour. `<- FADE`: rejected by the fade test while the engine shows it. `<- CLAIMS`: claims and members differ. `<- WRONG CULLS`: the GPU rejected what its own query has in view. `<- LOST PLACE`: a placed object's row is empty again |
| Plain buckets (`PlainBucketParity.cpp`) | Each drawn sequence with its object's set indices and the bucket it was drawn in                  | `<- PLAIN BUCKETS`; `<- BUCKET DROP`: a draw was dropped                                                                                                                                                                                                                                                                      |
| Kept stores (`KeptChecks.cpp`)          | Records, draws, bounds and shadow builds that are kept, with ones computed again. Every 60 frames | `<- DIFFER`; `<- UNSAMPLED`: an object whose shading row nobody wrote                                                                                                                                                                                                                                                         |
| Mirror parity (`SceneMirrorParity.cpp`) | A slice of the engine's live objects with the scene mirror, every frame                           | `<- MIRROR`: a change that no hook reported                                                                                                                                                                                                                                                                                   |

Reading a log:

- `<- OK` is a pass. A line that checked nothing has no verdict.
- `<- NOTHING JUDGED` is not a pass. Set parity and the plain buckets read what the GPU-driven pipeline culled and drew. In a cell that the CPU
  pipeline draws, set parity checks only the claims and the records, and the plain buckets say `not checked, the CPU draws the view`.
- Read every report, not only the last. Each covers its own window.
- A flag that the unchanged build also shows in the same run is not yours. Anything else is, until shown otherwise.

Some differences are intended: a root that comes back into view can draw one frame with its old fade, and a change made during a frame is drawn in the
next one.

### The compatibility monitor

For players: "Watch for changes other plugins make" in the menu, or `CS_DCLF_PLAYER_PARITY=1`. It runs mirror parity's check and lists each reference
or shared material that changed with no hook seeing it (`Diagnostics/PlayerParity.cpp`). Each new one logs a line that ends in `<- OFFENDER`. A
diagnostic capture has the report as `compat.txt`. Turning the monitor on starts a new list.

The CMake option `CS_DCLF_DIAGNOSTICS` builds the monitor, mirror parity and the capture's `motion/` folder. The Release preset turns it off.

### Lines in every report

Without a parity or diagnostic switch the reports come every 18,000 frames, so a player's log stays small. Most of these need `CS_DCLF_STATS=1`:

| Line                                                            | What to expect                                                                                                                                                                                                       |
| --------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `'<name>' under '<parent>' is not drawn: <reason>`              | An object the scene refused. Nothing else draws it                                                                                                                                                                   |
| `split move: ...`                                               | A detach erased an object that an attach brought back soon after, so nobody drew it between. Must not appear in play                                                                                                 |
| `persistent draws (last frame, colour): ...`                    | Thousands of sequences in a populated cell                                                                                                                                                                           |
| `indirect draws (last frame): ... skipped: ...`                 | No `constants` and no `texture` skips                                                                                                                                                                                |
| `... pairs read constant registers no frame slot supplies`      | Must not appear: their objects are not drawn                                                                                                                                                                         |
| `... <- UNDRAWN CLAIM`                                          | Must not appear: the object is missing until the next publication                                                                                                                                                    |
| `... <- UNBUILT`, `<- UNREVISED`, `<- LATCH`, `<- EPOCH FAILED` | An epoch that was not submitted, or ran with the wrong values                                                                                                                                                        |
| `on-demand SPIR-V compile`, `on-demand pipeline build`          | Only in the first frames: something precompile missed                                                                                                                                                                |
| `colour sun test: ... without the sun's cascades`               | 0 outdoors                                                                                                                                                                                                           |
| `[Snapshot] copy group: ... engine reads outside a member`      | 0: scene work read engine memory where it may not                                                                                                                                                                    |
| `[CPU] ... DREW NOTHING`                                        | Must not appear: a CPU-recorded site drew nothing                                                                                                                                                                    |
| `... <- WRITE HOOK GAP`                                         | The scene has objects the mirror has no record of: no hook saw them attached. They can be missing or out of date until something captures them (`Scene/Coordinator/Classification.cpp`)                              |
| `... <- UNPINNED PROPERTY`                                      | A tracked geometry's shader property came without a reference to hold, so the geometry goes on without it. Report it, with the first one the line names (`HoldProperties`)                                           |
| `... <- UNPINNED FADE NODE`                                     | A node that fades with its object had no reference to hold: the object may not fade until the next capture. Harmless for a request still on its way (`AcquireFadeNode`)                                              |
| `... <- FREED MATERIAL`                                         | A hook found a material the game had already freed. It is not read, and its object is drawn once it has a new one. A few while another plugin swaps materials are harmless (`EngineAccess/Capture/SceneCapture.cpp`) |
| `... <- MASK UNHELD`                                            | A pipeline samples a shadow mask that is not this frame's: wrong shadows on its objects, for a frame after a resize (`Scene/Coordinator/SharedBindings.cpp`)                                                         |

Every other `<- NAME` in capitals, except `OK` and `SAME`, marks a count that should be 0. Search `src` for the name: the line that prints it says what it counts.

## How to validate a change

### The validation run

About a minute, with `CS_DCLF_PARITY=1` and `CS_DCLF_STATS=1`. Walk and turn, so that cells
load and LOD swaps: a still camera hides most culling faults and holes in alpha-tested surfaces, and turning alone reaches few cases. It is clean when
every flag is `<- OK` or also in the unchanged build, and nothing is reported as not drawn that should be there.

**First check that DCLF draws at all.** With nothing drawn, every store can agree and the frame rate is excellent. Look for the sequences and skips
above, and for 0 `in the set and drawn by nobody` in set parity.

Places that cover the kinds of draws: Riverwood (waterfall, mist, river), an inn (refraction, particles, candles), Dragonsreach (rooms and portals), a
dungeon, a save and a load. `coc` between cells stresses loading. Rain (`fw 10a241`), a drawn weapon in first person and a fight (blood decals) reach
other paths.

### Timing runs

- **Wait for the pipelines.** They compile in the first frames of play.
- **The game window needs the focus.** CS skips its upscaler while the window is unusable (`Upscaling::IsWindowUnusable`), which makes the run faster.
  The log must have `[Streamline] DLSS evaluate` if you compare DLSS runs.
- **Nothing else runs:** no builds, no background recording.
- **No parity and no validation layer.** The Vulkan Configurator can force the layer on for every program, and `VK_LOADER_LAYERS_DISABLE` doesn't
  override it. Check that `VkLayer_khronos_validation.dll` is not loaded.
- **Alternate the builds:** A, B, A, B. Two runs of one build can differ by more than your change.
- Compare whole frames first (`[Perf] rendered` in the log, with `CS_FRAME_RATE_LOG=1`). `CS_GPU_EVENT_TIMERS=<frames>` then times every pass ([GPU
  timers](./render-graph.md#gpu-timers-from-the-graph)). Range profilers wait for the GPU around each range, so many small passes look dearer than one
  large one ([nsight-perf.md](./nsight-perf.md)).

### The Vulkan validation layer

`CS_ORG_NATIVE_VALIDATION=1` loads it on Vulkan, and the debug layer on D3D12. Messages are `Vulkan validation:` lines in `CommunityShaders.log`. The
layer reads its own settings from the environment:

- `VK_KHRONOS_VALIDATION_VALIDATE_CORE`, `VK_KHRONOS_VALIDATION_VALIDATE_SYNC` and `VK_KHRONOS_VALIDATION_GPUAV_ENABLE`, each `=1`, turn on core,
  synchronization and GPU-assisted validation.
- On D3D12, `SARP_D3D12_GPU_VALIDATION=1` as well as `CS_ORG_NATIVE_VALIDATION=1` turns on GPU-based validation.
- It stops after 10 reports of one id, which hides how many places have the fault. `VK_KHRONOS_VALIDATION_DUPLICATE_MESSAGE_LIMIT=400` raises that.

Core validation must be clean. Check the menus, upscalers, frame generation, a resize and cell loads. Synchronization
validation doesn't check DCLF's main passes, because it doesn't see reads through descriptor heaps.

**Messages that are not ours.** They come from the vendors' SDKs:

- `VUID-VkDeviceCreateInfo-ppEnabledExtensionNames-03328`
- `VUID-VkImageMemoryBarrier-newLayout-01198`: Streamline copies inputs that are valid only at the call, and moves them to an undefined layout.
- `VUID-vkQueueSubmit2-semaphore-03868` and `VUID-vkAcquireNextImageKHR-semaphore-01779`: the semaphores of a swap chain.
- `VUID-VkGraphicsPipelineCreateInfo-pDynamicStates-00749`: FSR frame generation makes its UI pipelines with a line width of 0. It also warns of the
  format of `rw_luma_history`, and of a descriptor pool without storage buffers.

## Crash triage

### CPU crashes

- **`CommunityShaders.dmp`**, beside the game's executable, is written by a helper process, `tools/crash-dump-helper`: `MiniDumpWriteDump` inside the
  game can deadlock on the heap's lock. It is for the exception that ends the game, and is also written at once for a first fault in DXVK, `ntdll` or
  Engine Fixes, after which the process may end without calling any handler (`src/CrashDump.cpp`). Open it in WinDbg.
- **`[CRASH]` lines** in the log name the exception, module and offset. `first-chance exception` lines may be harmless: a handler can still catch
  them. Only the first 16 are logged. A fault in our own DLL is followed by its callers (`[CRASH] stack`), as module and offset.
- **`an exception ended ... on thread`** means that a plugin or the game caught a fault in one of our write hooks. The scene lacks what that hook would
  have captured. `STUCK` in a `[SimPub]` line names a thread that never let go of its numbers: the scene's lists then grow without limit.
- **A crash logger plugin** writes its own file beside the log. It may end the process before our handler runs, so there may be no dump. It labels an
  address by the nearest known symbol, which can be wrong: look at the function itself first.
- **Heap corruption** faults later, somewhere else. In DCLF look for an engine object that is read while nothing holds it, and for a last release on
  the wrong thread (`CS_DCLF_RELEASE_GUARD`).
- `CS_TEST_CRASH=<seconds>` faults a thread on purpose, to test the path. `<seconds> abort` calls `abort`, `<seconds> caught` catches a fault in ntdll first.

### Hangs

`src/HangWatchdog.cpp` watches both threads. It does nothing under a debugger. `CS_HANG_WATCHDOG=<seconds>` sets its threshold, `0` turns it off.

- **No Present for 15 s:** it writes `CommunityShaders-Hang-<time>.txt` beside the log, with every thread's stack and the stuck one first, and a
  `.dmp`. At most three a session. `[HANG]` lines give the state of the graph and the queues.
- **No game update for 5 s:** the render thread goes on showing the last scene. The log gets the main thread's stack (`the game has not updated for`),
  and no report is written.
- **`[HANG] engine lock` lines** name the thread that holds one of the engine's global locks. If that thread's stack is in none of the lock's
  functions, it left without unlocking.
- `CS_TEST_HANG=<seconds>` and `CS_TEST_MAIN_HANG=<seconds>` stop a thread on purpose.

### GPU crashes

- **Turn the crash markers on before you try again:** `DXVK_DEBUG=hang` (a name kept from DXVK; BasicRHI's markers read it). They record how far the
  GPU got. They cost speed.
- **NVIDIA:** a build with `AFTERMATH=ON` writes `gpu-crash-<time>.nv-gpudmp` beside the log, and `.nvdbg` files with the shaders' debug information.
  Nsight Graphics opens it. With `CS_DCLF_SHADER_DEBUG` it shows HLSL lines.
- **Shader hashes in a Vulkan dump** are those of modules that BasicRHI rewrote for its binding model, so no stored shader matches. Run the same build
  on the same GPU with `BASICRHI_VK_DUMP_LOWERED=<dir>` and look the hash up there. The rewrite gives the same bytes each time.
- **AMD:** [the crash dump mode](./diagnostic-capture.md#amd-and-intel-gpu-captures) of the diagnostic capture, with its warnings.

### Reproducing and bisecting

- For a fault in the first frames, start the game, leave soon after the world is there, and start it again at once.
- An intermittent fault needs many tries per variant. Run the unchanged build again at the end: a GPU fault can leave a state that outlives the process.
- `CS_DCLF_PIPELINE=cpu` tells the GPU's culling and indirect draws from the rest.

## Engine behaviour that DCLF departs from

The checks don't flag these. Where the engine's result is undefined, DCLF picks a rule that always gives the same picture.

| The engine                                                                                                                                                                                              | DCLF                                                                                   |
| ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------- |
| Hair with projected snow reads the constants of the last projected draw: `SetupGeometry` doesn't write them for hair                                                                                    | Draws such hair without the projection (`HairProjection`)                              |
| Ice and glacier meshes in the vanilla files have a plain material on a sparkling snow layer. The engine reads the sparkle's parameters past the material's end, so it is nearly always off, by accident | Uses the default of the engine's snow material                                         |
| `BSOcclusionPlane::WithinFrustumDistFirst` tests the wrong axes of a plane's rectangle. A plane outside the view can then hide everything behind it                                                     | Judges every plane first, as the engine's actor cull does (`PortalViews::PlaneJudged`) |
| `RenderShadowmap` binds its target only for a view that clears. A point light's second half draws into the first one's slice                                                                            | Predicts the same targets (`ShadowViews::PredictTargets`)                              |
| Occlusion maps are culled without `cameraRelatedUpdates`, so roots that faded out are missing from them                                                                                                 | The same rule (`kCullFadeOnVisible`)                                                   |
| Statics can use tree models, but only tree forms have the sway's scale                                                                                                                                  | Animates only what the engine's tree manager would (`TreeStaticOfNode`)                |

**In CommonLibSSE-NG:** members declared after a base whose size differs per runtime are at the wrong offset in a build for several runtimes, so DCLF
reads them at the engine's own offsets (`Engine::ReadSwitch`, `BillboardFaceMode`). `NiTArray::size()` counts only entries that are not null: loop to
`free_idx()`.
