# rel-sedclf: SE native's t98 tap error and the hang after it

Branch `rel/sedclf` from org_integration 9e9ab537a. Handoff open item 18.

## The symptom

SE 1.5.97 `native-vulkan+quick` (and `+stall-walk`) stopped with

    frame tap error: native Vulkan mode: a Drawcall Limit Fix draw's inputs were incomplete ... Frame 2087 (world, slot 3),
    hosted work: frame buffer t98 (1 elements of 272 bytes) is not filled: the mirror holds 0 bytes of it.

and the run then read as a hang. Frame 2087 is the first world frame after the save loads (the load started at 1787); the
run never reached world-ready. AE passes the same configs.

## Root cause

- **What binds t98.** `Deferred::DirectionalShadowLights`, the sun cascade record (`DirectionalShadowLightData`, 272 bytes,
  one element). Only `Deferred::CopyShadowLightData` binds it at PS t98. It writes it with Map(WRITE_DISCARD) every world
  frame from `EarlyPrepasses` (after the shadow maps, before the depth pass).
- **How DCLF reads it.** A CPU-written structured buffer at t16 and up is a DCLF *frame buffer*: each commit copies it from
  `ConstantMirror`, which keeps CPU copies of watched buffers from the context's Map/Unmap hooks. The mirror sees only writes
  made after `Watch`. Watching started at the first *read*, so the frame's write, made earlier in that frame, was never seen.
  The readers excuse that with `firstWatched`: only the reader whose `Watch` call starts the watch tolerates an empty copy.
- **The order on SE.** In the first world frame the log shows: shadow epoch, `CopyShadowLightData` (buffer not watched yet,
  write lost), z-prepass, then `reflection cube imported` and `the faces' frame texture ...` — the reflection cube's faces
  (`ViewEpoch.cpp`, frame record) watch t98 first, take the one-time exemption and read zero (null buffer). Then the main
  colour commit (`Uploads.cpp` `ResolveFrameTextures`) finds the buffer already watched, never filled, and raises the tap
  error. Stack from the old run's hang report: `AfterOpaquePass -> ExecuteColour -> CommitMainPayload ->
  ResolveFrameTextures -> NoteDrawInputs`.
- **Why AE passes.** In AE's quick runs the first world frame logs `reflection cube imported` and then the main frame
  textures, with no faces' frame record, so the main commit is the first watcher and takes the exemption; the next frame's
  write is mirrored. So this is not an SE id, offset or layout: it is an ordering defect in the mirror that SE's save
  (Riverwood by the river, cube faces drawn in the first frame) exposes. Any scene that draws the cube's faces in its
  first world frame hits it on AE too.
- The EngineJobs hook is unrelated (the base build failed the same way, decision 286).

## The fix (producer)

`Deferred::SetupResources` hands the buffer to DCLF when it creates it (`DrawcallLimitFix::MirrorFrameBuffer`, which calls
`ConstantMirror::Watch` when DCLF is installed). The mirror then holds every write, including the first frame's, so every
reader gets the real record; no draw is skipped and no shader changes (rules 19, 21). The `firstWatched` exemption stays for
other frame buffers.

Probe: the same build with that one call commented out fails SE quick again with the same tap error (see runs).

## Why the tap error became a hang

`RenderGraph::Fatal` ends in `stl::report_and_fail`, a modal message box, on the thread that raised it (here the main thread
inside an unrouted load-hold frame). Nobody clicks it in a test run, so the render thread stops presenting and the hang
watchdog fires 15 s later: the run's outcome is `hang` and the real reason is only in the log. Every fatal in every test
run behaved this way.

Fix: `Fatal` calls `Testing::ReportFatal` first. In a test run it writes the outcome `failed` with reason `fatal: <area>:
<why>` and ends the process (as `config-error` does). Outside a test run it does nothing and the message box shows as before.
`testing.md`'s outcome table says so.

## Runs (Dev-Fast)

| Config | Runtime | Label | Result |
|---|---|---|---|
| native-vulkan+quick | SE | rel-sedclf-se-nvk-quick | reached the world, no tap error; `failed` only on the AE reference shot (different save and weather). The shot matches SE d3d11's shot of the same save (sched-p3-se-d3d11-quick2). |
| native-vulkan+stall-walk | SE | rel-sedclf-se-nvk-walk | passed (AE refs off) |
| native-vulkan+quick, probe (the `MirrorFrameBuffer` call commented out, not committed) | SE | rel-sedclf-se-nvk-probe | `failed at held-frame (fatal: frame tap error: ... frame buffer t98 ... is not filled: the mirror holds 0 bytes of it ...)` after 21 s: the defect returns without the fix, and the run now ends at once instead of hanging |
| native-vulkan+quick | AE | rel-sedclf-ae-nvk-quick | passed |
| guest+quick | AE | rel-sedclf-ae-guest-quick | passed |

cpu_load: no saturation, except 2.1 s during the SE walk while another lead built (12.8 CPUs, cl.exe); the walk passed.
Skipped: native-d3d12 (no ORG, BasicRHI or device change), the cross-thread configs (no cross-thread state changed). The SE
profile's `plugins.txt` was restored and both `CS AB rel-sedclf` stages removed.

## Decisions made by the agent (to confirm)

- **Fix at the producer, not in the mirror's exemption.** Deferred watches its buffer at creation. Making the exemption
  "watched this frame" would have kept a zeroed first frame. To confirm: whether other CPU-written frame buffers at t16+
  should also register at creation (none found today; only Deferred binds one).
- **A fatal in a test run is outcome `failed`, not a new outcome.** The main checkout's cs-test already knows `failed`; a
  new `fatal` outcome would need harness changes first. The reason starts with `fatal:`.
- **SE quick's failed reference check is accepted as expected**: the refs are AE scenes. SE runs should pass
  `--set 'expect.shot_refs=[]'` (as the walk did) until SE has its own references.

## Open items

- The `firstWatched` exemption is consumed by whichever reader watches first; a view that reads zero for a frame-buffer
  copy logs nothing. Fine today (only t98), but a new CS frame buffer must use `MirrorFrameBuffer` too.
- Proposed handoff change: close open item 18; add to section 5 that a fatal in a test run is `failed: fatal: ...`.
