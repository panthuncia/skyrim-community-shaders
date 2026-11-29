# rel-playeranim: the player's animation drawn a few times a second

Lead `rel-playeranim`, branch `rel/playeranim` (org_integration dc78e0ab0), worktree `org-port-worktrees/rel-playeranim`, stage
`rel-playeranim`. /O2 build (`build/Opt`, the Dev-Fast preset with `-DSC_DEVFAST_OPTS=OFF -DAFTERMATH=OFF`), AE 1.6.1170, RTX 5080.
No submodule changed.

## 1. The report

Watching the director's census runs (`dir-p6m-c4-1/2`, `dir-p6m-u4-1/2`: `native-vulkan+sched-census+sched-invariant`, `run.affinity=4`,
update rate capped and uncapped, org_integration 2a7d1d957 at /O2), the user saw NPCs animate smoothly and the camera turn normally, but
the player's body pose change only every few tenths of a second, in third person.

The stall probe of those runs already showed that the engine ran the "Player animation" job (and every other animation job) in every
update, with its usual 75-120 us, so the game was not skipping the player's animation.

## 2. The instrument: the pose watch

`CS_POSE_WATCH=1` (`cs.pose_watch`, with the stall probe on; `src/PoseWatch.h`) logs one set of lines a second:

- **Game side**, at the capture and at Main::Update's return: the updates, how many changed the player's and the nearest NPC's pose
  (three bones, head, pelvis and right hand: their local transforms, which the animation graph writes, and their world transforms
  relative to the actor's 3D root, which the scene graph update propagates), the longest time without a change, the head's movement,
  and the animation's visibility inputs (`kNotVisible` on the current 3D, the skin property's frame stamp; Actor::ModifyAnimationUpdateData
  AE 0x1406a3750).
- **Drawn side**, DCLF's frame values (the rows and skin palettes native draws): how many sampling jobs sampled each actor's skin
  palette and whether it changed, the actor's move keys (pushed, drained, mapped to a kept mover), and where its skinned items went in
  the job (listed as a due mover or a written item, slot taken, no palette block, lease refused while the window was suspended or
  closed, sampled).
- cs-test config `pose-watch`: the pinned scene, 10 s still, a 5 s look turn, exit. Compose it with a mode.

## 3. What it showed (before the fix)

Native Vulkan, `pose-watch`, per second (lines 5 to 12 of each run):

| Run | CPUs | Game: player pose changed | Player palette sampled | NPC palette sampled | Player items refused |
|---|---|---|---|---|---|
| `rpa-nvk-a4` / `rpa-nvk-a4-unc` (frame cap off) | 4 | 60 of 60-61 updates (both points) | not measured yet | | |
| `rpa-nvk-a4-unc2` | 4 | 60 of 60 | **0-1 a second** (5 in the first) | 38-60 | |
| `rpa-nvk-a4-k` | 4 | | 0 | 39-55 | move keys pushed, drained and mapped 60/s |
| `rpa-nvk-a4-r` | 4 | | 0 of 60 (0.2% over 30 s) | 74.5% | **1,080 of 1,080 items a second, all with the window closed** |
| `rpa-nvk-all`, `rpa-nvk-all-i` | 16 | 61 of 61 | 52-58 of 60 (84.7%) | 92.5% | 144-162 of 1,080 |
| `rpa-guest-a4` | 4 | 157 of 157 | 100% | 100% | 0 |
| `rpa-d3d11-a4` | 4 | 34 of 34 | (d3d11 draws with the engine; no frame values) | | |

So the game animated the player in every update, its move keys reached DCLF's frame values every update and named the player's kept
movers, the movers were listed due every update, and then each of the player's 18 skinned items was **refused**: its chunk's
engine-read lease was asked for after the window had closed. A refused item is owed to the next window, where it was refused again,
because its chunk again ran late. The NPC lost a quarter of its updates the same way. With 16 CPUs it happens to about 15% of the
player's samples; guest samples on time (its window closes at its Present).

## 4. The cause

DCLF's frame values sample what native draws (placements, skin palettes, shading) on a worker, in a frame-critical job that the game half
kicks (`FrameValues::KickSample`), inside the **engine-read window** (`EngineReadWindow`): open from DCLF's game half until the engine's
next writers may start. A routed update closes it right after its game frame, before its publish and before CS raises the job stages
(`Snapshot/Publication.cpp`, `RoutedUpdate`). Close refused new leases and waited only for leases in flight. It did not wait for the
sampling job it had kicked, so whatever part of the job had not started by then was refused, by design "left for the next window".

