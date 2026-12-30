# Crashes, hangs and lost devices

What each kind of failure leaves behind, and what to turn on before you try again. [debugging.md](./debugging.md) is the page for everything else.

**First copy the log folder** (`Documents\My Games\Skyrim Special Edition\SKSE`): the next start writes a new log.

| You have                         | Look at                                                                                           |
| -------------------------------- | ------------------------------------------------------------------------------------------------- |
| A crash                          | The `[CRASH]` lines, the crash logger's file, `CommunityShaders.dmp`: [CPU crashes](#cpu-crashes) |
| A hang                           | `CommunityShaders-Hang-<time>.txt`, the stuck thread first: [Hangs](#hangs)                       |
| A lost device                    | The last errors in `CommunityShaders.log`, then [GPU crashes](#gpu-crashes)                       |
| A message box that ends the game | It names the rule that was broken. These stops are deliberate.                                    |

## CPU crashes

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

## Hangs

`src/HangWatchdog.cpp` watches both threads. It does nothing under a debugger. `CS_HANG_WATCHDOG=<seconds>` sets its threshold, `0` turns its reports off.

- **No Present for 15 s:** it writes `CommunityShaders-Hang-<time>.txt` beside the log, with every thread's stack and the stuck one first, and a
  `.dmp`. At most three a session. `[HANG]` lines give the state of the graph and the queues.
- **No game update for 5 s:** the render thread goes on showing the last scene. The log gets the main thread's stack (`the game has not updated for`),
  and no report is written.
- **`[HANG] engine lock` lines** name the thread that holds one of the engine's global locks. If that thread's stack is in none of the lock's
  functions, it left without unlocking.
- The test command `hang` with `main` or `render` stops a thread on purpose.

## GPU crashes

- **Turn the crash markers on before you try again:** `DXVK_DEBUG=hang` (a name kept from DXVK; BasicRHI's markers read it). They record how far the
  GPU got, and without them the loss says nothing. They cost speed. Then do the same with [the validation layer](#the-validation-layers).
- **NVIDIA:** a build with `AFTERMATH=ON` writes `gpu-crash-<time>.nv-gpudmp` beside the log, and `.nvdbg` files with the shaders' debug information.
  Nsight Graphics opens it. With `CS_DCLF_SHADER_DEBUG` it shows HLSL lines.
- **Shader hashes in a Vulkan dump** are those of modules that BasicRHI rewrote for its binding model, so no stored shader matches. Run the same build
  on the same GPU with `BASICRHI_VK_DUMP_LOWERED=<dir>` and look the hash up there. The rewrite gives the same bytes each time.
- **AMD:** [the crash dump mode](./diagnostic-capture.md#amd-and-intel-gpu-captures) of the diagnostic capture. Leave the menu's "Crash dump (RGD)" mode off unless
  you need it: it can freeze or crash the game at start.

### Memory used after it was freed

- The GPU memory ledger names memory that was reused or freed while the GPU still used it. `ORG_GPU_LEDGER=2`
  turns all of it on, and its findings are `[GPULEDGER]` lines; a device loss or a GPU stall also leaves `GpuLedger-<n>.json` beside
  the log. It is only in builds with `CS_GPU_LEDGER` (Dev-Fast and debug builds). For a fault that needs full speed, compare
  with `ORG_GPU_LEDGER=1` and `0`. `extern/OpenRenderGraph/docs/gpu-memory-ledger.md` describes the checks and the report.
- `ORG_GPU_LEDGER_HANDLES=1` (with `ORG_GPU_LEDGER=2`) also checks the textures and buffers that passes read through descriptors. Use it for a page fault or
  a lost device after textures were replaced (a resize, an upscaler change), and for garbage that looks like another texture. `[GPULEDGER] handle of a dead
resource` names the pass, the binding and the slot: a kept list was not recorded again when its texture went.
- If it finds nothing and a freed texture is still read, the index didn't come from a pass's declared views, or the shader didn't use the index that we gave it.
  The second is a known fault of NVIDIA's D3D12 driver, with a workaround (`ORG_NV_STABLE_SLOTS`):
  [how to tell](./driver-traps.md#replaced-shaders-old-descriptor-indices).
- `ORG_RELOCATION_POISON=1` and `BASICRHI_VK_VIEW_REF_POISON=1` turn late reads of freed memory into visible faults.

When our own side is ruled out, compare the picture with the [driver traps](./driver-traps.md).

## The validation layers

`CS_ORG_NATIVE_VALIDATION=1` loads the Khronos validation layer on Vulkan, and the debug layer on D3D12. Messages are `Vulkan validation:` lines in `CommunityShaders.log`. The
layer reads its own settings from the environment:

- `VK_KHRONOS_VALIDATION_VALIDATE_CORE`, `VK_KHRONOS_VALIDATION_VALIDATE_SYNC` and `VK_KHRONOS_VALIDATION_GPUAV_ENABLE`, each `=1`, turn on core,
  synchronization and GPU-assisted validation.
- On D3D12, `SARP_D3D12_GPU_VALIDATION=1` as well as `CS_ORG_NATIVE_VALIDATION=1` turns on GPU-based validation.
- The Vulkan layer stops after 10 reports of one id, which hides how many places have the fault. `VK_KHRONOS_VALIDATION_DUPLICATE_MESSAGE_LIMIT=400` raises that.

Core validation must be clean. Check the menus, upscalers, frame generation, a resize and cell loads. Synchronization
validation doesn't check DCLF's main passes, because it doesn't see reads through descriptor heaps.

**Messages that are not ours.** They come from the vendors' SDKs:

- `VUID-VkDeviceCreateInfo-ppEnabledExtensionNames-03328`
- `VUID-VkImageMemoryBarrier-newLayout-01198`: Streamline copies inputs that are valid only at the call, and moves them to an undefined layout.
- `VUID-vkQueueSubmit2-semaphore-03868` and `VUID-vkAcquireNextImageKHR-semaphore-01779`: the semaphores of a swap chain.
- `VUID-VkGraphicsPipelineCreateInfo-pDynamicStates-00749`: FSR frame generation makes its UI pipelines with a line width of 0. It also warns of the
  format of `rw_luma_history`, and of a descriptor pool without storage buffers.

## Reproducing and bisecting

- For a fault in the first frames, start the game, leave soon after the world is there, and start it again at once.
- An intermittent fault needs many tries per variant. At one loss in twenty, 14 clean tries are a coin toss and about 60 are 95 % sure. Run the
  unfixed build again at the end, to show that it still fails: a GPU fault can leave a state that outlives the process.
- `CS_DCLF_PIPELINE=cpu` tells the GPU's culling and indirect draws from the rest.
- If the render graph itself is suspected, reproduce it in OpenRenderGraph's own tests, without the game.
