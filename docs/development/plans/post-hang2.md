# post-hang2: the vkResetCommandBuffer spin, second sample

Lead post-hang2, branch `post/hang2` (from org_integration 9c7347ce1, then merged with ac3e80fb9 for post-tint's
BasicRHI). Stage `post-hang2`. Dev-Fast throughout. RTX 5080. BasicRHI branch `post/hang2` (from post/tint f247bec).

Status: **cause not proven.** Every check on CS's side is clean: the pool audit, the validation layer's thread-safety
checks, and new checks for lists, secondaries and timelines freed or reset while pending. One driver-side trigger is
real and now removed: resets of lists still in the recording state, which NVIDIA has confirmed as a race in its
vkResetCommandBuffer. The hang did not reproduce in this round's runs (see 5).

## 1. The two samples

- Sample 1 (menu-scenes, 11:02): the submission thread spins in `vkResetCommandBuffer` from `RecordInline`.
- Sample 2 (land-cocs, 12:50): CS worker 0 spins in `vkResetCommandBuffer` from `RecordPreparedRhiExecutionBatch ->
  BeginGroup -> Begin` (a single pair, traded for an idle list). The host thread waits for it (it records a revision
  copy); the render thread waits on the host.
- In both, every queue's progress reads submitted == completed, and none of post-hang's checks fired.
- Both hangs start 0.1 to 0.2 s after GraphHost tore down replaced graphs on the deleter thread (sample 1: 8 graphs at
  11:02:12.909; sample 2: 2 graphs at 12:50:19.710), right after staged builds attached with a frame revision. That points
  at what a teardown frees. The new checks below look at exactly that, and found nothing.

## 2. The pool audit (the first hypothesis)

Vulkan wants a command pool externally synchronized for every reset, begin, recorded command, end and free of any of
its buffers (vk.xml: `implicitexternsyncparams` on vkBegin/End/ResetCommandBuffer and every vkCmd). vkQueueSubmit and
the secondaries of vkCmdExecuteCommands are not externally synchronized.

- `org::CommandListPool` follows this. Each VkCommandPool is a shard with one claim. Begin takes the claim (TryClaim never
  waits), EndRecording drops it, frees go through the shard's orphans when the shard is held. BeginGroup adds claims
  only for pairs the same thread records in turn, and `RecordPreparedRhiExecutionBatch` records them on that thread.
  ShedIdle trims and frees only under a claim. Shared pools between graphs are kept out of a graph's
  ShutdownTaskWorkers.