That was a race the job usually won. The game frame got shorter and the job's start later with the scheduler:

| Build (runs) | capture to sampling start, p50 / p90 | game frame p50 | samplings starting after the median game frame |
|---|---|---|---|
| phase 0/1 (`sched-p01` b/p1, cap 60 and uncapped, 4 CPUs) | 1.3-2.3 / 1.9-3.8 ms | 1.6-3.8 ms | 10-26% |
| phase 2 (`sched-p2` c) | 1.3-2.5 / 2.0-4.7 ms | 1.1-1.9 ms | 58-81% |
| phase 3 step two (`sched-p3b` c, `sched-p6` base) | 1.2-1.9 / 1.8-2.8 ms | 1.0-1.8 ms | 62-85% |
| phase 6 (`sched-p6` p6a/e/f, the reported `dir-p6m`) | 1.3-1.8 / 1.8-2.7 ms | 1.0-1.6 ms | 67-85% |

(From the stall probe's `capture` and `sample_in` hops and `cs.game_frame`, `lag.py` in the scratchpad; a proxy, not a measurement of
the close: the close comes a little after the game frame's end.) The phase 2 scheduler (oneTBB workers that sleep, the game frame's
own work done faster) is where most samplings began to start after the close; phases 3-6 kept it there. A direct pose measurement on
the old builds was not made (they lack the pose watch; building them was not needed once the mechanism was measured on today's build).

Bisect by evidence:

- **CPUs:** 4 CPUs all but never (0.2%); 16 CPUs 85%. Not a 4-CPU-only bug, only its size.
- **Update rate cap:** both capped (60) and uncapped show it (the reported c4 and u4 runs; `rpa-nvk-a4` capped, `rpa-nvk-a4-unc2`
  frame cap off).
- **Mode:** native only. Guest's window closes at its Present, after the frame; d3d11 does not use frame values.
- **Camera Latency Fix:** not involved. Its early poll and latch run on the main thread before the capture; the player's game pose
  changed in every update, and the loss is in the window's close after the game frame, which the feature does not touch. Not run
  with the feature off.
- **Phases:** above; the race exists since the window closes before its publish, and the scheduler made it the usual case.

Why the player more than NPCs: a chunk of the job's parallel loop takes its lease at its first item, so a chunk that starts after the
close is refused whole. The player's 18 items sit together in the due movers' list, and (likely) that chunk was the late one in
almost every job at 4 CPUs; this was not traced further.

## 5. The fix

`EngineReadWindow::Close` first waits for the window's frame values sampling (`FrameValues::WaitSampled`, when the newest kicked job
has not finished: `FrameValues::SampledKicked`), then refuses new leases as before. The sampling job reads only engine state that the
game half left still, so it belongs inside the window; nothing in it waits for the main thread (its chain turn waits for earlier frame
values jobs; DCLF's cell animation writers already wait for the same job inside the same update, so the main thread already waited for
it at WaitForFrameJobs). No item is skipped and none is dropped.

The window report line (`dclf.stats`) now counts the closes that waited for the sampling and how long.

## 6. After the fix

Pose watch, native Vulkan, frame values (whole runs, seconds with unrouted console updates left out):

| Run | Set | Player palette sampled | NPC palette sampled | Player items refused |
|---|---|---|---|---|
| before: `rpa-nvk-a4-r` | 4 CPUs, cap 60 | 3 of 1,817 updates (0.2%) | 74.5% | all |
| before: `rpa-nvk-all-i` | 16 CPUs, cap 60 | 84.7% | 92.5% | 13-15% |
| `rpa-fix-a4` | 4 CPUs, cap 60 | 60 of 60 every second | 60 of 60 | 0 |
| `rpa-fix-all` | 16 CPUs, cap 60 | 60-61 of 60-61 | 60-61 | 0 |
| `rpa-fix-c4` (census, the reported c4 set) | 4 CPUs, cap 60 | 9,111 of 9,112 (100.0%) | 93.7% | 0 |
| `rpa-fix-u4` (census, the reported u4 set) | 4 CPUs, uncapped | 18,078 of 18,079 (100.0%) | 87.9% | 0 |

The NPC's share under 100% in the census runs is the walk segment: the nearest NPC then was sampled every update but its pose did
not change (AI off, `tai`), and seconds without any NPC in range count 0.

The cost is the main thread's wait at the close. `rpa-fix-a4`: 186 of 186 closes waited, 1.2 ms on average, at most 4.8-6.7 ms;
`rpa-fix-c4`: 95 of 97, 0.54 ms on average, at most 3.6 ms; `rpa-fix-u4`: 221 of 231, 0.30 ms on average, at most 1.0 ms. The cell
animation jobs no longer wait for the sampling (they did before, inside WaitForFrameJobs).

