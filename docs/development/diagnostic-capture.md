# The diagnostic capture

The diagnostic capture is what a player sends with a report: one zip with logs, settings, timings, memory, and what one frame gave the GPU. It works
in every build, Release included.

The menu's "Create diagnostic capture" (Settings, Diagnostic Capture) starts it two seconds after the menu closes, so the menu is in neither the screenshot
nor the timings. The capture key starts it at the next Present. It records for the slider's time (10 s by default). Then a worker writes
`CS-Capture-<time>.zip` beside the log. If the zip fails, the folder stays.

**Ask for it like this:** take it while the problem is visible, in the same session, without changing resolution or upscaling first. For a shadow,
look at it until the capture ends. For a pattern on a surface, keep it in the middle of the screen. For a menu, leave that menu open behind the CS
menu.

The capture is made of sections. `src/Diagnostics/Capture/` is the core: phases, order, deadlines, size limits, manifest, redaction, zip. It includes
nothing of the game or a feature (`tools/layer-rules.txt`), and `tests/DiagnosticCapture` checks it. General sections are in
`src/Diagnostics/Sections/`, DCLF's in `src/Features/DrawcallLimitFix/Diagnostics/Capture/CaptureSections.cpp`. A section that throws, is late or too
large is noted in the manifest, and the others go on. A cancel turns off what the sections turned on, and deletes the files.

## Reading a capture

Start with `summary`. It lists what is wrong and what is missing.

```
python tools/capture/capture.py summary <zip>          what is wrong or missing
python tools/capture/capture.py timing <zip>           frame times, waits, and the GPU's time per epoch and pass
python tools/capture/capture.py passes <zip>           every pass, with its work and the sizes it was given
python tools/capture/capture.py pass <zip> <name>      one pass: commands, inputs and outputs
python tools/capture/capture.py resource <zip> <name>  one resource: memory, views and users
python tools/capture/capture.py contents <zip> [name]  what passes wrote (--pictures DIR: as images too)
python tools/capture/capture.py pixel <zip> <x> <y>    the object at a pixel of the screenshot, and the trace of its colour
python tools/capture/capture.py screen <zip>           which pass or buffer kept an earlier render size (--pictures DIR: images of the screen's buffers)
python tools/capture/capture.py mesh <zip>             the meshes whose data is wrong (--mesh N: one of them in full)
python tools/capture/capture.py trace <zip> <name> <x> <y>
                                                       the passes that wrote a texel, back to what they read
python tools/capture/capture.py diff <zip> [zip]       what two frames do not share (one zip: its own two frames)
python tools/capture/capture.py engine <zip> [zip]     what the game's updates took and waited for
python tools/capture/capture.py memory <zip>           who holds the system memory, and how it grew over the session
python tools/capture/capture.py poses <zip>            the characters' skins, rebuilt at each pose and render
```

