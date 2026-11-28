# snap7-devloss8: the render-thread device loss, round 8

Lead `devloss8`, round `snap7`, branch `snap7/devloss8` (base `org_integration` 1e958cce4, with snap7-devloss7), stage
`s7-devloss8`. Continues [snap7-devloss7.md](snap7-devloss7.md). Dev-Fast throughout. RTX 5080.

Status: **fixed; the interim wait is deleted.** No device loss in 31 world runs without it (5 of 5 resize stress runs).

## 1. Cause

The float heap indices come from the frame's copy of the animated material rows (texture transforms).

- Draws with an animated material row read it from the frame's copy (pool `animated-material-rows`): the material row's header
  (byte 768) names its copy row k, and the draw reads row k of the copy. The GPU path does this in BuildDrawsCS
  (`MaterialRowAddress`), the CPU pipeline in the vertex stage (`DCLFSequenceRows`). Neither checks k against the copy.
- TextureTransformsCS fills the copy from the texture-transforms pool: row 0 holds the animated row count, then one row per slot.
  It writes only rows below that count.
- In org_integration both pools were kicked on the game half (`KickSample`), with the list the render thread had installed at that
  moment (a plain `shared_ptr` read across threads). The render that uploads those rows may have installed another payload since.
  After every payload change (a load hold's release, a graph switch, a resize that clears the rows, new cells after a teleport) the
  render's material rows name copy rows of the new list, while the copy was planned, and its backing sized, for the old one.
- Rows past the old count are never written that render. A reused backing still holds an older copy (valid rows, wrong textures:
  post-corrupt's purple fires). A fresh backing holds whatever its memory held before, and k can also land past the backing's end.
  That data is other frame values: placements (33249.0, a world coordinate) and tree wind blocks (0.51-0.62, 80, 50). Read as a
  texture index, it faults.

Why it fits the earlier rounds:
- Losses cluster at payload changes (hold releases, graph switches, resizes) and in steady play right after a teleport.
- k-cad1's fault (guard site 4, the CPU Z-prepass's diffuse index) and v-rs2's (GPU z.depth, Utility's `DCLFMaterialTextureIndex(0)`)
  are both material texture index reads, which go through the copy for animated rows.
- More overlap, more losses; any wait helps. With more renders in flight the pool needs more backings, so more fresh (unwritten)
  backings get leased. A wait keeps the pool on a few backings that already hold old copies of valid rows.
- The poison and the lifetime checks never fired: no ref or backing was released early. The data was simply never written.
- The wait never covered it: the director's two samples with devloss7's extended wait (1128-072523 native-interior, 66 frames
  after world-ready; 1128-073130 cloud-shadows, steady play) both read float indices (17.96 / 20.3 in `cs.dclf.main-opaque`,
  GPU path; 0.63 / 0.70 in `cs.dclf.direct`, CPU pipeline).