Updates a second (census segments still / turn / walk, `seg.py`; single runs at 4 CPUs vary by about 10%, sched-p6.md):

| Set | Before (`dir-p6m`) | After |
|---|---|---|
| 4 CPUs, cap 60 | 60 / 59 / 60 | 60 / 59 / 60 (`rpa-fix-c4`) |
| 4 CPUs, uncapped | 206 / 183 / 231 and 190 / 179 / 224 | 169 / 161 / 223 (`rpa-fix-u4`), 163 / 152 / 217 (`rpa-fix-u4b`), 171 / 159 / 225 without the pose watch (`rpa-fix-u4c`) |
| 16 CPUs, uncapped | 294 / 266 / 343 (sched-p6 `f-unc16`) | 265 / 255 / 330 (`rpa-fix-u16`, pose watch on) |

So uncapped, standing and turning lose 10-15% of the updates at 4 CPUs and 4-10% at 16; walking 0-3%. Capped updates do not change.
Part of it is the wait (0.3 ms an update on average at 4 CPUs uncapped), part is work the job skipped before: the refused chunks cost
nothing, and now every item is sampled. In `rpa-fix-u4b` and `rpa-fix-u16` the player's palette was sampled in 17,928 of 17,929 and
24,164 of 24,165 updates.

Job counting (phase 3 step one's check) matched in every run: `rpa-fix-u4` 383,816 rounds and 134.7M jobs with 16,739 frame-job
checks, `rpa-fix-c4` 203,069 rounds and 72.3M jobs with 8,884 checks, the quick runs 2.5-3.0k rounds.

Validation (fix build, `e67e5f935`): `native-vulkan+quick`, `guest+quick`, `d3d11+quick` passed with their reference shots;
`native-vulkan+stall-walk` passed (30.8M jobs, every round matched).

## 7. Commits

CS `rel/playeranim`: 98224fba0 `feat(diag): pose watch, poses changed per update`; e67e5f935 `fix(dclf): sample the window's frame
values first`; then these notes. Nothing pushed.

## 8. Decisions made by the agent (to confirm)

- **The window's close waits for its sampling job**, on the main thread, rather than running the job sooner, giving it a dedicated
  thread or letting refused items be retried later. A later start still races; a later retry samples a newer update's state, which is
  the skipped update the brief rules out.
- **Only the frame values sampling is waited for.** The other lease takers (the primary cull, classification, fade seeds and bounds,
  the local light cull, frame requests) keep "refused means the next window". Their refusals were not measured here.
- **The pose watch hooks the stall probe's update end and capture** (no hooks of its own), so it needs `CS_STALL_PROBE=1`, and DCLF's
  frame values for the drawn side. It stays in the tree as a diagnostic (off by default, one atomic load per call when off).

## 9. Open items

- The uncapped still/turn segments lose 10-15% of their updates at 4 CPUs (three runs). The sampling job starts 1.2-1.8 ms after the
  capture (p50), longer than the routed game frame: a frame-critical runner behind the game half's other frame-critical jobs, or
  waking a sleeping worker. Shortening that start (a priority for the window's sampling job, or the closer running a job no worker
  has taken) is the follow-up, not removing the wait. The main thread cannot simply run it: a lease on the main thread counts as a
  render-side lease defect.
- The other window users' refusal rates at 4 CPUs (counted in the window report line as "leases refused").
- The pose watch's update count includes unrouted updates (console steps), which show as seconds with 900-1,300 updates.

## 10. Proposed decision-log line

292. **The engine-read window waits for its frame values sampling before it closes** ([rel-playeranim.md](rel-playeranim.md)). In
     native the player's body was drawn with a new pose about once a second at 4 CPUs (85% of updates at 16 CPUs), NPCs on 75%: the
     game animated it every update, but a routed update closed the window right after its game frame, before the sampling job it
     kicked had started, so that job's late chunks were refused and owed to the next window, which refused them again. The race
     existed since the window closes before the publish; from phase 2 the sampling started after the close in most updates.
     `EngineReadWindow::Close` now waits for the window's sampling job (0.3-1.2 ms on average at 4 CPUs); the player and NPC palettes
     are sampled in every update. Cost: uncapped, standing and turning run 10-15% fewer updates at 4 CPUs and 4-10% at 16; capped
     runs are unchanged; shortening the job's start is the follow-up. `CS_POSE_WATCH=1` (with the stall probe) counts pose changes per update on the game and drawn sides.
