# rel-pov: the pov-switch race, and present pacing before adoption

Lead `rel-pov`, round `rel`, branch `rel/latency` (continues `rel-latency`, see [rel-latency.md](rel-latency.md)), stage `rel-pov`.
Optimized build (`build/Opt`: the Dev-Fast preset with /O2 /Ob2), RTX 5080, native Vulkan unless noted.

## 1. The race

`native-vulkan+first-person-switch` failed with present pacing before adoption (rel-latency 420bb7cdd): the burst after `pov first`
showed the third-person body (the hood seen from inside, the fur trim) over the first-person view, with the first-person axe also
drawn.

A diagnostic (game half: the camera state, the third-person root's bit, the installed publication and how many of the third-person
root's geometries it claims; render half: the ticket's and the adopted publication, the same count against the adopted claims) gave,
around the first `pov first` of run `rel-pov-diag1`:

| Snapshot | Camera | Third-person root hidden | Publication (ticket = adopted) | Third-person geometries claimed |
|---|---|---|---|---|
| 206 (the switch) | first person | yes | 397 | 20 of 25 |
| 207-209 | first person | yes | 397 | 20 of 25 |
| 210 | first person | yes | 402 | 11 of 25 (the hidden parts' focus-only records) |

- Every render was paired (its ticket's publication was the adopted one), and the first-person latch and `firstPersonShown` were
  right from snapshot 206. So the ticket, snapshot and revision agreed with each other.
- What lagged is **membership**: the third-person root's hidden bit reaches the draws only through the scene pass, the publication,
  the snapshot builder and a frame revision. That took 4 updates here and 3 at the second switch. The other way (`pov third`) the
  body came back after 10 updates, with 5 of 25 geometries drawn meanwhile.
- The camera and the first-person view are per ticket; the third-person body's visibility was per publication. A pov switch moves
  the camera into the body in the same update, so any membership latency shows. How many updates it takes depends on when the
  render's Begins take scenes (the builder posts the next scene only after a Begin took the last one and that frame's scene pass
  ended), so moving the present's pacing before the adoption made it longer. The race is there without the pacing change too: the
  burst starts five Presents after its step, which hid it in the base runs.

## 2. The fix

The player's third-person root's hidden bit is per ticket, like the first-person root's:

- `FrameSnapshot::thirdPersonShown`: the root's bit at the capture's start (before the water update hides the player's current
  root for its faces), next to `firstPersonShown`.
- `FrameGlobals::thirdPersonRoot` (a key) and `thirdPersonHidden`, taken in the game half's capture.
- The walk (`Coordinator::ClassifyFrame`) does not test that root's bit, so its members stay members whatever it is.
- The ticket's sampling job (`FrameValues`, `SampleListed`) writes `kHiddenBoundRadius` (-1) into the bound of every row whose
  geometry is under the hidden root, and `MarkDue` resamples the root's movers (the player reference's key) when the bit changes.
- `BuildDrawsCS`'s `BuildInput` and the CPU pipeline's lane test drop a row with a negative radius, in every view.

Each render draws its ticket's body: hidden from the update that hides it, drawn from the update that shows it.

Not used: a per-render root gate in the culling latches (the latch word named the root's fade-root slot). Run `rel-pov-fix1` showed
that some of the body's geometries name another fade node (their shader property's), so a dark part of the body stayed drawn in
first person. The rows hide by the node chain instead, which covers every mover under the root.

Rule 10 holds: the bit travels with the ticket's rows, staged and applied in ticket order; nothing waits and nothing is skipped.
Guest takes the same path (its frames make and draw the ticket on one thread).

## 3. Present pacing before adoption (re-applied)

16d0c8aad re-applies 420bb7cdd unchanged: `Native::PacePresent()` runs first in `RenderThread::RenderHalf`, then Reflex's sleep,
then the adoption.

## 4. Commits (branch `rel/latency`)

| Commit | What |
|---|---|
| 6789f74aa | fix(dclf): the ticket hides the third-person body |
| 16d0c8aad | perf(native): pace the present before adoption (re-applies 420bb7cdd) |
| (last) | docs: this note |