It is the same class as post-f2's F2 cause (a render-side read of a structure the game half rewrites): the game half read the
render thread's installed list without a lock, and the render uploaded what that read produced. Stable published regions
(round 7's step 3) are not involved, so they were not checked further.

## 2. Fix

post-corrupt's 3c988fb42 (cherry-picked here as f155cd672, unchanged): both pools are per render. Each render's upload builds the
rows for the list its own payload installed, and the copy is sized for it, so every k a draw reads was written that render. The
game half only reads the values at each ticket's frame start.

Then the interim wait (decision 229, DV7-a) is deleted: `WaitForLastRender`, the park handover point and its stats entry.

## 3. Commits

| Repo | Branch | Commit | What |
|---|---|---|---|
| CS | snap7/devloss8 | f155cd672 | fix(dclf): texture transform rows per render (post-corrupt's 3c988fb42, cherry-picked unchanged) |
| CS | snap7/devloss8 | e1b2b7a1c | fix(native): delete the interim render wait |
| CS | snap7/devloss8 | cf672dbc0, (this file) | docs: snap7-devloss8 notes |
| CS | snap7/devloss8 | b321dc72e | merge of org_integration bcbcda66f (post/corrupt merged there, with 3c988fb42; the two copies are identical) |

Against org_integration the branch only deletes the wait and adds these notes. No submodule change, no new switch.

## 4. Runs (all without the wait)

Build e1b2b7a1c (before the merge; stage s7-devloss8):

| Labels | Config | Result |
|---|---|---|
| a-rs1..5 | native-vulkan+window-resize-stress-taa | passed 5 of 5 (lost about every second run before) |
| b-cad3..4 | native-vulkan+cadence-drop-cells | passed 2 (b-cad1..2 did not start; rerun as c-cad1..2) |
| b-cs1..3 | native-vulkan+cloud-shadows | passed 3 |
| b-lc1..2 | native-vulkan+land-cocs | passed 1; lc1 failed on a load-out burst flicker (45.6, the player's back) |
| b-int | native-interior | failed on a load-out burst flicker (24.7, the same tile on the player's back) |
| b-tour | native-tour | passed |
| b-quick, b-d3d12 | native-vulkan+quick, native-d3d12-quick | passed |
| b-gquick, b-grs | guest+quick, guest+window-resize-stress-taa | passed |
| b-gs1 | native-vulkan+graph-switches | hang: the Cloud Shadows ">32 faces" fatal (post-fatals' item) |

The two flicker failures are the player's vest drawn flat for one fresh frame at the tile of post-corrupt's F3 (Advanced Skin's
table rows reused too early). That build did not have F3's fix. After the merge they did not come back.

Merged build b321dc72e:

| Labels | Config | Result |
|---|---|---|
| c-int1, d-int1..4 | native-interior | passed 5 |
| c-int2 | native-interior | failed on a load-out burst flicker (31.4): a repeat (render 3 of its snapshot) shows a bright patch through foliage that the fresh render after it does not |
| c-lc1..2 | native-vulkan+land-cocs | passed 2 |
| c-cad1..2 | native-vulkan+cadence-drop-cells | passed 2 |
| c-quick | native-vulkan+quick | passed |
| c-perf, c-d3d12perf | native-perf-taa, native-d3d12-perf-taa | passed (numbers below) |

The wait build (org_integration bcbcda66f, same stage): w-int1..3 native-interior passed 3, w-perf and w-d3d12perf passed.

Device losses without the wait: 0 in 31 world runs (5 resize, 26 others), against 3 in 32 in round 7.

Frame rates (Dev-Fast, one sample each, mean of the [Perf] lines between the marks; other leads' builds saturated the CPUs in all
four runs, so these are rough):

| Config | Wait (bcbcda66f) | No wait (b321dc72e) |
|---|---|---|
| native-perf-taa | 143.6 fps | 143.3 fps |
| native-d3d12-perf-taa | 88.7 fps | 91.0 fps |

No difference shows. The wait only cost much when renders overlapped deeply, and these samples are CPU-bound under load.

Skipped: nothing on the done list. graph-switches cannot pass until post-fatals' Cloud Shadows fix lands.

## 5. Decisions to confirm

- DV8-a. The interim wait (decision 229, DV7-a) is deleted. The float-index losses came from animated copy rows nobody wrote, which
  post-corrupt's per-render texture transform rows fix. Decided by the agent: 0 losses in 31 runs without the wait, including
  5 of 5 resize stress runs.
- DV8-b. No bounds check on the copy row index in BuildDrawsCS or `DCLFSequenceRows`. With per-render rows a draw's k always comes
  from the same list as the copy, so a check would hide a future mismatch rather than catch it. Decided by the agent.

Proposed decision-log entry: "The render-thread device loss was the animated material row copy read past the rows its render
wrote (the texture-transform pools were kicked on the game half with another payload's list); per-render rows (post-corrupt
3c988fb42) fix it and the interim wait (229) is deleted."

## 6. Open items

- c-int2's repeat flicker (a bright patch through foliage on render 3 of a snapshot, gone on the next fresh render). Once in 6
  merged no-wait interior runs; 0 in 3 wait runs, too few to blame the change. Same class as F2 / post-corrupt's repeat items.
  Run 1128-*-s7-devloss8-c-int2, burst load-out f169.
- The Cloud Shadows fatal blocks graph-switches (post-fatals).
- The guards, row checks and arena checks of round 7 stay in the scratchpad patches; none were needed this round.
