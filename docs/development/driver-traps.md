# Driver traps

Faults of the graphics drivers that decide how the renderer is built. The code is right by the API's rules without these precautions, so nothing in a
specification, and mostly no validation layer, tells you that you need them. Read the table before you change how lists, descriptors, images or memory
are made, submitted or freed.

Traps in how a driver compiles a shader are in [Shader rules](./shader-rules.md), because they decide how to write HLSL. The start is
[the equality miscompile](./shader-rules.md#early-exits-the-amd-rdna2-equality-miscompile) and [driver behaviour](./shader-rules.md#driver-behaviour).

| Trap                                                                                  | Driver         | What you see                                      | Rule                                                               |
| ------------------------------------------------------------------------------------- | -------------- | ------------------------------------------------- | ------------------------------------------------------------------ |
| [An image made and destroyed at once](#an-image-made-and-destroyed-at-once)           | NVIDIA, Vulkan | Device lost, page fault in freed driver memory    | Never create an image only to ask about it                         |
| [Shader versions with old constants](#replaced-shaders-old-descriptor-indices)        | NVIDIA, D3D12  | Device lost after a resize or quality change      | Textures made again for a new size keep their descriptor slots     |
| [Repeated lists behind other lists](#replaced-shaders-lists-that-run-again)           | NVIDIA, D3D12  | Graphics queue stops, GPU idle, no device removal | Submit through BasicRHI, which splits the calls                    |
| [A handle held through a long shader](#a-descriptor-index-held-through-a-long-shader) | NVIDIA, D3D12  | Page fault at a sample whose inputs are all right | Read the index again where it is used, in the shader that shows it |
| [Stale reads after a buffer barrier](#stale-reads-after-a-buffer-barrier)             | NVIDIA, Vulkan | A read one frame old behind a correct barrier     | Barriers come from the graph and BasicRHI, not from your own code  |
| [Large push data tokens](#large-push-data-in-generated-commands)                      | NVIDIA, Vulkan | Device lost, page faults without an address       | At most 16 bytes per token                                         |
| [Dropped index buffer binds](#binds-dropped-after-secondary-lists)                    | AMD, Vulkan    | A draw reads another draw's index buffer          | Bind the placeholders after secondary lists                        |
| [Frees that block recording](#memory-frees-that-block-other-threads)                  | NVIDIA         | Stutter on every thread that records              | Queue frees; place streamed textures in shared blocks              |
| [Memory use cut off at the budget](#memory-use-that-stops-at-the-budget)              | AMD, Windows   | The card looks exactly full, never overfull       | Never work out free memory from the driver's use figure alone      |

## Two things drivers do behind your back

Most of these traps come from one of two habits.

**The driver does work later than the call that caused it.** A create or a free can leave GPU work or memory changes behind, which run with a later
submission or on the driver's own thread. An object that is gone for us may still be in use by the driver.

**The driver replaces shaders while the game runs.** It profiles pipelines, compiles better versions on idle CPU cores and swaps them in. On D3D12 this is
documented (`ID3D12Device6::SetBackgroundProcessingMode`), and a version may have the values of root constants built in. A fault from it comes and goes with the
CPU load, because the driver compiles only when cores are idle. A game can't switch it off for players: Windows allows that only in developer mode.

## An image made and destroyed at once

**What the driver does.** `vkCreateImage` leaves GPU work behind, which NVIDIA's driver submits itself, ahead of a later `vkQueueSubmit`. Destroying the image
does not take that work back. If Windows asks the driver for memory in between, the driver frees the memory chunk that the image's data lived in. The work then
writes to unmapped memory and the device is lost. It takes a nearly full card, so it shows in heavy scenes and at loads.

**Rule.** Never create an image to learn something from it. Ask with `vkGetDeviceImageMemoryRequirements`. BasicRHI does so for the size queries of
`GetResourceAllocationInfo` and of shared textures (`VkImageMemoryNeeds` in `extern/BasicRHI/rhi_vulkan.cpp`), and makes an image only on a driver without
`maintenance4`.

**The same goes for real images.** Don't destroy an image before the GPU has finished a submission that was made after the image. Decide whether a texture fits, and
whether anything still wants it, before you create it.

**How to tell.** The fault address lies in no resource of ours. `VK_EXT_device_memory_report` shows a chunk that was made inside `vkCreateImage` and freed shortly
before the loss, at that address. BasicRHI logs the driver's last allocations and frees when a device is lost.

## Replaced shaders: old descriptor indices

**What the driver does.** Shaders get textures as descriptor indices in root constants. NVIDIA's D3D12 driver makes versions of a shader with the constants'
values built in. After a size change our lists push the new textures' indices, and the driver can still run a version with the old ones. The shader
then reads a destroyed texture and the device is lost. In a build with `CS_GPU_LEDGER`, `ORG_GPU_LEDGER=2` with `ORG_GPU_LEDGER_HANDLES=1` shows the
pushed words in the device loss report: only new indices, and a fault on an old texture.

**The workaround**, only on NVIDIA with D3D12 (`OpenRenderGraph/DriverWorkarounds.h`): a revision that changes the display or render size makes its
new textures and buffers in the descriptor slots of the ones they replace. An index that is built in then names the new texture. The slots may only be
written while nothing reads them, so the adoption waits until the GPU has finished (`WriteKeptSlots` in `src/RenderGraph/Frame/RevisionAdopt.cpp`).
That is one long frame per size change. The frame placement that follows from the size change does the same. The log line is
`NVIDIA D3D12 driver workaround`.

**What it does not cover:** slots that change for another reason, such as a transient made per registration, streamed textures or a growing buffer. So
declare a transient of the render size with `DeclareTexture2D` and a Transient lifetime, not per registration, when its memory goes away after a size
change.

**Rule.** The workaround is no cover for a stale index of ours. The ledger compares the resource a slot names, not the slot's number, so it still
finds a list that should have been recorded again.

**Testing a later driver.** Run with `ORG_NV_STABLE_SLOTS=0` and change the upscaler's quality many times while other programs load the CPU. If the
device survives a long series, the workaround can go. Its header says what depends on it.

## Replaced shaders: lists that run again

**What the driver does.** D3D12 lets a closed command list run again, in any `ExecuteCommandLists` call. NVIDIA's driver stops the queue for good when all of
these meet:

- a list runs again,
- in one call with other lists,
- behind another list than the last time,
- after the driver has swapped in a pipeline that it compiled again in the background.

The queue then waits at the first command of that list. The GPU is idle and the device is not removed, so it looks like a missing signal of ours.

**The workaround**, only on NVIDIA: BasicRHI begins a new call at such a list (`Dx12StartsNewCall` in `extern/BasicRHI/rhi_dx12.cpp`). One call per list
would be simpler, but it costs far more CPU time.

**Rule.** The graph keeps recordings and submits them again, so this pattern is the normal case here. Every list must go through BasicRHI's submit. Code that
calls `ExecuteCommandLists` itself, such as a library that is handed our queue, must not be given kept lists.

**How to tell.** Run with `BASICRHI_DX12_BACKGROUND_WORK=0`, in Windows developer mode. The log line `background pipeline work off` must show the result
`0x00000000`. If a hang stays, replaced shaders are not its cause.

**Testing a later driver.** Run with `BASICRHI_DX12_SPLIT_CALLS=0` on an idle CPU, where the driver compiles most.

## A descriptor index held through a long shader

**What happens.** In the clouds' ambient light shader, two descriptor indices loaded at the start of the shader gave a wrong texture address at a sample far below, on
NVIDIA with D3D12. The table, the descriptors and the textures were all right. Reading the indices again at the sample stopped it. That the driver's compiled
code loses the value is inferred: nobody has read the machine code. It also happens with background compilation off, so it is not a replaced shader.

**It is not a cure for every cloud shader.** The volcanic storm's shadow march (`renderShadowVolume` with `VOLCANIC_STORMS_ONLY`) loses the device in the same way, at a
sample of a lookup table that is alive, and a fresh read of the index there does not stop it. The faulting address is the base of a streamed texture that was
just freed. The cause is unknown.

**Rule.** Don't add such reads as a precaution. When a page fault stays at one sample and every input is proven right, try a fresh read of the index there, and
prove it with many runs. The example is
`CirrusDensity` in `features/Physical Sky/Shaders/PhysicalSky/Volumetrics.cs.hlsl`. It needs the handle table as a raw buffer, so its programs stay
out of `ReadsConstantTable` (`VolumetricCloudsPassesInternal.h`).

## Stale reads after a buffer barrier

**What the driver does.** Shaders read buffers through the descriptor heap. On NVIDIA's Vulkan driver, a buffer barrier to shader reads alone can leave those
reads returning data from before the barrier. A pass then sees the values of a frame earlier, only sometimes, behind a barrier that every tool calls correct.

**The workaround:** BasicRHI adds memory reads to every buffer barrier to shader reads. Image barriers are unchanged, because the fault has not been seen there.

**Rule.** Declare what a pass reads and writes and let the graph make the barriers ([org-passes.md](./org-passes.md)). If a read is one frame old behind a correct-looking
barrier on a path that doesn't go through BasicRHI, suspect this first.

## Large push data in generated commands

**What the driver does.** With `VK_EXT_device_generated_commands` and the descriptor heap, one push data token of more than 16 bytes loses the device. The page
faults have no address and mostly no active shader, and they get more likely with the number of commands. No limit in the API gives this bound.

**The workaround:** BasicRHI splits a larger constant argument into tokens of 16 bytes (`kMaxPushDataTokenBytes`). Keep the data per indirect draw small anyway: AMD's
D3D12 driver is slow with root constants in indirect draws, which is why draws take their number from the first instance where they can.

## Binds dropped after secondary lists

**What the driver does.** Vulkan leaves a primary list's bindings undefined after `vkCmdExecuteCommands`. AMD's Windows driver remembers the vertex and index buffers from before
it. When the primary binds the same buffer again, the driver drops the call as a repeat, and the next draw reads the buffer that a secondary list bound.

**The workaround:** BasicRHI binds a placeholder buffer first (`VkBindPlaceholderInputBuffers`), so the next real bind differs.

**Rule.** Code that records into a primary list after secondary ones without BasicRHI needs the same.

## Memory frees that block other threads

**What the driver does.** On NVIDIA, a memory free holds a lock that command recording needs, on every thread. A free of a large block can take milliseconds.

**What we do.** BasicRHI queues the frees, and the render thread runs them inside its own waits (`src/RenderGraph/Native/FreeSlice.h`). Textures that streaming makes and
drops share larger blocks (`NativeState::MakePlacedImage`), so that most of them free no driver memory.

**Rule.** Nothing on a frame's path frees driver memory. A free can also wait for the GPU inside Windows, which is a deadlock on the wrong thread:
[driver frees on a thread the GPU waits for](./render-graph.md#hazard-driver-frees-on-a-thread-the-gpu-waits-for).

## Memory use that stops at the budget

**What the driver does.** AMD's Windows driver reports at most the budget as the use of its local memory. A card that is over its budget looks exactly full.

**Rule.** Treat use at the budget as "at least this much". Take our own share from the allocator, and see
[Texture streaming](./texture-streaming.md) for how the target is worked out.

## Adding a trap

Add one when a driver's behaviour, and not our own fault, decides how code must be built. First rule ourselves out: the validation layers, the memory ledger and
[the checks for a lost device](./crashes.md).

- Say what the driver does, the rule that follows, how to recognise it, and the switch or test that shows whether a later driver still does it.
- Say what is proven and what is inferred.
- Put the workaround in BasicRHI, or in `OpenRenderGraph/DriverWorkarounds.h` when it needs the graph, and limit it to the driver that needs it.
- Note the driver version at the workaround in the code, not here.