| Problem                            | Look at                                                                                                                                                                                                                                                                              |
| ---------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| Slow frames                        | `capture.py timing` first: with no render thread wait, the CPU limits the frame. `telemetry/capture.threads.csv` then has the time per thread and zone, `telemetry/capture.stalls.csv` the long zones. A growing `scene_lag_frames` in `frames.csv` means that scene work falls behind |
| Slow GPU passes                    | `capture.py timing`, per epoch and pass. Timing every pass costs time, so compare frame rates outside the captures                                                                                                                                                                   |
| Late game updates, uneven input    | `engine/summary.txt`, `motion/`, `late-look/`                                                                                                                                                                                                                                        |
| Memory                             | `end/memory.json`, `summary`: `vramMB` at the budget with a large `sharedGpuMB` means the driver moved video memory to system memory, and passes that read it are slow. `vram.json` says who holds it; its rows and `rest` add up to the driver's usage, D3D11 objects of other plugins are the rows under `Other plugins/<dll>`, `geometryPool` says how full the mesh pages are, and `driverObjects` has what the driver keeps for itself in both heaps. A large `privateMB` is [system memory](#system-memory): `capture.py memory` |
| Something flashes or flickers      | `python -m cstest.flicker <capture folder>/flicker` in `tools/cs-test`: the frames and places that spike. The player must see it when they start the capture                                                                                                                         |
| A straight edge in the lighting    | `capture.py screen` names the pass or buffer that kept an earlier render size                                                                                                                                                                                                        |
| A wrong pixel                      | `capture.py pixel`. It follows a NaN to the pass it starts in. A wrong value has no mark: compare the listed values with what each pass should give                                                                                                                                  |
| Water still or missing             | `water/summary.txt` and `water/shapes.txt`, the findings first                                                                                                                                                                                                                       |
| See-through actors                 | `end/fades.json`: roots whose fade is below 1, or whose row disagrees with its node, actors first. Per root the node's values, the row's and the fade stage's                                                                                                                        |
| A line across the ground           | `end/landscape-seams.json`: per land quad its textures, whether it draws its blend, and how far its weights are from each neighbour's                                                                                                                                                |
| Stretched or wrong meshes          | [`mesh/`](#the-captures-mesh-folder) for one mesh, [`poses/`](#the-captures-poses-folder) for skins                                                                                                                                                                                  |
| Something flashed before the click | [`history/`](#the-captures-history-folder)                                                                                                                                                                                                                                           |

## The window

Before the window starts, the capture takes one frame as the game played it. Then it turns on the timing of every pass,
which records the kept recordings again. The window starts once an epoch timed that way has completed, or after 10 s; the manifest's
`gpu timing` says which.

A second frame, the **anchor**, is recorded with copies of what its passes wrote. The screenshot, object picture, camera and poses belong to it, so
they can be compared. The game stops for a moment while the drawn meshes are read back.

At the start and the end every report window is closed (`Reports::Flush`), so `capture.log` has the report of the time before the click, then one that
covers the capture.

## The bundle

Text files have the profile path replaced with `%USERPROFILE%`, and a Documents folder outside it with `%DOCUMENTS%`. A folder that explains itself has a `README.txt`. Sections that need DCLF's scene say
"skipped" without it.

| File                                                  | What it answers                                                                                                                                                                                                                                                                                                                    |
| ----------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `manifest.json`                                       | The window, and each section's state: ok, skipped or failed, and why                                                                                                                                                                                                                                                               |
| `environment.json`, `features.json`, `settings.json`  | Build, game version, GPU, API, switches; every feature's state; the CS settings                                                                                                                                                                                                                                                    |
| `loadorder.txt`, `modules.txt`, `location.json`       | Plugins, loaded DLLs with versions, the player's place                                                                                                                                                                                                                                                                             |
| `plugin-hooks.json`                                   | Other plugins' hooks on engine code the native renderer never runs, by plugin: parts of those mods that have no effect                                                                                                                                                                                                             |
| `<feature>.json`                                      | In `start/` and `end/`: what a feature decided and why                                                                                                                                                                                                                                                                             |
| `history/`                                            | What happened before the click                                                                                                                                                                                                                                                                                                     |
| `frame/`                                              | A whole frame as the GPU got it, and in `frame/b/` the anchor frame, with its cameras in `cameras.json`                                                                                                                                                                                                                            |
| `mesh/`, `poses/`                                     | Below                                                                                                                                                                                                                                                                                                                              |
| `flicker/`                                            | 180 consecutive frames before the window, as the brightness of 240x135 cells, with each frame's snapshot                                                                                                                                                                                                                           |
| `ui/`                                                 | The draws of the first frames' menus and what became of each, and their textures. Start with `summary.txt`                                                                                                                                                                                                                         |
| `lights/`                                             | Rows per frame of the shadow lights: the selection, its rooms, the render side's picks and Light Limit Fix's shadow cache. `README.txt` there says what each holds                                                                                                                                                                 |
| `portals/`                                            | Interiors: a frame's portal walk with every room's program (`walk.txt`), the drawn camera and its rooms per frame, and every object's program and culling (`roots.txt`)                                                                                                                                                            |
| `water/`                                              | What moved the water, and why a water shape was not drawn                                                                                                                                                                                                                                                                          |
| `engine/`                                             | What each game update took and waited for. Only with the simulation lane                                                                                                                                                                                                                                                           |
| `motion/`                                             | Rows per game update and per render: how even they are                                                                                                                                                                                                                                                                             |
| `late-look.txt`, `late-look/`                         | Late look: its settings, mouse source and hooks, then rows per snapshot, player update and render                                                                                                                                                                                                                                  |
| `start/`, `end/`                                      | `snapshot.txt` (the statistics), `fades.json`, `vram.json`, `memory.json`, `texture-streaming.json` and `.tsv`; at the end also `drawn-audit.txt` (drawn values no engine transform has, exploded skins, textures that bind nothing), `actor-shapes.tsv`, `left-out.tsv` and `face-tints.tsv`                                                                                                                       |
| `frames.csv`                                          | A row per Present: times, memory, clocks, threads                                                                                                                                                                                                                                                                                  |
| `gpu-passes.csv`                                      | Every timed range. `capture.py timing` adds them up per frame                                                                                                                                                                                                                                                                      |
| `telemetry/`, `capture.log`                           | CPU zones; every line logged during the capture                                                                                                                                                                                                                                                                                    |
| `pipelines.csv`, `stages.csv`                         | Every pipeline DCLF made, named as in GPU profilers; the defines that compile each stage again                                                                                                                                                                                                                                     |
| `compat.txt`                                          | The [compatibility monitor's](./dclf-validation.md#the-compatibility-monitor) report, when it is on                                                                                                                                                                                                                                |
| `amd/`, `intel/`                                      | [GPU captures](#amd-and-intel-gpu-captures)                                                                                                                                                                                                                                                                                        |
| `screenshot.png`, `logs/`                             | The anchor frame's picture; the logs, `CommunityShaders-DCLF.ini`, `CommunityShaders.env` and hang reports                                                                                                                                                                                                                         |
| `shader-variants/`                                    | The [shaders and pipelines](./shader-cache.md#what-players-met-that-the-package-lacks) the player's game used                                                                                                                                                                                                                      |

## AMD and Intel GPU captures

Both are settings under the capture button and apply at the next launch. Leave them off otherwise.

**"AMD GPU capture"** runs AMD's Radeon Developer Panel tool beside the game (`src/Diagnostics/Sections/RadeonPanel.h`). `CS_AMD_GPU_CAPTURE`
overrides the setting. The tool's files are in `AmdGpuCapture\<date>-<time>\` beside the log, its output in `cli.log`. The
capture copies the profile and the output to `amd/`. A profile over 512 MB stays there, and the manifest names it. A dump belongs to the session that
crashed: "Package its logs" at the next start puts it into `faults/`.

| Mode                             | What it adds                                                                                                                                                                                                                    |
| -------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Profile (RGP)                    | One frame's GPU timings from the middle of the window, with pass names on Vulkan. D3D12 has none: RGP reads AMD's marker extension, not D3D12 events. The log gets each pipeline's register use and spills                      |
| Profile with instruction tracing | The same, with the time per shader instruction. The file is several times larger                                                                                                                                                |
| Crash dump (RGD)                 | A dump when the GPU crashes or hangs. Don't ask for it lightly: the tool has frozen games at start, and on D3D12 it once locked a machine, so its detailed analysis is off there. The tool outlives the game to finish the dump |

**"Intel GPU capture"** (Vulkan only, `CS_INTEL_GPU_CAPTURE`) adds the driver's own counters. The first start with it compiles every pipeline again.
The counters are measured after the window, so the player must stay in the game until "Diagnostic capture written". The `intel/` folder has:

- `passes.csv`: a row per pass, with the average of one run. The counters are read in groups, each in frames of its own, so compare rates and not last
  digits. `counters.csv` lists every counter this GPU has.

## The capture's frame folder

`src/Diagnostics/Sections/FrameCapture.cpp` takes it. Kept recordings are not made again for it: each has a compact log of its commands from when it
was made, in every build.

| File                                                    | What it holds                                                                                           |
| ------------------------------------------------------- | ------------------------------------------------------------------------------------------------------- |
| `frame.json`, `sizes.json`                              | The backend, the frame's keys, the counts and what is missing (`dropped`); the session's sizes          |
| `submissions.jsonl`, `recordings.jsonl`                 | What went to the queues, in order; each list's commands by pass                                         |
| `schedule/<epoch>.json`                                 | The epoch's passes, batches, barriers and waits, and the resource behind each entry                     |
| `resources.jsonl`, `pipelines.jsonl`, `descriptors.csv` | The objects by handle, and what each descriptor slot views                                              |
| `values.jsonl`, `values.bin`                            | What the CPU wrote for the runs: latches, gates, indirect counts                                        |
| `contents.jsonl`, `contents.bin`                        | In the anchor frame: what the passes wrote                                                              |

Code that hands a command list or a queue to a vendor library must name that work (`rhi::notes::Opaque`, `org::capture::NoteOpaque`). Otherwise the
frame has a gap nobody can see.

**The contents.** The capture records each epoch once more, with a copy after each pass, before the barriers that follow it. An aliased transient
still owns its memory there. The schedule and the memory are those of the normal frame, and a recording that differs in backings or batches is not
used. `CS_CAPTURE_BUDGET_MB` limits the host memory (0: no anchor frame), and `contents.overBudget` in the manifest lists what had no room. A pass may
declare a write it doesn't make: its copy then shows what the memory held before, often another texture's bytes.

## The capture's mesh folder

For stretched triangles or pieces of another mesh. Give the reader a pixel inside a bad triangle, as it is in `mesh/screenshot.png`:

```
python tools/capture/capture.py pixel <capture.zip> <x> <y>    (--no-trace: without the trace of its colour)
```

`capture.py mesh` lists the meshes with bad data, and `--mesh N` prints one of them.

The depth epoch draws the Z-prepass once more into an object picture, and the bytes of every mesh in it are compared with what the engine gave. `step`
in `meshes.tsv` says what broke:

| `step`            | What was found                                                                             |
| ----------------- | ------------------------------------------------------------------------------------------ |
| `upload`, `move`  | The bytes in the geometry pool are not the engine's; for `move`, after the pool moved them |
| `index pool copy` | The mesh's range in the index pool differs from its index buffer                           |
| `draw`            | The GPU drew with a range, buffer or stride that is not the mesh's                         |
| `original`        | The engine's own indices name vertices the mesh doesn't have                               |

A mesh with good checks that `leaves its bound` is stretched in the engine's data, or the bound is wrong. For a whole object with another object's
mesh, look at "the shape's own mesh" first. `DIFFERS` means that the scene draws a mesh the engine's shape no longer has: if the new one was never
read, no hook reported the write ([what plugins report](./mod-compatibility.md#reporting-writes-through-swf)). `stale.tsv` lists all such objects, in
view or not.

Grass, tree LOD, first person, decals, water and blended draws are not in the picture. Meshes the engine or a plugin rewrites have no checksum.

## The capture's poses folder

For stretched fingers, or gaps between body and armour. `poses/poses.bin` has what is needed to skin up to 16 actors near the player again, for every
update and render of the window (`Diagnostics/Capture/PoseCapture.cpp`). This command needs numpy:

```
python tools/capture/capture.py poses <capture> [--list] [--actor <id>]
python tools/capture/capture.py poses <capture> --obj out.obj --actor <id> --update <n> [--stage player-3d] [--render <seq>]
```

It reports `stretch` (a pose with edges much longer than before), `blend` (the presentation blend stretched them), `seam` (two skins put a shared bone
apart), `upload` (rows that are neither the blend's samples nor a record) and `mixed` (one skin drew an older pose than its siblings).

**The format.** All values are little endian. The header is the 8 bytes `CSPOSES\0`, a u32 version (1) and a u32 that is 0. Then come chunks: a u8
tag, a u32 payload length and the payload. A string is a u16 length and its bytes. A transform is 13 floats: the rotation's rows, the translation, the
scale.

| Tag         | Payload                                                                                                                                                                                                                                                                                       |
| ----------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| 1 actor     | u32 id, u32 form ID, u8 is the player, string name                                                                                                                                                                                                                                            |
| 2 bone      | u32 actor, u32 bone, u64 address of its world transform                                                                                                                                                                                                                                       |
| 3 bone name | u32 actor, u32 bone, i32 parent (-1: none), u8 kind (1: entry of a flattened tree, 2: node), string name                                                                                                                                                                                      |
| 4 mesh      | u32 id, u32 bone count, a skin-to-bone transform per bone, u64 vertex description, u32 vertex count, u32 stride, the vertices, u32 dynamic position count and four floats each, u32 partition count; per partition u32 triangle count, three u16 per triangle, u16 bone count, a u16 per bone |
| 5 skin      | u32 id, u32 actor, u32 mesh, u32 update, u64 geometry address, string name, u32 bone count, a u32 actor bone per bone                                                                                                                                                                         |
| 6 sample    | u32 update, u8 stage, u8 clock, u64 sequence, u32 actor, u64 time in ns, three floats position, u16 skin count; per skin u32 skin, u8 flags (1: its bones could not be read), u64 palette hash; u32 bone count, their u32 ids, the transforms                                                 |
| 7 block     | u32 update, u32 palette offset, u32 rows, u32 skin (`0xFFFFFFFF`: none any more)                                                                                                                                                                                                              |
| 8 render    | u64 render, u32 update, u64 time in ns, u32 block count; per block u32 offset, u32 skin, u8 flags, u8 sample count, float alpha, two doubles sample times, two u64 sample hashes, u64 hash of the uploaded rows, u32 rows, and with flag 32 the rows                                          |
| 9 update    | u32 update, u64 snapshot, u64 time in ns                                                                                                                                                                                                                                                      |
| 14 summary  | string                                                                                                                                                                                                                                                                                        |

- **Stages:** 0 the actor job, 1 the player's 3D update, 2 the sync point's republish, 3 another writer, 4 the snapshot's capture.
- **A sample's transforms** are XORed, word by word, with the same bone's last ones in the file. They are stored as four byte planes: every word's
  lowest byte, then the next. The high bytes are then mostly zero and zip well.
- **A render block's flags:** 1 blended, 2 first person, 4 turned by the drawn camera, 8 the rows are the blend, 16 the rows are the newest sample, 32
  the rows are stored, 128 turned about each bone.
- Recording stops at 384 MB, and the summary says so.

Skin relative to a point near the actor, as the shader does. Half-precision weights don't sum to 1, which at world coordinates moves every vertex.

## The capture's engine folder

`summary.txt` answers the usual questions, and `capture.py engine` prints it. All times are in ms, `start_ms` from the window's start. An update runs
from the end of the frame-job wait's callbacks to the next one's.

| File                                | A row                                                                                                                                                                                      |
| ----------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| `updates.csv`                       | An update: `kind` (`lane`, `main-only`, `paused`), `interval_ms`, `cpu_ms`, `pass_ms` (its first call to the wait's end), `outside_pass_ms`, then the parts, which add up to `interval_ms` |
| `spans.csv`                         | One part of the main thread's time; `self_ms` is what no part inside it covers                                                                                                             |
| `list-rounds.csv`, `list-waits.csv` | A round of a job list; a thread's wait for one, with the job that ended last                                                                                                               |
| `entries.csv`                       | A job. Short jobs of one function that a thread ran in a row share one: `jobs` is how many                                                                                                 |
| `waits.csv`                         | A blocking system call, or a run of short ones: thread, part, `owner` (the first module that isn't a runtime) and the stack                                                                |
| `slow-stacks.csv`                   | The main thread's stack in a long update (35 ms since the last `Main::DrawFrame`). `owner`: the first module but runtimes, the game and SKSE; CS's own DLL if the work is the game's       |
| `functions.csv`, `threads.csv`      | The numbers' names                                                                                                                                                                         |

The parts in `updates.csv` (each name ends in `_ms`):

- **Work:** `player`, `engine_calls` (the calls the lane hooks), `capture`, `game_frame`, `game_half`, `engine_frame` and `tick` (CS's callbacks).
- **Joins:** `join_wait_<reason>` waits for the last step's tail, and `join_work_<reason>` is what the join then runs. The reasons are `lane_pass`,
  `done`, `special`, `idle` and `other`. In `spans.csv` each job that a join runs has a `join work` row with its name. Post process and
  `Main::PostAIJobUpdate` drain the task queues and VM render-safe calls Papyrus natives, so a plugin's work can lie in them:
  `slow-stacks.csv` names it.
- **Waits:** `read_window_wait` ([a plugin is about to write bones](./mod-compatibility.md#plugins-that-write-beside-the-simulation-lane)),
  `havok_wait`, `frame_job_wait`, `ui_job_wait`, `park_wait` (the render thread stops) and `rate_cap`.
- **`unaccounted_<where>`** is the engine's or another plugin's code: `after_tick` (`Main::Update` after the callbacks), `between_updates` (the
  message loop), `before_pass` and `in_pass`.
- `unaccounted_cpu_ms` of that ran on a CPU, `unaccounted_wait_ms` is in `waits.csv`, and `unseen_off_cpu_ms` is the rest. `import_wait_ms` is all of
  the main thread's time in `waits.csv`.

The waits come from the import tables of the game, the plugins and the C++ runtime (`src/Scheduling/ImportWaits.h`). So calls through
`GetProcAddress`, waits inside Windows or a driver, spin locks and page faults are not in them.

## System memory

`capture.py memory` answers three questions about the process's own memory:

- **How much?** `end/memory.json`. `privateMB` is what the game has promised to it, in RAM or in the page file ("commit"). When Windows has none left to
  promise (`commitAvailableMB`), allocations fail in every program. `workingSetMB` is what is in RAM. Video memory counts as commit too, since Windows
  must be able to move it out of the card, but it takes no RAM while it is there.
- **Since when?** `history/memory.csv` has the whole session: a row every few seconds and at each load, at most 720 rows, thinned out as the session
  grows. The log has a `[Memory]` line at each load's end and every ten minutes, so a crash's zip tells it too.
- **Who?** `end/memory-owners.json`, from a walk of the address space after the window. `address-space.csv` lists the 400 largest
  allocations with their module or file.
  `countedBySystems` is what systems of CS count themselves, a part of the owners' figures. A system that keeps much memory adds itself with a
  static `Util::HeldBytes` (`src/Utils/HeldBytes.h`).

| Owner                                           | What it is                                                                                                                            |
| ----------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------- |
| `video memory`                                  | Write-combined memory of the driver: the commit behind video memory, and upload buffers. `vram.json` splits it                      |
| `TBB allocator`                                 | The game's own allocations, when Engine Fixes replaces its allocator. It keeps freed memory                                           |
| `process heap`                                  | `malloc` and `new` of CS and of nearly every plugin and driver. `heaps` says how much of it is freed blocks                           |
| `arenas of <module>`                            | What an allocator inside that module took from Windows, such as a graphics driver's                                                  |
| `large heap blocks`, `other Windows heaps`      | Blocks of half a megabyte and more, and heaps that a module made for itself                                                           |
| `modules`, `mapped files`, `shared memory`, `thread stacks` | Little of a module or a file is private. Windows drops the rest from RAM when it needs to                                 |
| `unknown`                                       | What no rule names. It is never left out, and always the last row                                                                     |

**The process heap can't be split afterwards**, since nothing marks whose a block is. For that, set `CS_MEMORY_PROFILE=1` in `CommunityShaders.env`
beside the log and start the game again. About one allocation in 256 KB is then kept with its call stack (`src/Diagnostics/Memory/HeapProfile.h`), and
the capture gets `end/memory-profile.tsv`. The game is slower with it, and nothing is hooked without it.

```
python tools/capture/memory.py profile <tsv> [tsv] --symbols <build folder>    functions by what they hold, or what the second file has more of
python tools/capture/memory.py owners <json> [json]...                        owners side by side
```

A test run writes the same files with a `memory-json` step, and developer mode has a button for them (Advanced, Testing).

## The capture's history folder

Rings of a fixed size, always on (`src/Diagnostics/History/`), with times in seconds from the window's start: `events.tsv` (the last 1,024 of each kind: graph
builds, size and upscaler changes, skipped epochs, long frames, menus that opened or closed), `cull.csv` (the main camera's cull counts in the last 2,048 frames that the GPU culled), `frames.csv` (the last 8,192 presents, with the render thread's wait and the kind of frame), `submissions.csv` and `memory.csv` (the whole session, [system memory](#system-memory)).

## After a crash, a hang or a lost device

Nothing new runs in a crash handler. Each session leaves the note `CommunityShaders.session` beside the log and deletes it when it closes. A start
that finds one moves that session's logs to `CommunityShaders-LastSession\`, looks for what else it left (`src/Diagnostics/Sections/Recovery.h`), and the menu offers "Package its logs". That zip has `logs/`, `shader-variants/`,
`faults/` (dumps, hang reports, GPU files) and `cut-off/` (unfinished captures); `recovered` in its manifest says how the session ended. A dump is
memory, so the profile path in it is not replaced. The kept logs and the unfinished captures are copied, and deleted only once the zip is whole:
after a cancel or a failed zip the menu offers them again.

## Adding something to the zip

Register once, at load (`src/Diagnostics/Capture/Helpers.h`; `Section.h` has the whole interface):

| To add                                                                 | Call                                                   |
| ---------------------------------------------------------------------- | ------------------------------------------------------ |
| A text about the present state, at the end or at the start and the end | `RegisterSnapshot`, as in `docs/new-feature-template/` |
| A text table that code adds rows to over the window                    | a static `Rows` (`Rows.h`), which registers itself     |
| Something that is always recorded                                      | `RegisterRing`                                         |
| Columns of `frames.csv`                                                | `RegisterFrameColumns`                                 |
| An event in `history/events.tsv`                                       | `Diagnostics::History::Note`                           |

Name the thread a snapshot is read on: the render thread for what a port and the menu use, the game thread for engine data. Return text, and keep no
engine object. Add what explains a decision: why the feature is off, the mode it chose, its history resets. Settings, passes and their contents are
there already.
