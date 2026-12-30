# DCLF validation

How to check a change to DCLF, the scene renderer: its switches, the parity checks, the lines its reports print, and how to test.
[debugging.md](./debugging.md) helps you pick a tool, and [crashes.md](./crashes.md) is for crashes. [dclf-architecture.md](./dclf-architecture.md) describes the renderer.

## Switches

`src/Utils/SwitchTable.h` lists every switch with its values, and [debugging.md](./debugging.md#how-switches-are-read) says where to set one.

### Probes and diagnostics

The ones to know first:

| Switch                      | Effect                                                                                                                                                           |
| --------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `CS_DCLF_PARITY=1`          | [Parity checks](#parity-checks)                                                                                                                                  |
| `CS_DCLF_STATS=1`           | The full report every 300 frames.                                                                                                                                |
| `CS_DCLF_SHRINK=off`        | Scene buffers only grow                                                                                                                                          |
| `CS_DCLF_RELEASE_GUARD=1`   | Counts engine objects whose last reference is dropped on DCLF's threads. Their destructors can take a collision object out of Havok's world, which crashes there |
| `CS_DCLF_COVERAGE_STRICT=1` | An engine object that DCLF doesn't draw is an error                                                                                                              |

### Switches for one run

| Switch                                 | Effect                                                                                                                                                                                |
| -------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `CS_DISABLE_FEATURES=<short name>,...` | Those features are off for this run. The saved settings stay. Shaders compile on demand then, so wait before you judge a picture. Set it in the environment, not in a file that stays |
| `CS_DCLF_PIPELINE=gpu` or `cpu`        | Draws are culled and recorded by the GPU, or by the CPU, in every cell. The default takes the GPU outdoors and the CPU indoors                                                        |
| `CS_DCLF_CULL=off` or `frustum`        | GPU culling off, or without occlusion                                                                                                                                                 |
| `CS_DCLF_TEX_STREAM_DELAY_MS=<ms>`     | [Texture streaming](./texture-streaming.md#switches): late windows                                                                                                                    |

## Parity checks

The normal path trusts its producers and checks nothing. A check is an observer that is installed at load (`SceneRenderer/Observe/Observation.h`).
It only reports: a fault it finds stays in the picture, in every build.

`CS_DCLF_PARITY=1` runs these:

| Check                                   | Compares                                                                                          | A fault's tag                                                                                                                                                                                                                                                                                                                 |
| --------------------------------------- | ------------------------------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Set parity (`SetParity.cpp`)            | The set of objects with what the GPU drew, read back some frames later                            | `<- SET PARITY`: drawn by nobody, drawn outside the set, or in only one of depth and colour. `<- FADE`: rejected by the fade test while the engine shows it. `<- CLAIMS`: claims and members differ. `<- WRONG CULLS`: the GPU rejected what its own query has in view. `<- LOST PLACE`: a placed object's row is empty again |
| Plain buckets (`PlainBucketParity.cpp`) | Each drawn sequence with its object's set indices and the bucket it was drawn in                  | `<- PLAIN BUCKETS`; `<- BUCKET DROP`: a draw was dropped                                                                                                                                                                                                                                                                      |
| Kept stores (`KeptChecks.cpp`)          | Records, draws, bounds and shadow builds that are kept, with ones computed again. Every 60 frames | `<- DIFFER`; `<- UNSAMPLED`: an object whose shading row nobody wrote                                                                                                                                                                                                                                                         |
| Mirror parity (`SceneMirrorParity.cpp`) | A slice of the engine's live objects with the scene mirror, every frame                           | `<- MIRROR`: a change that no hook reported                                                                                                                                                                                                                                                                                   |

Reading a log:

- `<- OK` is a pass. A line that checked nothing has no verdict.
- `<- NOTHING JUDGED` is not a pass. Set parity and the plain buckets read what the GPU-driven pipeline culled and drew. In a cell that the CPU
  pipeline draws, set parity checks only the claims and the records, and the plain buckets say `not checked, the CPU draws the view`.
- Read every report, not only the last. Each covers its own window.
- A flag that the unchanged build also shows in the same run is not yours. Anything else is, until shown otherwise.

Some differences are intended: a root that comes back into view can draw one frame with its old fade, and a change made during a frame is drawn in the
next one.

### The compatibility monitor

For players: "Watch for changes other plugins make" in the menu, or `CS_DCLF_PLAYER_PARITY=1`. It runs mirror parity's check and lists each reference
or shared material that changed with no hook seeing it (`Diagnostics/PlayerParity.cpp`). Each new one logs a line that ends in `<- OFFENDER`. A
diagnostic capture has the report as `compat.txt`. Turning the monitor on starts a new list.

The CMake option `CS_DCLF_DIAGNOSTICS` builds the monitor, mirror parity and the capture's `motion/` folder. The Release preset turns it off.

### Lines in every report

Without a parity or diagnostic switch the reports come every 18,000 frames, so a player's log stays small. Most of these need `CS_DCLF_STATS=1`:

| Line                                                            | What to expect                                                                                                                                                                                                       |
| --------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `'<name>' under '<parent>' is not drawn: <reason>`              | An object the scene refused. Nothing else draws it. One that is hidden says "is hidden now and would not be drawn"                                                                                                   |
| `persistent draws (last frame, colour): ...`                    | Thousands of sequences in a populated cell                                                                                                                                                                           |
| `... <- UNDRAWN CLAIM`                                          | Must not appear: the object is missing until the next publication                                                                                                                                                    |
| `... <- UNBUILT`, `<- UNREVISED`, `<- LATCH`, `<- EPOCH FAILED` | An epoch that was not submitted, or ran with the wrong values                                                                                                                                                        |
| `on-demand pipeline build`                                      | Only in the first frames: something precompile missed                                                                                                                                                                |
| `colour sun test: ... without the sun's cascades`               | 0 outdoors                                                                                                                                                                                                           |
| `[Snapshot] copy group: ... engine reads outside a member`      | 0: scene work read engine memory where it may not                                                                                                                                                                    |
| `[CPU] ... DREW NOTHING`                                        | Must not appear: a CPU-recorded site drew nothing                                                                                                                                                                    |
| `... <- WRITE HOOK GAP`                                         | The scene has objects the mirror has no record of: no hook saw them attached. They can be missing or out of date until something captures them (`Scene/Coordinator/Classification.cpp`)                              |
| `... <- UNPINNED PROPERTY`                                      | A tracked geometry's shader property came without a reference to hold, so the geometry goes on without it. Report it, with the first one the line names (`HoldProperties`)                                           |
| `... <- UNPINNED FADE NODE`                                     | A node that fades with its object had no reference to hold: the object may not fade until the next capture. Harmless for a request still on its way (`AcquireFadeNode`)                                              |
| `... <- FREED MATERIAL`                                         | A hook found a material the game had already freed. It is not read, and its object is drawn once it has a new one. A few while another plugin swaps materials are harmless (`EngineAccess/Capture/SceneCapture.cpp`) |

Every other `<- NAME` in capitals, except `OK` and `SAME`, marks a count that should be 0. Search `src` for the name: the line that prints it says what it counts.

## The validation run

About a minute, with `CS_DCLF_PARITY=1` and `CS_DCLF_STATS=1`. Walk and turn, so that cells
load and LOD swaps: a still camera hides most culling faults and holes in alpha-tested surfaces, and turning alone reaches few cases. It is clean when
every flag is `<- OK` or also in the unchanged build, and nothing is reported as not drawn that should be there.

**First check that DCLF draws at all.** With nothing drawn, every store can agree and the frame rate is excellent. Look for the sequences and skips
above, and for 0 `in the set and drawn by nobody` in set parity.

Places that cover the kinds of draws: Riverwood (waterfall, mist, river), an inn (refraction, particles, candles), Dragonsreach (rooms and portals), a
dungeon, a save and a load. `coc` between cells stresses loading. Rain (`fw 10a241`), a drawn weapon in first person and a fight (blood decals) reach
other paths.

## Engine behaviour that DCLF departs from

The checks don't flag these. Where the engine's result is undefined, DCLF picks a rule that always gives the same picture.

| The engine                                                                                                                                                                                              | DCLF                                                                                   |
| ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------- |
| Hair with projected snow reads the constants of the last projected draw: `SetupGeometry` doesn't write them for hair                                                                                    | Draws such hair without the projection (`HairProjection`)                              |
| Ice and glacier meshes in the vanilla files have a plain material on a sparkling snow layer. The engine reads the sparkle's parameters past the material's end, so it is nearly always off, by accident | Uses the default of the engine's snow material                                         |
| `BSOcclusionPlane::WithinFrustumDistFirst` tests the wrong axes of a plane's rectangle. A plane outside the view can then hide everything behind it                                                     | Judges every plane first, as the engine's actor cull does (`PortalViews::PlaneJudged`) |
| `RenderShadowmap` binds its target only for a view that clears. A point light's second half draws into the first one's slice                                                                            | Draws it into the same slice (`ShadowMapsNative`)                                      |
| Occlusion maps are culled without `cameraRelatedUpdates`, so roots that faded out are missing from them                                                                                                 | The same rule (`kCullFadeOnVisible`)                                                   |
| Statics can use tree models, but only tree forms have the sway's scale                                                                                                                                  | Animates only what the engine's tree manager would (`TreeStaticOfNode`)                |

**In CommonLibSSE-NG:** members declared after a base whose size differs per runtime are at the wrong offset in a build for several runtimes, so DCLF
reads them at the engine's own offsets (`Engine::ReadSwitch`, `BillboardFaceMode`). `NiTArray::size()` counts only entries that are not null: loop to
`free_idx()`.