Files outside DCLF's scene install: `Snapshot/FrameSnapshot.h`, `Snapshot/Publication.cpp` (one field next to
`firstPersonShown`), DCLF `Core/Shading/FrameGlobals.*`, `Core/Scene/Coordinator/Classification.cpp` (`ClassifyFrame`),
`Core/Gpu/FrameValues.cpp` (`MarkDue`, `SampleListed`), `Core/Shading/LightingConstants.h`, `Core/Render/Direct/Cull.cpp` (the lane
test), `BuildDrawsCS.hlsl` (`BuildInput`). Nothing in `Snapshot/Retire.*`, `Core/Scene/FrameView/` or `Core/Render/FrameDriver.*`.

## 5. Runs (stage `rel-pov`, optimized build)

| Label | Build | Config | Result |
|---|---|---|---|
| diag1 | pacing + diagnostic | native-vulkan+first-person-switch | passed (CPUs saturated, so the burst started after the lag); the table in section 1 |
| fix1 | latch root gate | native-vulkan+first-person-switch | passed; a dark body part stayed in first person (section 2) |
| fix2 | rows fix + diagnostic | native-vulkan+first-person-switch | passed; bursts clean, body hidden from the switch's ticket |
| fps-b, fps-c | 16d0c8aad | native-vulkan+first-person-switch | passed, bursts clean (pov-first spike 8.2 / 9.3: the axe's grip, 1 tile) |
| quick, mvec, cap30, cap240, cadence, menus | 16d0c8aad | native-vulkan+quick, +mvec-turn, +update-cap30, +update-cap240, +cadence-drop-cells, +menu-scenes | passed |
| gquick, gfps | 16d0c8aad | guest+quick, guest+first-person-switch | passed |
| look60, look30 | 16d0c8aad | latency-look (+cap30), `CS_STALL_PROBE=1` | passed; below |

With fix1 and fix2 that makes four passing first-person-switch runs with the pacing change (fps-a was stopped before it started).

Latency (`stall.py`, third-person turn segment, p50):

| | rel-latency before | rel-latency after | this branch |
|---|---|---|---|
| cap 30: snapshot age at Present | 23.5 | 17.7 | 17.7 |
| cap 30: record end -> Present | 5.1 | 0.2 | 0.2 |
| cap 60: snapshot age at Present | 14.0 | 9.3 | 11.7 (88 renders a second: other lab slots shared the GPU) |
| cap 60: record end -> Present | 4.9 | 0.2 | 0.8 |

The cap 60 run rendered at half rate because two other leads' games ran at the same time, so its age is not comparable; record end ->
Present shows the pacing moved. The cap 30 run rendered at 175 a second and matches rel-latency's measurement.

## 6. Decided by the agent, to confirm

- P-1. The player's third-person root is the only node whose hidden bit is per ticket. Other hides keep the publication's latency
  (dclf-architecture.md, "Hidden bits by event"). Why: only a camera switch pairs a hide with a camera move in the same update; making
  every hidden bit per ticket would keep every hidden node's members resident.
- P-2. A hidden row is marked by a negative bound radius (`kHiddenBoundRadius`) instead of a new flag word. Why: the rows are the
  ticket-ordered per-object state (rule 10), every cull already reads the bound, and the row layout has no spare word.
- P-3. Non-mover geometry under the root (written once, never resampled) would not be hidden by a flip. None showed in the runs; the
  player's body parts are all movers.

## 7. Proposed decision-log entries

- "The player's third-person root's hidden bit is per ticket: the snapshot takes it at the capture's start, the walk keeps the root's
  members, and the ticket's sampled rows carry kHiddenBoundRadius while it is hidden; every cull drops such rows. A pov switch hid the
  body 3-4 updates late and showed it up to 10 late before (membership through the publication)."
- "Native's render half paces the present before its adoption (re-applied with the fix above); snapshot age at Present 14.0 -> 9.3 ms
  (cap 60), 23.5 -> 17.7 ms (cap 30)."

Handoff section 4, rule 10: add "Visibility that pairs with the camera (the pov switch's roots) is per ticket too: first person via the
FirstPerson ticket part, the third-person body via its rows." Handoff section 3, render thread steps 1-4: present pacing now comes first.

## 8. Open items

- The burst in `first-person-switch` starts 4-5 updates after `pov first`, so it never sees the switch's own update. The POVDIAG log
  confirmed the first updates here; a burst armed before the pov step would guard it.
- Membership latency for other hidden flips (3-10 updates) is unchanged by design.
