# post-ghost: the bright ghost and the missing player after the Dragonsreach load

Lead `post-ghost`, branch `post/ghost` (base `org_integration` f06a298e5), stage `post-ghost`. RTX 5080, Dev-Fast.

The finding: in a native-vulkan+cadence-drop-cells burst after `coc WhiterunDragonsreach`
(`1128-092051-dir-...-dir-f2-native-vulkan+cadence-drop-cells`, burst load-dragonsreach), f046 (the fresh render of snapshot
4294) shows a blurry bright ghost over the lower half, and f047 (its repeat) is sharp but shows no player. Spike 22.2, 61 tiles.

## 1. What the frames are

- f000-f045 are the load hold's frames on the main thread (black under the kept loading menu). f046 is the render thread's
  first render after the hold ends. f047 and f048 are its repeats.
- A diagnostic build logged each render's snapshot and main camera, and each TAA reset test (`post-ghost-d1`, not committed).

## 2. The ghost (fixed)

Cause: f046 ran no Post Processing chain. The log says so for the first render after every load hold, in every run:
"Post Processing: no chain runs this frame: Post Processing does not own the tonemap", then the chain runs again one render
later. So f046 got the vanilla tonemap and bloom, and the bloom drew a bright, blurred, overexposed image of the hold's view
(the hold kept the old camera facing +X, the player in front).

Why: `State::GetTonemapOwner` caches the owner for a frame and reads the render side's menu flags (`AdoptMenus`, set at
`Renderer::Begin`). `PostProcessing::Capture` called it through `IsPipelineRunning` on the game thread. The cache is cleared
after each Present. After the hold's last frame the main thread runs the next update's capture before the render thread's
Begin. That capture saw the hold's last menus (loading menu open). With Linear Lighting on, Post Processing owns the tonemap
only with no loading menu, so the capture cached "vanilla". The render thread's first render kept that cached owner although
its own snapshot has no loading menu.

It shows only when the fade-in has already started at that render. In most runs the first renders after the release are still
black (d1: frames 40-49 black), so the bad frame is invisible. In the failing run the first render was already part lit.

It is not TAA: the new render's TAA history is reset by `HistoryBreak` (the release's camera cut), and again one render later
by the game's TAA reset count (`TaaResetDue` is not asked when `HistoryBreak` already answered). Both are harmless.

Fix (commit below):
- `State::TonemapOwnerFor(bool mainOrLoadingOpen)`: the owner for given menus. Caches nothing and tells no feature.
- The capture asks it with the menus it captured (`!menus.main && !menus.loading`), never the render frame's owner.
- `GetTonemapOwner` keys its cache on the render frame it was resolved in (`Snapshot::Render().frame`). A call before a
  frame's adoption cannot hold for that frame. `PeekTonemapOwner` reads the cache only for the same frame.
- `PostProcessing::WantsTonemapOwnership` takes the menu state as a parameter.

Guest takes the same code. There capture and render share a thread, so the same one-frame wrong owner could follow a menu
change. That is fixed too.

## 3. The missing player on the repeats (engine behaviour, no change)

The repeats are right for their camera. During the hold the snapshot's camera keeps the rotation it had in Whiterun (forward
0.999 -0.046 in Dragonsreach, as before the coc): the engine does not update the camera while the loading menu is open. When
the menu closes the third-person camera swings to the player's heading over about three updates (forward 0.423 0.906, then
0.196 0.981, then -0.017 1.000) and moves in over about ten. During the swing the player is outside the view. The player walks
in from the right at f055.

The same swing happens in every run (d1 logs it), under the fade from black. Vanilla closes the loading menu at the load's end
and runs the same camera update under the same fade; the hold keeps the fade with the menu's close. Decided by the agent, to
confirm: this is the engine's camera, not a render fault. Only the burst's timing showed it, when the fade was already part lit.

## 4. Commits

| Commit | What |
|---|---|
| 77a4bf708 | fix(state): tonemap owner from the frame's menus |
| (this file) | docs |

No submodule change. No new switch.

## 5. Runs (stage post-ghost)

