# post-stamp: "in view last frame" and the GPU portal programs

Lead `post-stamp`, branch `post/stamp` (base `org_integration` fbb85f5aa, post-f2 merged), stage `post-stamp`. RTX 5080, Dev-Fast.

Follows the two open items in `post-f2.md`.

## 1. StampFrustum's "in view last frame"

### Cause

Both main-camera culls (CPU `Direct/Cull.cpp`, GPU `BuildDrawsCS.hlsl`) stamp each object in the frustum with the render's scene
step. A fade-tested lane past its fade distance, whose root has no serviced OnVisible verdict, is dropped unless it was in view
last frame. "Last frame" was `stamp - 1`.

Render steps share one counter with native's game half (`FrameView::StepRender`), so consecutive renders often differ by 2 or
more. A scratch counter (run diag1, native-vulkan+flicker-scenes) found the previous stamping render was not `stamp - 1` in
1704 of 9000 renders (19%). At each such render every far lane that was drawn counted as "not in view last frame" and was hidden;
the hidden flag then sticks (`wasHidden`), so the objects stayed hidden until they came back inside their fade distance. Guest
steps once per render, so it was not affected.

### Fix (0330d1fb1)

- `Direct::MainStampBefore(stamp)`: render owner, once per render whose main camera stamps. It records the stamp and returns the
  stamp of the last render that stamped before it. A second call with the same stamp returns the same answer (a CPU frame also
  runs the depth commit).
- CPU path: the CPU fade stage's kick calls it (not on observer frames, which stamp nothing) and the `CullFrame` carries
  `previousStamp`.
- GPU path: the depth commit calls it and writes `BuildDrawsLatch::previousVisibilityStamp` (offset 400; the latch grows from
  400 to 416 bytes, three pad words). BuildDrawsCS compares the stored stamp with it.
- One tracker for both paths. A path's words never hold the other path's stamps, so after a switch of path (interior and
  exterior) nothing counts as in view last frame, as before.
- `kNoPreviousStamp` (~0u) matches no stamp; the first render has nothing in view last frame.

Decided by the agent, to confirm: "last render" is the last render whose main camera stamped, not the render with serial - 1.
A render that drew no DCLF work (an unpaired ticket) then keeps the history of the render before it instead of resetting it,
which avoids a pop. The visibility reset of `TakeCpuFrameArm` (reported verdicts) is unchanged.

## 2. GPU portal programs publication

### Cause

`PortalPrograms.cpp`'s `Publish` (render thread, depth commit) read the adopted light set's portal board and fell back to
`PortalViews::Encoded()`, the game thread's walk state, when the set had no boards.

### Fix (60913ca5f)

- `Publish` reads `PortalViews::FramePrograms()`, the frame's walk, as the CPU path does. On native's render side that is the
  ticket's context; on guest and main-thread frames the last walk's (the same words `Encoded()` held). The GPU root programs
  (`ProgramOf`) come from the same context, so programs and root programs always match.
- Made dead and removed: the light set's `CasterBoards::portals`, `PortalViews::Encoded()` and its `encoded` vector (the walk now
  encodes straight into its context).
- The cross-thread check now covers only `MainContext()` (one flag, same message shape: "PortalViews::MainContext read on
  another thread than its walk's").

No new switch.

## Runs (stage post-stamp)

| Config | Label | Result |
|---|---|---|
| native-vulkan+flicker-scenes, scratch counters | post-stamp-diag1 | failed on one river frame (spike 52.5): the sunlit ground darker for one frame (no-sunlight frame, post-sun's item; shadow and sun passes do not stamp); counters: 1704 of 9000 renders had a previous render that was not stamp - 1 |
| native-vulkan+quick | post-stamp-nvq | passed |
| native-tour | post-stamp-tour | passed (bursts 0.75, 0.99, 0 tiles) |
| native-vulkan+flicker-scenes | post-stamp-fs | passed (worst spike 2.02, 0 flickering tiles) |
| native-vulkan+update-cap30 | post-stamp-c30 | passed |
| native-vulkan+update-cap240 | post-stamp-c240 | passed |
| native-vulkan+cloud-shadows | post-stamp-cs | passed |
| native-vulkan+land-cocs | post-stamp-lc | passed |
| native-vulkan+cadence-drop-cells | post-stamp-cdc | passed (worst burst spike 4.37, 0 tiles) |
| guest+quick | post-stamp-gq | passed |
| native-d3d12-quick | post-stamp-dq | passed |

The cross-thread check ("PortalViews::... read on another thread") logged nothing in any run. Shots matched their references
(cs-test passes only then). Live engine reads per world frame are unchanged in kind (319-465 native, 1189 guest).

Not shown directly: a pop that the old rule caused. In the still scenes the far lanes were already hidden from their first frame
(they entered the view past their distance), so both rules agree there; the old rule only differed for lanes that walked out past
their distance while in view, and those stayed hidden after the first gap render. The counter shows the condition (19% of renders);
no burst regressed.

## Open items

- The one-frame no-sunlight frame seen in diag1's river burst is post-sun's item (not reproduced in the clean flicker-scenes run).
- Proposed decision-log entry: "'In view last frame' for the main-camera fade test is the last render whose main camera
  stamped (Direct::MainStampBefore), carried in the CPU cull frame and the depth latch. Render steps share one counter with the
  game half, so stamp - 1 missed about one render in five. The GPU portal programs publication reads the frame's walk
  (FramePrograms) like the CPU path; PortalViews::Encoded() is gone."