- `CopyQueueUploadService` shares one pool between its lists, all on its submitter thread.
- DCLF's `PreprocessStates` shares one pool between the per-lease state lists ("a site records on one thread at a
  time"). Main-opaque runs are recorded by the host thread only (tickets and revision copies, one RecordFrame at a time),
  so the lists do not record at once. OMS `SecondaryListPool` is guest only (DXVK's CS thread).
- BasicRHI's pools use `RESET_COMMAND_BUFFER_BIT`; lists are reset one by one. `vkResetCommandPool` runs only for
  allocators that do not share lists (D3D12-style use, not on Vulkan here).
- D3D12: each list has its own allocator there (`SupportsSharedLists` false), so allocator resets are per list.

The validation layer agrees: land-cocs with `org.validation=true`, core checks off and thread safety on
(`post-hang2-d-val2`) passed with no message at all.

## 3. What the second sample rules out

Checks added (BasicRHI `307a87a`), all logging only:
- A list freed while its last submission is pending (`d_destroyCommandList`).
- A secondary reset or freed while a primary that executes it is pending. BasicRHI now links each primary recording to
  the secondaries it executes (`cl_executeCommands`, under timelinesMutex), with a reset counter per list.
- A primary reset after a secondary it executed was freed or recorded again: valid (the primary is invalid then), but it
  is the stale-link pattern a driver tracker could choke on. Counted.
- A timeline destroyed with a signal pending, or while a queue still runs a submission that names it (critical when the
  point is not reached, warning when it is but the queue's progress is behind).
- Validation threading messages now carry the stack.

None of these fired in any run of this round. No timeline is destroyed during menu-scenes at all. Native mode has no
external epochs ("native: no external epochs" in the log), so it executes no secondaries: the link checks only matter in
guest, and they rule out the stale-secondary idea for native.

## 4. The change (BasicRHI `e20c2d8`)

NVIDIA has confirmed a race in its driver in `vkResetCommandBuffer`/`vkResetCommandPool` on a buffer still in the recording
state (Mesa MR 27220, X-Plane on Zink; NVIDIA's guidance: begin, end, then reset). It is valid usage; the driver is wrong.
`cl_reset` now ends a list that is still recording (closing a pass it began) before the reset, and logs the first few.

Who did it: in every run, four resets of unnamed lists at startup on one CS worker. These are DCLF's preprocess state lists:
`PreprocessStates::Begin` creates a list (created recording) and recycles it at once. Error paths (a failed inline
recording, a cancelled copy batch) would do it too. Mid-run there were none, so this is not shown to be the hang's
trigger: the race may leave the driver's state broken until later, but that is a guess.

## 5. Runs

| Label | Config | Build | Result |
|---|---|---|---|
| a-lc1 | native-vulkan+land-cocs | resets-while-recording log only | passed (4 such resets at startup) |
| b-ms1 | native-vulkan+menu-scenes | + timeline-destroy check | passed (0 timelines destroyed) |
| c-ms1 | native-vulkan+menu-scenes | + list links | passed, no check fired (no secondaries in native) |
| d-val1 | land-cocs + validation | | config error (`org.validation` takes true) |
| d-val2 | native-vulkan+land-cocs, validation thread safety | + list links | passed, 0 validation messages |

With the fix (CS 6c673045e, BasicRHI e20c2d8), one after another. "Burn" is post-collapse's burn.py with 15 workers for
420 s, started with the run (16 logical CPUs). In every Vulkan run the only "still recording at its reset" lines are the four
at startup, and no critical line was logged.

| Label | Config | Burn | Result |
|---|---|---|---|
| e-lc1, e-lc3, e-lc5 | native-vulkan+land-cocs | no | passed 3 |
| e-lc2, e-lc4 | native-vulkan+land-cocs | yes | passed 2 |
| e-ms1, e-ms3, e-ms5 | native-vulkan+menu-scenes | no | passed 3 |
| e-ms2, e-ms4 | native-vulkan+menu-scenes | yes | passed 2 |
| e-cdc | native-vulkan+cadence-drop-cells | no | passed |
| e-wrs | native-vulkan+window-resize-stress-taa | no | passed |
| e-quick | native-vulkan+quick | no | passed |
| e-d3d12 | native-d3d12-quick | no | passed (no resets while recording on D3D12's path) |
| e-guest | guest+quick | no | passed |

Run-count argument: the hang is known from two runs (sample 1 in 1 of 3 director menu-scenes runs, sample 2 in a director
land-cocs run under heavy build load). post-hang then ran 11 menu-scenes and this round 10 land-cocs/menu-scenes (4 under
load) plus 5 other native runs, all clean. If the rate were 1 in 10, 21 clean runs in a row would happen about 1 time in 9;
at 1 in 20, about 1 time in 3. This round does not show the hang is gone.

## 6. Decisions to confirm

- PH2-a. Keep the new checks always on. Decided by the agent, as PH-c: the hang is rare, an opt-in check would be off when
  it happens. The cost is one short lock per ExecuteCommands and per reset.
- PH2-b. The workaround lives in BasicRHI, not in DCLF. Decided by the agent: one place covers every caller, including the
  error paths. DCLF's create-then-recycle stays as it is.
- PH2-c. No wait or retry was added around resets. The rules forbid waits on a guess, and waiting for our own progress value
  does not cover the driver's internal retire.

## 7. Open items

- The hang. If it comes back, read in this order: the critical lines of section 3 (a CS-side cause), then the "still
  recording at its reset" lines (should be only at startup), then the hang report.
- If it comes back with all checks silent, it is NVIDIA's tracker. Next steps then: an NVIDIA driver update or a report to
  NVIDIA with the dump; a test with resets moved off the race window (reset a list only one frame after its queue's progress
  passes it) as an experiment, not a fix.
- The teardown timing (section 1) is the strongest lead left. A replaced graph's teardown destroys objects on the deleter
  thread (resources, pipelines, query pools) that idle command buffers may still name, while workers reset those buffers.
  That is valid (the buffers are not pending), but it is the kind of concurrent driver work a tracker race needs. A test:
  log each graph teardown's start and end with the resets that overlap it, and see if a hang ever starts inside one.
- `RecordPreprocessedDraw(s)` in DCLF `Passes/Common.cpp` has no caller.
