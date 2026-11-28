# post-hang: the menu-scenes host hang

Lead post-hang, branch `post/hang` (from org_integration 86ae217b2, with the interim render wait deleted and post-race
merged). Stage `post-hang`. Dev-Fast throughout. RTX 5080.

Status: **not reproduced in 19 runs (11 menu-scenes); diagnostics added that name the stuck submission next time.** The root cause is not
proven. The dump puts the stall inside the NVIDIA driver, not in a lost host message.

## 1. What the dump shows

Run `1128-110151-dir-native-vulkan-menu-scenes-dir-nowait-native-vulkan+menu-scenes` (hang report and minidump).

The chain, from the game thread down:
- Game thread 156632 (render owner since change 7, the InventoryMenu frame on Main::DrawFrame) waits in
  `GraphHost::Async::WaitTicket` for a shadow epoch's ticket. It posted its message (written 7436, read 7435).
- The host thread 138504 never reads it. It is in `AdvanceRecordingRequests -> PreparePersistentTicket ->
  SynchronousAdmission::PrepareFrame`, blocked on the persistent sequencer mutex (`m_sequencer->mutex`).
- The submission thread 154452 holds the sequencer (`SubmitPersistentTicket` holds it until the ticket is submitted and
  committed). It is recording an inline late batch (`PreparedRhiExecutionBatch::RecordInline -> CommandListPool::Begin ->
  ResetClaimed -> cl_reset`), stuck in `vkResetCommandBuffer`.
- Inside the driver it spins: `SwitchToThread` in a loop while a byte flag on the command buffer's driver tracker is set.
  Its CPU time in the dump is 11.2 s user and 8.5 s kernel, so it spun for the whole 15 s.
- A driver thread (137220) works on the same tracker object (same address in its frames). It is a completion poller: it
  takes the tracker from a time-ordered heap, asks whether the command buffer's submission completed, and puts it back
  when not. It used 18.5 s of CPU, so it polled the whole time and never saw completion.
- The GPU is idle. All host timelines are complete (t10 63563/63563, t11 410/410). Every crash-marker list reads idle;
  the graphics queue's checkpoints end at "command list end". The copy uploader is idle with nothing queued. Every
  CS worker is idle. The native render thread is parked in its Loop's wait.

So no message was lost and no wake was missed. The host thread waits for the sequencer, the sequencer holder waits for
the driver, and the driver believes the command buffer's last submission has not completed, although the GPU is idle
and every signal ORG tracks is reached. The minidump has no heap memory, so the tracker's entries (7 of them) cannot be
read.

Two explanations fit, and the dump cannot tell them apart:
1. A submission with that command buffer waits for a value nobody signals (a wait before signal that never resolves),
   and ORG reset the list believing it done. Then the waiting submission's signals are not host timelines.
2. The driver's tracker for an already completed submission never resolves (a driver-side lag or corruption, for
   example a semaphore it watches destroyed and its object reused, or a timeline signalled below an earlier value).

What I ruled out:
- The removed `WaitForLastRender` (decision 229) ran only on the render thread (a thread_local point). The stuck frame is
  the game thread's. Removing it lets render-thread frames overlap more, so more lists are in flight at a park, which can
  change timing, but nothing it waited for is part of this chain.
- A missed wake or a ticket sent to the wrong thread's stream: the host thread is not asleep; it is blocked on a mutex.
- Ownership changes: nothing in the chain is thread-owned. The render thread holds nothing.
- The copy-queue stall class (copy-queue-sealed-stall): the copy uploader is idle and no 10 s wait warning was logged.

## 2. What ORG does at reset time (found while checking)

Passing runs show that ORG resets lists a moment before the queue's progress semaphore reads complete: the uploader
(`CopyQueueUploadService::FinishBatch`) and the external client (`ExternalClient::RetireLocked`) recycle a list as soon as
their own timeline reads reached, and the same submission's other semaphore (BasicRHI's queue progress) can still read one
lower. A batch's semaphores are updated one after another. This is valid by the spec (a reached signal means the batch
completed), and on NVIDIA the reset then waits briefly for the driver's poller. In the hang that wait never ended.

