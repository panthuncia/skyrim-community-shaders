# rel-hang: the driver-side reset hang and attaches inside a hold

Lead rel-hang, branch `rel/hang` (from org_integration 44aa8dcd9), stage `rel-hang`. Dev-Fast throughout. RTX 5080, NVIDIA
driver 621.40. Submodule branches `rel/hang` in ORG and BasicRHI. Handoff section 7 items 1 and 2 (decisions 264, 265, 267).

Status:
- Item 2 (attach inside a hold): **fixed by construction** (ORG `7254884`), with a unit test.
- Item 1 (driver-side reset hang): **no CS/ORG/BasicRHI ordering violation found; not reproduced in 13 runs of its kind (under load).** The teardown
  lead does not hold for both samples; a stronger correlation is the render ownership change (section 1.3). New diagnostics
  name the stuck reset's list and its last submission next time. An NVIDIA report draft is in section 4.

## 1. Item 1: what the code and the samples say

### 1.1 What a teardown destroys

`RetiredGraphTeardown` (ORG `GraphHost.cpp`) now logs the Vulkan driver calls made while it runs, on every thread
(`rhi::vulkan::GetDriverCallCounts`, BasicRHI). Over 35 teardowns of a graph-switches run (`a-gs1`), each 0.5-19 ms:

- Destroyed by the teardown: **command buffers freed** (0-198 per teardown, the retired graph's own lists), a few buffers or
  images and memory frees (0-17). **Never** a pipeline, query pool, descriptor pool, command pool or semaphore.
- Overlapping, on other threads: 1-94 command buffer resets per teardown.

So a teardown does not destroy the objects the brief suspected (pipelines, query pools, descriptor objects); buffers and
images go through `DeletionManager` anyway, which retires them all the time. What it does in bulk is free command buffers.

Every free is legal: a graph's pairs free their lists through `CommandAllocatorShard::Orphan`, which frees only under the
shard's claim (`TryClaim`) and otherwise hands the list to the shard's next claimant. The other threads reset lists in other
shards (other VkCommandPools). Vulkan needs no ordering between a free in one pool and a reset in another, and none between
destroying an object and resetting a non-pending command buffer that named it (the buffer just becomes invalid). The frees
are of lists whose last submissions completed (`retired.done.Reached()` before release; post-hang2's free-while-pending check
never fired).

### 1.2 The other candidates, checked in code

- Destroying objects an idle list still names: legal (see above), and a teardown destroys almost nothing such a list names.
  Resources go through `DeletionManager` (frontier-retired, on whatever thread retires), pipelines through OMS's registry and
  `DeviceTable` (`MarkForDelete`).
- Pool or allocator teardown racing a reset: GraphHost graphs register the three primary queues with shared timelines
  (`QueueRegistry::Register(..., SharedQueueTimeline)`), so every slot uses the device's shared pool (`SharedPoolFor`), which
  a graph never destroys (`QueueRegistry::ShutdownTaskWorkers` skips shared pools). No graph owns a queue in native (no
  `AutoGraphics/Compute/Copy` queue in any log), so no `d_destroyQueue` or progress semaphore destroy at a teardown.
- A list reset with another allocator than its own (`cl_reset` frees the buffer from the old pool then): never happens. Every
  `CommandListPool` swap moves list and shard together.
- DCLF's DGC preprocess state lists (`PreprocessStates`, one VkCommandPool for all leases): the spec makes
  `stateCommandBuffer` externally synchronized; the lists are recorded by one thread at a time (one main colour pass per
  frame, recorded within one RecordFrame), and `preprocessMain` survives rebuilds (`Resources.cpp` copies it to the next
  generation), so a teardown never frees it. post-hang2's validation run with thread safety logged nothing.

Conclusion (decided by the agent, to confirm, RH-a): there is no ordering problem on CS's side to fix. Retiring a graph only
after every list that recorded it was reset would need per-graph tracking in the shared pool and an eager reset of idle
lists; it would order two operations the spec leaves unordered, on a guess, and the teardown is not even near one of the two
samples (next section). Not done.

### 1.3 The samples again: the ownership change, not the teardown

post-hang2 said both hangs began 0.1-0.2 s after a teardown. Re-reading the logs:

- Sample 1 (`1128-110151-...-menu-scenes`): the last teardown ended at 11:02:36.538. Frames kept presenting until 40.6 (the
  `[FGTEST]` line at 40.438 reports 74 fps; the host thread logged recordings until 39.676). At **11:02:40.603** the game
  thread took render ownership for the InventoryMenu frame ("render ownership: ... change 7"), and the watchdog's "has not
  presented for 15.2 s" at 55.977 puts the last present at about 40.78. The hang began in the first frame after the
  ownership change, 4 s after the last teardown.
- Sample 2 (`1128-124854-...-land-cocs`): the teardown (epochs 18 = post, 11 = pre-depth; 2 graphs, 7 ms) ended at
  12:50:19.710. At **12:50:19.744** the render thread took ownership back after the load hold (change 12); the watchdog's 15.7 s
  at 35.476 puts the last present at about 19.78. Again the first frame after an ownership change; the teardown was 35 ms before.

So the one thing both have in common is the render ownership change just before (`FrameAnchors::ClaimRenderOwnership`:
`DrainSubmissions("render ownership moved")`, then `MoveOwnerThread`). A run has 10-60 of them (menus, loads) among
thousands of frames, so two hangs both in the frame after one is unlikely to be chance, though hangs may simply cluster
at transitions, where loads, attaches and resizes all happen too. Neither stuck thread is the owner: sample 1 is the
submission thread (`RunSubmitThread -> FinishTicket -> SubmitPersistentTicket -> RecordInline -> CommandListPool::Begin`),
sample 2 a CS worker recording for the host thread's revision copy (`RecordFrame -> RecordPreparedRhiExecutionBatch ->
BeginGroup -> Begin`). I found nothing in the ownership change that touches command lists: it drains the submission queue
and moves the owner-thread checks (GraphHost, upload service).

### 1.4 Diagnostics added for the next occurrence

- Hang report (BasicRHI `DumpCrashDiagnostics`, called by the watchdog): every `vkResetCommandBuffer` that has run 1 s or more
  is named with its thread, its list and the submission the list last ran in (queue, progress value, the queue's completed
  value), and that submission's log entry with its waits and signals (`VkLogLongResets`). Each thread has a slot written only
  by that thread around the driver call; the report reads them without a lock. This tells whether the driver still waits for
  a submission ORG considers complete, and which one.
- Teardown lines: "GraphHost: during that teardown (N ms): resets, frees, destroys..." after each "replaced graph(s) torn
  down" line.
- Both log only (as PH-c / PH2-a: the hang is rare, so always on). Cost: two relaxed stores and a clock read per reset; one
  atomic add per counted driver call.

How to read the next occurrence: find the "has been in vkResetCommandBuffer" line. If its last submission is "completed" with
all waits reached, the driver's tracker is stuck on a finished submission: report to NVIDIA with the dump. If it is pending
with a wait "NO SIGNAL SUBMITTED", a producer never signalled: that is ours. Then check the ownership-change and teardown
lines just before the last present.

## 2. Item 2: attaches inside a hold (ORG 7254884)

`StageEpochGraph` (holding branch: attached at once), `AttachEpochGraph` and `AttachStagedEpochGraphs` (holding branch: swap in
place) could be called inside a hold of the host's thread, from code a build or an attach runs on the owner thread (an
extension factory during an inline rebuild, a pass's Setup during `FinishSharedSetup`). The hold's Detach named other
instances, so the host's thread kept the old generation and went on recording on the retired graph.

Fix: forbidden by construction. All three call `CheckNotHolding` first, which throws `std::logic_error` when
`m_async->holding`; the swap-in-place branches are gone, so with async epochs every attach goes through
`ReplaceAsyncInstances` (detach, swap, `attachAtRelease`). No flow calls them inside a hold (the only internal caller of
`AttachEpochGraph` is `StageEpochGraph` when the epoch has no graph). `DropStagedEpochGraphs` inside a hold stays allowed: it
only clears the staged view while the host's thread holds still. Decided by the agent, to confirm (RH-b): a throw rather
than making the nested path detach late, since no flow needs it and a late detach would add a second detach path to the
host thread's loop.

Test: the "built" case of `OpenRenderGraphPersistentVulkanHostTests` adds step 4: an extension whose factory, when it runs on
the owner thread, tries all three attaches; `BuildIfRequested` rebuilds the epoch inside a hold; all three must throw and the
rebuild itself must attach. Rebuild count 2 -> 4 (this rebuild and the one after removing the extension). On the old code the staged-set attach inside
the hold returns a NotStaged refusal and the other two attach, so the step fails there.

ORG tests (standalone Debug build, `VK_LOADER_LAYERS_DISABLE=*nsight*`): all 31 `OpenRenderGraphPersistentVulkanHostTests`
cases pass, Built and BuiltOpen included (Leases* and the rest too this time).

## 3. Runs (stage rel-hang)

"Burn" is post-collapse's `burn.py` with 15 workers for 300-420 s, started with the run; other leads' builds loaded the
machine in most other runs too (cs-test reports 12-36 s, up to 13-14.5 of 16 CPUs, in each run's world phase).

| Label | Config | Load | Result |
|---|---|---|---|
| a-gs1 | native-vulkan+graph-switches | other builds | passed |
| b-ms1 | native-vulkan+menu-scenes | other builds + the ORG test configure | passed |
| b-lc1 | native-vulkan+land-cocs | burn | passed |
| b-gs2 | native-vulkan+graph-switches | burn | passed |
| b-ms2 | native-vulkan+menu-scenes | burn | passed |
| b-lc2 | native-vulkan+land-cocs | burn (tail) + ORG test build | passed |
| b-ui1 | native-vulkan+ui-menus | burn | passed |
| c-native-vulkan-quick | native-vulkan+quick | ORG test build | passed |
| c-native-d3d12-quick | native-d3d12-quick | ORG test build | passed |
| c-guest-quick | guest+quick | ORG test build | passed |
| d-ms3, d-ms4 | native-vulkan+menu-scenes | ORG test build | passed 2 |
| d-lc3 | native-vulkan+land-cocs | ORG test build | passed |
| d-gs3 | native-vulkan+graph-switches | ORG test build | passed |
| e-ms5 | native-vulkan+menu-scenes | burn + ORG test build | passed |
| e-lc4 | native-vulkan+land-cocs | burn + ORG test build | passed |

13 runs of the hang's kind (5 menu-scenes, 4 land-cocs, 3 graph-switches, 1 ui-menus), no hang, no critical line, and in
every Vulkan run only the four known "still recording at its reset" lines at startup (DCLF's preprocess lists). Across all
runs, 434 teardowns overlapped 15,476 resets on other threads and freed 14,780 command buffers; none destroyed a pipeline,
query pool, descriptor pool or semaphore. Command pools were destroyed only in guest (external clients' pools, 3-36 per
teardown in 6 of guest+quick's teardowns). With post-hang's and post-hang2's, that is 34 clean runs of these configs
across the three rounds: at a true rate of 1 in 20 that happens about 1 time in 6.

Skipped: `update-cap30`/`update-cap240`/`native-vulkan+cadence-drop-cells` (no cross-thread change: the new code only logs,
and item 2's path is never taken).

## 4. NVIDIA report draft

Title: vkResetCommandBuffer spins forever on a command buffer whose last submission completed (RTX 5080, 621.40)

- GPU RTX 5080, driver 621.40, Windows 11 Pro 26300 (insider build), Vulkan 1.4, timeline semaphores, `vkQueueSubmit2`,
  VK_EXT_device_generated_commands (explicit preprocess) in use; no secondary command buffers on this path.
- Rate: about 1 run in 20 of a 3-7 minute automated session; seen twice. Not reproduced in 34 later runs of the same tests.
- Symptom: one application thread spins in `vkResetCommandBuffer` (stack: `nvoglv64!vkGetInstanceProcAddr+0xb631a ->
  +0xb65b7 -> +0x12f99b -> KERNELBASE!SwitchToThread`) for 15 s or more, until our watchdog kills the process. A driver
  thread (`nvoglv64!DrvValidateVersion+0xe178 -> vkGetInstanceProcAddr+0x13084f -> +0xf5e49 -> DrvValidateVersion+0xbf9e`)
  polls the same tracker object for the whole time and never sees it complete.
- At that moment every queue is idle: each queue's progress timeline reads submitted == completed (for example 69296/69296,
  245/245, 30908/30908), every crash-marker list reads "command list end", and no submission waits on an unsignalled value.
  The command buffer is not pending by our tracking (its last submission's signal was reached), not recording (we end a
  recording buffer before resetting it since NVIDIA's Mesa MR 27220 guidance), and its pool is externally synchronized (one
  claim per VkCommandPool, validated with the thread-safety layer).
- Pattern around it: several threads reset command buffers from different VkCommandPools of one queue family
  (`RESET_COMMAND_BUFFER_BIT` pools, per-buffer resets) while another thread frees up to ~200 command buffers from those pools
  (each under its pool's claim) and destroys a few buffers and images; command buffers are reset shortly after their
  submission's timeline value is reached (sometimes before the queue's other signal of the same batch reads complete). Both
  hangs began in the first frame after the application moved its rendering to another thread.
- Attachments to offer: the two minidumps (`CommunityShaders-Hang-20261128-110255.dmp`, `-125035.dmp`, in
  `C:\Modding\CS-AB\runs\1128-110151-...` and `1128-124854-...`), full stack text, and the next occurrence's report with the
  stuck buffer's last submission (section 1.4).

## 5. Commits

| Repo | Commit | What |
|---|---|---|
| BasicRHI (`rel/hang`) | dec3bd0 | feat(vulkan): report long resets and count calls |
| ORG (`rel/hang`) | 5872797 | feat(host): log driver calls during a teardown |
| ORG (`rel/hang`) | 7254884 | fix(host): no attach inside a hold (+ the Built test step) |
| CS (`rel/hang`) | next commits | submodule pointers; this file |

## 6. Decisions to confirm

- RH-a. No structural change for item 1: no ordering violation was found and the teardown is not common to both samples.
- RH-b. Attaches inside a hold throw (forbidden), rather than detaching late.
- RH-c. The long-reset report and the driver call counts are always on (log only), as PH-c.

## 7. Open items

- The hang. On the next occurrence, read section 1.4's lines; if the stuck buffer's last submission is complete, send section
  4 with the dumps.
- The ownership-change correlation is two samples; a targeted stress (many ownership changes under load, e.g. a menu
  open/close loop) is the next repro attempt if it matters before NVIDIA answers.
