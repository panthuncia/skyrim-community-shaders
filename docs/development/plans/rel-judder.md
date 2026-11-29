# rel-judder: the player flickering backwards while walking

Lead `rel-judder`, round `rel`, branch `rel/judder` (org_integration 05bab0f10), stage `rel-judder`. /O2 build (`build/Opt`, the
Dev-Fast preset with `-DSC_DEVFAST_OPTS=OFF`), RTX 5080. Camera Latency Fix is not on this base, so it was off in every run.

## 1. The report and the earlier conclusion

In `stall-walk` the character sometimes jumps backwards for one frame and recovers. The earlier "vanilla" conclusion is not written
in the docs: no match in `plans/snap7-mvec*.md`, `post-*.md`, `rel-*.md` or `render-thread-decisions.md` (searched for backward,
flicker back, jump back, vanilla with position or walk, on every `rel/*`, `post/*` and `snap7/*` branch too). The nearest is
post-ghost section 3 (the camera swinging after a load hold, "the engine's camera, not a render fault"), which is about something else.
So this note checks it from scratch.

## 2. The instrument

All under `CS_STALL_PROBE=1` (no new switch):

- Each look hop in `stall-hops.csv` now also carries the player's `data.location`, third-person root, root bone `NPC Root [Root]`, character
  controller and world camera position, and a snapshot id where the hop belongs to one.
- New hops: `sample_in`/`sample_out` around DCLF's frame values sampling job of a ticket (the rows that ticket draws), `draw_in`/`draw_out`
  around an unrouted Main::DrawFrame (the engine's draw in d3d11 and guest), `update_end`, `job_end` (each timed frame job, its slot as
  the value), `player_moved` (the Non render-safe AI job's third-person 3D update, AE 40522 +0x94, AE only), `stage` (render stage events
  5-9; native logs them from the side effects' detour, the other modes from the probe's own detour).
- `camera_out` for third person now carries `ThirdPersonState::collisionPosValid` as its second value (it carried `targetYaw`, which is
  also the `target` column): 0 in an update where the camera's collision caster hit.
- `tools/cs-test/judder.py <run>` and the `judder-walk` config (`stall-walk` with the probe and three bursts).

## 3. Results (walking only, about 33 s of each run)

| Run | Mode | Location, root, bone, controller or camera stepping back | Drawn body one update off its camera | Camera collision snaps | Location not yet moved at the capture |
|---|---|---|---|---|---|
| c-nv60 | native-vulkan cap 60 | 0 | 0 of 2008 updates (sampled body = previous update's location, like the camera) | 1 (1.8/min) | 34 |
| a (nv60-a) | native-vulkan cap 60 | 0 | 0 of 1963 | 1 (1.8/min) | 19 |
| snap | native-vulkan cap 60 | 0 | 0 | 2 | - |
| c-nv30 | native-vulkan cap 30 | 0 | 0 of 987 | 0 | 18 |
| c-guest57 | guest, 57/s | 0 | 0 of 1824 (DCLF's rows) | 0 | 35 |
| c-d3d11, s0, s1 | d3d11, about 45/s | 0 | the move came after the world view (stage 6) in 1548 of 1548 updates | 0 | 42 |

Per minute of walking, then: **no backward step of the player anywhere** (game or drawn), and **0-2 camera collision snaps a minute** on
this route, path dependent (the same tree at about (9100, -20370) in all three cap-60 native runs; the other runs passed it at another
offset).

- **The body is paired with its camera in every mode.** The camera is built in PlayerCharacter::Update from the 3D root, which holds the
  previous update's location. The engine moves the root to the new location in the "Non render-safe AI" job (AE 40522: the third-person
  `NiAVObject::Update` at +0x94, then a wait for stage event 7 and the first-person update), about 3-6 ms after the capture. That job's
  list starts after stage event 6 (the world view drawn). Native signals stages 5-9 only after the game half (side effects S1), so the
  ticket's rows are sampled before the move by construction; guest samples them at the game half's start (2-3 ms before); in d3d11 the
  world view was drawn before the move in every update. Nothing in CS draws the body from another update than the camera.
- **The location race.** In 1-3% of updates the "Actor movement" job has not written `data.location` when the capture runs (it finishes
  after Main::DrawFrame's call). The next update is right again. It does not reach the drawn body (the root takes the location after the
  capture anyway); it is one update of stale player position for anything CS reads from `data.location` at the capture.
- **The camera collision snap is what flickers** (`rel-judder-snap`, burst `snap`, frames 161-166 at snapshots 1803-1807): the player runs
  past a dead tree; the third-person camera's caster hits the trunk and the camera jumps 42 units forward in one update (camera step 58
  against 16 for the body), so the body seems to jump back towards the viewer; then it eases out over four updates (steps 4, 3, 2.5,
  then normal). `blend` is 0 in exactly those updates.