## 3. Diagnostics added (BasicRHI, branch `post/hang`)

- Every queue keeps a log of its last 64 submissions: the progress value each signals, the thread, list count, waits and
  signals (`VulkanSubmitLog`, written under `timelinesMutex`). The present relay is logged too.
- Every command list remembers its last submission's queue and progress value.
- A reset, or a new submission, of a list whose last submission has not completed is logged at critical level with the
  queue's pending submissions. Any reached signal of that submission counts as completed (the update-order race above).
- A timeline signal at or below the timeline's last submitted signal is logged at critical level.
- The hang report (`rhi::vulkan::DumpCrashDiagnostics`, called by the hang watchdog) now logs each queue's progress
  (submitted, completed) and its pending submissions, oldest first. Each wait shows its timeline's name and value, and
  "NO SIGNAL SUBMITTED" when nothing has signalled that value yet.

How to read the next occurrence:
- A "reset while its last submission is pending" line before the hang names the list, and the pending lines name the wait
  that holds it: explanation 1, and the wait's timeline says which producer never signalled.
- No such line, and the hang report shows no pending submission on the graphics queue: the driver's tracker is stuck on a
  completed submission (explanation 2). Then check for a "not above its last submitted signal" line.

These lines never fired in the 16 runs after the race fix (1ea9c21).

## 4. Runs

| Labels | Config | Result |
|---|---|---|
| a-ms1..3 | native-vulkan+menu-scenes | passed 3 (first build: the reset check fired on the benign race, fixed next) |
| b-ms1..3 | native-vulkan+menu-scenes | passed 3 |
| b-ui | native-vulkan+ui-menus | passed |
| b-map | native-vulkan+map-local | passed |
| b-ml | native-vulkan+menu-loading | device lost at held-frame (see 6) |
| c-ms1..3 | native-vulkan+menu-scenes | passed 3 |
| c-ml | native-vulkan+menu-loading | passed |
| c-quick | native-vulkan+quick | passed |
| c-cad | native-vulkan+cadence-drop-cells | passed |
| c-gquick | guest+quick | passed |
| d-ms1..2, d-d3d12 | native-vulkan+menu-scenes x2 and native-d3d12-quick, run at the same time (lab load) | passed 3 |

No hang in 11 menu-scenes runs (the director's run had 1 in 3). Today's other host hangs (post-ghost a-cdc3,
post-epoch w-repro4) are tap-error fatals with a message box, not this.

## 5. Decisions to confirm

- PH-a. No fix without a cause. Decided by the agent: the dump shows a driver-side wait on a command buffer that ORG and the
  GPU both consider done; changing ORG's reset timing (for example waiting for the progress value before a reset) would be a
  wait added on a guess, which the rules forbid.
- PH-b. The pending-list and falling-signal checks only log; they do not stop the reset. Decided by the agent: skipping the
  reset would record into a pending buffer, which is worse; the hang that follows writes the report anyway.
- PH-c. The submit log is always on (a fixed 64-entry array per queue, no allocation). Decided by the agent: the hang is
  rare, so an opt-in log would be off when it happens.

## 6. Open items

- The hang itself: wait for the next occurrence with these diagnostics.
- b-ml (`1128-120126-...-post-hang-b-ml`): device lost at the loading screen's held frame, "invalid write" fault, the
  graphics queue's last checkpoint `copy Engine::kPLAYER_FACEGEN_TINT to Native::Texture2D`. Not related to this change (it
  only reads). The rerun passed. Four older runs show the same invalid-write loss class.
- post-epoch's hold/attach fix (ORG post/epoch b8a7d99) touches the host thread's attach path; this hang's host thread was
  blocked on the sequencer, not on an attach, so it is not this.