| Label | Config | Result |
|---|---|---|
| post-ghost-d1 | native-vulkan+cadence-drop-cells, diagnostic build | passed (the bad render was black there); logs above |
| post-ghost-a-cdc1, a-cdc2 | native-vulkan+cadence-drop-cells | passed, every burst under 2.2; no render without the chain |
| post-ghost-a-cdc3 | native-vulkan+cadence-drop-cells | hang: the known "uncovered epoch" tap error fatal (section 6) |
| post-ghost-b-cdc4, b-cdc5 | native-vulkan+cadence-drop-cells | passed (load-dragonsreach 1.13, 4.38; 0 flickering tiles) |
| post-ghost-b-ni | native-interior | passed |
| post-ghost-b-lc | native-vulkan+land-cocs | failed: one dark fresh frame in load-out-0 f128 (post-sun's item, section 6) |
| post-ghost-b-tour | native-tour | passed |
| post-ghost-b-xtour | native-d3d12-tour | passed |
| post-ghost-b-gni | guest+native-interior | passed |
| post-ghost-b-nq, b-gq | native-vulkan+quick, guest+quick | passed, references hold |
| post-ghost-b-ms | native-vulkan+menu-scenes | failed: exit-inventory f57, the guard's combat motion (section 6) |

In every run after the fix, no render logged "no chain runs this frame: Post Processing does not own the tonemap". Before it,
the first render after every load hold logged it (d1: 3 of 3 holds; the director's run too).

The load-dragonsreach burst passed in 5 of 5 cadence runs that reached it (d1, a-cdc1, a-cdc2, b-cdc4, b-cdc5). The ghost
itself needs a part-lit first render, which is rare, so its absence alone proves little; the log line is the check.

Skipped: native-d3d12-quick (no ORG, BasicRHI or device change; native-d3d12-tour ran the load bursts on D3D12).

## 6. Seen, not mine

- **The "uncovered epoch" tap error fatal** (post-fatals' open item) in `post-ghost-a-cdc3`, during the save's load hold on the
  main thread (frame 969, revision 13 adopted that frame, revision 12 the frame before; both only for the variable
  `Setting.Observed.Effects11.FxRuntime.Targets`). With post-fatals' new detail: Z-prepass, reflection and first-person depth
  UNCOVERED with "shape true, recording none"; colour, shadow, forward, water covered; CPU pipeline false, view batches false,
  forward batches true; build generation 44 against 44. So those three epochs had no recording for the adopted build. The
  FxRuntime variable flips in every run (19 to 56 times; 45 in the director's failing run), so my change did not bring it.
  Run: `C:\Modding\CS-AB\runs\1128-104255-post-ghost-native-vulkan-cadence-drop-cells-post-ghost-a-cdc3`.
unsJ8-104255-post-ghost-native-vulkan-cadence-drop-cells-post-ghost-a-cdc3`.
- **One dark fresh frame after a coc out** (`post-ghost-b-lc`, load-out-0 f128, a fresh render): the whole frame's mean drops
  from 65.1 to 54.3 for one frame during the fade-in. This is post-corrupt's "fresh frame without sunlight", which post-sun
  owns. post-sun fixed it on post/sun (55a35f41a: Sky Sync's light colours published once, under a lock).
- **menu-scenes exit-inventory** (`post-ghost-b-ms`, f57, spike 33): the guard's attack moves his shield a long way in one frame.
  Real motion; post-sun's run failed the same burst. post-sun fixed the config on post/sun (a24c74d5f AI and combat off after the world shot, 524c5a921 a 180-frame wait).
- **The fade's progress at the hold's release varies.** In most runs the first renders after the release are black (the fade
  from black), and the camera swing (section 3) happens under them. In the director's run the world was already part lit at
  the first render. Not chased: it only exposes the engine's camera swing.

## 7. Decisions to confirm

- PG-a. The snapshot capture never asks the render frame's tonemap owner; it asks `TonemapOwnerFor` with its captured menus.
  The render frame's cached owner is keyed on its render frame. Decided by the agent: a cache read across threads is the
  same shape as post-f2's portal walk.
- PG-b. The camera swing after a load hold is the engine's and is left alone (section 3).

Proposed decision-log entry: "The tonemap owner is resolved per render frame from that frame's menus. The game thread's
capture asked the render side's cached owner, so after a load hold the main thread cached the vanilla owner from the hold's
loading menu and the render thread's first render ran no Post Processing chain: the vanilla bloom drew a bright blurred ghost
of the hold's view (post-ghost). The player missing on the next renders is the engine's camera turning to the player's heading
once the loading menu closes."