- **Route artifacts.** `route` sets the heading directly each update. At a corner and at the stuck check's 90-degree sidestep (c-nv60 had
  one) the body turns at once while the camera chases its yaw: one-update jumps in judder.py's numbers, made by the test command.
- Repeats and skipped updates: native never drew an older snapshot after a newer one (0 in every run).

## 4. The source (engine, vanilla)

`ThirdPersonState`'s translation update, AE 0x1408e8640 (called from `ThirdPersonState::Update`, AE 50896 0x1408e7810):
`PlayerCamera::ApplyCameraCaster(position, true)` casts from the focus to the wanted camera position. On a hit it moves the camera to the
hit point at once and stores it in `collisionPos` with `collisionPosValid` = 0. Without a hit it blends from the stored point to the wanted
position, `collisionPosValid += rate * frame time` (rate at 0x142017158), while the two are farther apart than a threshold (0x142017170),
then sets it to FLT_MAX. So an obstacle that crosses the boom for one update pulls the camera in at once and lets it out over about 60 ms.
Thin obstacles (trunks, branches) cross the boom for one or two updates while running, which reads as the body jumping back and returning.
It runs on the game thread in PlayerCharacter::Update in every mode; CS only copies the camera it made.

So the earlier "vanilla" call holds, for this cause. The d3d11 mode still loads CS (snapshots, the probe, its hooks), but the camera code
and the 3D move are untouched in every mode, so the result stands for vanilla too. Not run with CS removed entirely.

## 5. Recommended fix

Not CS's: the camera is game logic (decision 8), and a render-side change would make the drawn camera disagree with the game's. Options:

1. **Companion engine fix (recommended if anything is done):** in AE 0x1408e8640, limit how fast the collision may pull the camera in (for
   example the same blend rate as the ease-out, or a minimum of two consecutive hits before snapping), keyed on the boom length so a
   wall behind the player still pulls in at once. Risk: the camera may clip into a thin obstacle for a frame or two; camera mods
   (SmoothCam, TDM, Improved Camera) that replace this function or the caster would need to opt out.
2. Recommend SmoothCam (it already smooths collision) to users who notice it.
3. Test harness: `route` could ease the heading change at corners and the sidestep, so movement tests stop producing their own turn snaps.
   Not done here (decided by the agent, to confirm: the command's path must stay frame-rate independent, which an eased turn complicates).

A prototype that made the Non render-safe AI job update the third-person 3D after stage event 7 was built and measured (d3d11 s1): no
change, as the move already comes after the world view, and event 7 is set at once in third person. It was removed.

## 6. Commits and runs

Branch `rel/judder`: `feat(test): movement columns in the stall probe` (the probe changes, `judder.py`, `judder-walk`, the README line)
and `docs: rel-judder notes`.

Runs (all passed; `C:\Modding\CS-AB\runs\1129-0*-rel-judder-*`): `rel-judder-nv60-a`, `-d3d11-a`, `-guest-a` (uncapped, 165/s),
`-d3d11-b`, `-d3d11-fix`, `-d3d11-s0`, `-d3d11-s1` (the prototype), `-c-nv60`, `-c-nv30`, `-c-guest57`, `-c-d3d11`, `-snap` (one burst at
the tree). The d3d11 b/fix/s0/s1 runs used the worktree's cs_test.py (the prototype's switch was only in this branch's switches.json).
The first runs shared the CPUs with other leads' builds (cpu_load saturated up to 111 s); positions do not depend on it.

Not run: the product test list (`native-vulkan+quick` and the rest): no product code changed. Every change is behind `CS_STALL_PROBE`
except one branch on a cached bool in DCLF's sample kick and the unrouted DrawFrame loop, which do nothing with the probe off.

## 7. Decided by the agent, to confirm

- J-1. The camera collision snap is left to the engine (or a companion mod); CS does not smooth the drawn camera. Why: decision 8 and the
  game's picking and audio use the same camera.
- J-2. `camera_out`'s second value is now the collision blend instead of a second copy of `targetYaw`. Why: `hops.py` does not read it and
  `target` already holds the yaw.

Proposed decision-log entry: "The one-frame backward flicker while walking is the engine's third-person camera collision (AE
0x1408e8640): a hit snaps the camera in at once and eases it out over about 60 ms. The body is always drawn from the same update as its
camera in native, guest and d3d11 (the engine moves the player's 3D after the world view; native samples before it). Left to the engine or
a companion fix (rel-judder)."
