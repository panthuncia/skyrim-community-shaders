# snap7-devloss8: the render-thread device loss, round 8

Lead `devloss8`, round `snap7`, branch `snap7/devloss8` (base `org_integration` 1e958cce4, with snap7-devloss7), stage
`s7-devloss8`. Continues [snap7-devloss7.md](snap7-devloss7.md). Dev-Fast throughout. RTX 5080.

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
| CS | snap7/devloss8 | f155cd672 | fix(dclf): texture transform rows per render (post-corrupt's 3c988fb42) |
| CS | snap7/devloss8 | e1b2b7a1c | fix(native): delete the interim render wait |

No submodule change.

## 4. Runs

(pending)
