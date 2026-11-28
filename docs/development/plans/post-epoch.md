# post-epoch: the "uncovered epoch" tap error after a staged DCLF attach

Lead post-epoch, branch `post/epoch` (from org_integration 5b8e3fe41), stage `post-epoch`. RTX 5080, Dev-Fast.
ORG submodule branch `post/epoch`.

## 1. The fatal

Tap error "uncovered epoch" on the game thread, cadence-drop-cells, native Vulkan. Seen three times:
- `1128-023614-s7-mvec2-...-hold5-1` and `1128-063542-s7-devloss7-...-r-cad2`: every DCLF epoch uncovered.
- `1128-104255-post-ghost-...-a-cdc3`: only the Z-prepass and the two epochs it hosts (reflection, first-person depth)
  uncovered, each "shape true, recording none", build generation 44 against 44.

In all three, DCLF's staged builds were attached 3-160 ms before the fatal. In a-cdc3 only epoch 0 (the Z-prepass graph,
build 7, staged for the new reflection extension) was attached, and only its epochs failed. In the other two all seven DCLF
graphs were attached together (the interior to exterior pipeline switch), and all epochs failed.

## 2. Cause: a recording request dropped by its own build's attach (ORG GraphHost)

- DCLF records each epoch on its staged build while one is staged (`RevisionInputs::epochBuilds`). The scene that names the
  staged builds attaches them at its adoption.
- An attach holds the host's thread (`HoldAsync` with a Detach message). The host's thread pauses the epoch and waits.
  The owner swaps the staged graph in, releases the hold, and only then posted an Attach message with the new generation.
- In the gap between the release and the Attach message, the host's thread went on with its loop and took the recording
  queue. A request found there saw its epoch paused, no staged graph (the swap cleared it) and was dropped
  (`EpochRecordingDropped`). That includes requests for the very build that had just attached.
- Requests already taken before the Detach were safe: the Detach keeps staged requests, and the pending loop waits while
  paused. Only requests still in the queue at the Detach were lost. So it needs a request posted just before the attach,
  while the host's thread is slow to take the queue. CPU saturation makes that likelier, which matches two of the runs.
- DCLF's recording cache keeps a drop until its inputs change (`AfterDrop::KeepUntilNewKey`). The key is the versions
  fragment, which follows the sum of the builds. Staging and attaching the same build leave the sum alike (44 before and
  after in a-cdc3), so the key never changed. The next revisions sealed with a null recording for the dropped epochs, and a
  scene that is current in every other way covered nothing for them: "recording none" with matching build generations.

The frame revision and late SSGI/Skylighting versions seen with N+1 (post-fatals) are what posts the requests: a frame
revision that changes frame versions makes every DCLF epoch record again, right around the attach.

## 3. Reproduced

A WIP build (not committed) made the window certain: the host's thread took the recording queue only every 150 ms except
right after a Detach, and the owner slept 30 ms between the release and the Attach message. Logs at each drop site.
- Old code with the hooks (`post-epoch-w-repro4`): DCLF requests dropped at the take with "paused 1, staged false",
  request generation = the staged build that attached (for example epoch 0 request gen 9, state gen 8). 59 ms later the
  same fatal: every epoch uncovered, "recording none", build generation 58 against 58. The run then hung on the fatal.
- The same hooks with the fix (`post-epoch-x-fixwip1`): passed, no request dropped while paused (102 detaches).
- The 30 ms gap alone (`w-repro1`, `w-repro2`) did not reproduce: requests are rarely in the queue at the Detach unless the
  host's thread lags.

## 4. Fix (ORG b8a7d99, branch post/epoch)

`fix(host): attach rebuilt epochs at the hold's end`. The owner writes the rebuilt instances and their generations into
`Async::attachAtRelease` while the host's thread holds still. The host's thread applies them right after the release, in
the Detach handler, before it reads any message or the recording queue. The Attach message kind is gone. There is no gap
left, so a request for the staged graph always records on it, before or after its attach.

No DCLF change. The cache rule stays: every legitimate drop (a request for a build that a staging or rebuild replaced) comes
with a new build sum, so a new key.

Decided by the agent, to confirm: no CS-side fatal for "a drop whose build is still current". It would race with a rebuild
in progress (the builder can read the old build while the host's thread already dropped for the new one).

## 5. Commits

| Repo | Commit | What |
|---|---|---|
| ORG (`extern/OpenRenderGraph`, branch post/epoch) | b8a7d99 | fix(host): attach rebuilt epochs at the hold's end |
| CS (post/epoch) | 2d38c195d | fix(org): attach rebuilt epochs at the hold's end (ORG pointer to b8a7d99, this file) |
| CS (post/epoch) | next commit | docs: the clean runs below |

## 6. Runs (stage post-epoch)

| Label | Config | Build | Result |
|---|---|---|---|
| post-epoch-w-repro1, w-repro2 | native-vulkan+cadence-drop-cells | old + WIP 30 ms gap (+ logs) | passed (no request in the gap) |
| post-epoch-w-repro3 | native-vulkan+cadence-drop-cells | old + gap + 25 ms take throttle | passed |
| post-epoch-w-repro4 | native-vulkan+cadence-drop-cells | old + gap + 150 ms take throttle | **the fatal, reproduced** (then hung) |
| post-epoch-x-fixwip1 | native-vulkan+cadence-drop-cells | fix + the same hooks | passed, 0 drops while paused |
| post-epoch-y-cdc1, z-cdc2, z-cdc3 | native-vulkan+cadence-drop-cells | fix (2d38c195d) | passed 3 |
| post-epoch-z-cdcburn1, z-cdcburn2 | native-vulkan+cadence-drop-cells, burn.py 15 workers | fix | passed 2 |
| post-epoch-z-gs | native-vulkan+graph-switches | fix | passed (other leads' builds at 13.6 of 16 CPUs too) |
| post-epoch-z-lc | native-vulkan+land-cocs | fix | passed |
| post-epoch-z-ni | native-interior | fix | passed |
| post-epoch-z-nq, z-gq, z-xq | native-vulkan+quick, guest+quick, native-d3d12-quick | fix | passed |

The clean cadence runs only show nothing broke: without the hooks the gap is too rare to hit in five runs. The proof is the
pair w-repro4 / x-fixwip1.

## 7. Open items

- No ORG unit test: the gap can't be forced without hooks in the host's loop. A test that posted requests around attaches
  would pass by luck on the old code too.
- An attach made inside another hold (`StageEpochGraph` or `AttachStagedEpochGraphs` while `holding`) swaps the graph
  without detaching the epoch, so the host's thread keeps the old generation until the next attach. I did not see it in
  these runs and did not change it.

Proposed decision-log entry: "The uncovered-epoch tap error after a staged DCLF attach came from ORG's GraphHost. A hold
released the host's thread before the Attach message was posted. A recording request taken in that gap saw its epoch paused
and was dropped, even when it was for the staged build that had just attached. DCLF keeps a drop until its inputs change,
and staging then attaching one build leaves them alike, so those epochs went without recordings (post-epoch). The host's
thread now takes the rebuilt generations back right as the hold ends. Reproduced with a slowed host thread, fixed under the
same hooks."
