# Developer tools: automated game runs

[Debugging](./debugging.md) says how to find a defect and which tool fits it. This page adds the tools for repeated, scripted game
runs. [Testing](./testing.md) is the contract between the runner and the game.

Most of the work goes through **cs-test** ([tools/cs-test/README.md](../../tools/cs-test/README.md)). It starts the game from a
private copy (a lab slot), loads a save, runs scripted steps, and reports one definite outcome. It never changes the installed
game, Mod Organizer 2's profile or your saves. Prefer it to starting the game by hand: a run can be repeated exactly, compared
with another, and left alone.

The test steps, FlickerScope and the render graph's commands are not in Release builds. Use `Dev-Fast` or another non-Release build.

- **Reproduce a defect in the smallest run** that shows it: an existing config if one fits (`tools/cs-test/configs/`, each file's
  first lines say what it is for), else a new one that loads, goes to the place, does one thing and exits.
- **Show that a fix works:** the run that failed now passes, and `quick` passes in the modes the change touches. Look at the pictures
  yourself. "Passed" only means that nothing the run checks went wrong.
- **Keep runs short.** One load, one place, one thing to check. Use more runs only for different scenes or code paths.

## The modes

Put a mode before any config with `+`: `native-vulkan+quick`. [What a difference between them
means](./debugging.md#the-modes-and-what-a-difference-means) is on the debugging page.

| Mode                                              | What runs                                                                                                      | Use it as                                                     |
| ------------------------------------------------- | -------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------- |
| `native-vulkan`                                   | The render graph alone, on its own render thread                                                               | The main native mode                                          |
| `native-d3d12`                                    | The same on D3D12                                                                                              | Tells a Vulkan or driver fault from one of ours               |
| `native-vulkan-lockstep`, `native-d3d12-lockstep` | Native with "Multithreaded engine" off: no render thread; input, update and render in order on the main thread | The compatibility mode; tells a threading fault from a port's |

`--set build.cs_off=true` starts the game without Community Shaders. It only checks that the game loads: it runs no steps and takes
no pictures.

## Set up cs-test once

You need Windows, Mod Organizer 2 with a working SKSE setup, Python 3.13, Visual Studio with `VCPKG_ROOT` set (as for building
Community Shaders), and Steam running. The slots hard-link the game's files, so the lab folder must be on the game's drive. It
needs room for a copy of the profile's enabled mods.

1. **Say where things are.** The defaults are those of one development machine. Set these as environment variables:

    | Variable          | Meaning                           | Default                         |
    | ----------------- | --------------------------------- | ------------------------------- |
    | `CS_TEST_MO2`     | Mod Organizer 2's instance folder | `C:\Modding\MO2`                |
    | `CS_TEST_PROFILE` | its profile                       | `Default`                       |
    | `CS_TEST_ROOT`    | runs, stages and locks            | `C:\Modding\CS-AB`              |
    | `CS_TEST_LAB`     | the slots, on the game's drive    | `D:\CSLab`                      |
    | `CS_TEST_REFS`    | your list of reference pictures   | `refs\refs.json` under the root |

    Reference pictures belong to one machine, so the list isn't in the repository. It starts empty, and `cs_test.py ref accept`
    adds to it.

2. **Build the lab helper:** `tools\cs-test\lab\plugin\build.cmd`. It names Visual Studio 2026 as the generator: change it
   there if you have another version.
3. **Build Community Shaders and stage it.** The first stage of a name needs a full AIO folder for the files a DLL build lacks.
   A `BuildDev.bat` build has one. After that the worktree is enough:

    ```
    python tools/cs-test/cs_test.py stage <worktree>\build\ALL\aio --name mine
    python tools/cs-test/cs_test.py stage <worktree> --name mine          # later, from build\Dev-Fast
    ```

4. **Name a save of your own.** The configs load one particular save that is not in the repository. Give the name of one of
   yours, without `.ess`, on every run. Configs with fixed coordinates expect a save in Skyrim's main world.
5. **Make the first run:**

    ```
    python tools/cs-test/cs_test.py run native-vulkan+quick --stage mine --set game.save=MySave
    ```

    When it passes and its picture looks right, `cs_test.py ref accept <run folder>` makes that picture your reference. Later runs
    are checked against it.

The first run copies the mods and compiles shaders, so it takes much longer than later ones. `run <config> --dry-run` prints
what a run would do and starts nothing.

## Running and reading a run

```
python tools/cs-test/cs_test.py run native-vulkan+quick --stage mine --label before
python tools/cs-test/cs_test.py status
python tools/cs-test/cs_test.py compare <run A> <run B>
```

`--set` changes any key or switch for one run: `--set dclf.cull=frustum`, `--set env.CS_DCLF_STATS=1`. An unknown name is an error
before the game starts. Read a run folder in this order:

1. `result.json`: the outcome, the reason, and each check's result ([what the outcomes mean](./testing.md#outcomes)).
2. `shots/` and `bursts/`: the pictures.
3. `CommunityShaders.log`: the first error, not the last. Later ones are often its consequences.
4. `resolved.json`: the settings the run really had.

## The steps for each kind of problem

| You see                                                  | Start with                                                                                                                                                                                                                                                                  |
| -------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| A wrong picture that stays                               | A `shot` step in two modes, then `python tools/cs-test/shotdiff.py a.png b.png diff.png`. Stop time and AI first, as `quick` does                                                                                                                                           |
| A wrong intermediate result                              | `shot normals@normal`, or a `burst` with `@<target>`. The targets are listed under [Bursts and flicker](../../tools/cs-test/README.md#bursts-and-flicker)                                                                                                                   |
| A feature is suspected                                   | `feature` and `dclf:<toggle>` steps with a shot after each, or `cs_test.py sweep` for one run per feature                                                                                                                                                                   |
| Something flashes for a frame or two                     | [Flicker](#flicker)                                                                                                                                                                                                                                                         |
| Something is missing or wrongly placed in DCLF's drawing | `--set dclf.parity=true` and a `capture` step                                                                                                                                                                                                                               |
| Wrong order, barriers or waits in the graph              | The `graph-trace` step                                                                                                                                                                                                                                                      |
| Vulkan or D3D12 misuse suspected                         | `native-vulkan+core-validation`, or `--set org.validation=true` with the run's own steps                                                                                                                                                                                    |
| A frame for RenderDoc                                    | A `call` step with `arg = "renderdoc.capture"`                                                                                                                                                                                                                              |
| Low frame rate                                           | `<mode>+perf-taa`, then `python tools/cs-test/perfwindow.py <run folder>...`. Name parts of a run with `mark` steps. `--set cs.stall_probe=true` for single long frames                                                                                                     |
| Growing or high memory                                   | `CS_AB_PROBE=1` writes memory use every second, and `compare.py <run>...` prints it at each mark. `flight-mem-quick` is the short run for growth. A `vram-json` step dumps who holds the video memory. `holders-json` steps and `[expect.holders]` check what is still held |
| A crash, hang or lost device                             | [Crashes, hangs and lost devices](#crashes-hangs-and-lost-devices)                                                                                                                                                                                                          |

In a running game, DevBench's `communityshaders.dclf` takes the same commands as the steps. It suits exploring. For anything you want
to compare, write a config: a script that steers the game from outside races the frames.

## The scene renderer's commands

A config's steps are test commands: the generic ones ([testing.md](./testing.md)), the render graph's `org:<name>` and the scene
renderer's (DCLF's) `dclf:<name>`, from `Diagnostics/TestHarness.cpp`:

| Command                                                                                                    | What it does                                                                                                                                    |
| ---------------------------------------------------------------------------------------------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------- |
| `dclf:<toggle name>=0\|1`                                                                                  | A live toggle, for example `dclf:plain snow sparkle`.                                                                                           |
| `dclf:cull=`, `dclf:pipeline=auto\|gpu\|cpu`, `dclf:cpu-record=indirect\|serial`, `dclf:cpu-batch=<lanes>` | The values of `CS_DCLF_CULL`, `CS_DCLF_PIPELINE`, `CS_DCLF_CPU_RECORD` and `CS_DCLF_CPU_BATCH` in a running game, from the next build point     |
| `dclf:compat=0\|1`, `dclf:compat-report`, `dclf:foreign-write=<n>`                                         | The compatibility monitor, its report beside the log (`CommunityShaders-DCLF-Compat-<time>.txt`), and offenders to check it with                |
| `dclf:tex-stats`, `dclf:tex-dump=<name>`                                                                   | Texture streaming's totals in the log; every texture's state to `texture-<name>.tsv`                                                            |
| `dclf:tex-distance=0\|1`, `dclf:tex-feedback=0\|1`                                                         | The demand's two sources                                                                                                                        |
| `dclf:tex-force=<top>`                                                                                     | Every window at this top, `-1` for the policy's choice. Still held to the allowance                                                             |
| `dclf:tex-budget=<MiB>`, `dclf:tex-offset=<mips>`                                                          | Memory Limit (`0` for none; `CS_DCLF_TEX_STREAM_BUDGET_MB` overrides it), and how far what is on screen may step down over the target           |
| `org:reload-shaders[=all\|=<file>]`                                                                        | Reloads every entry, forces each to be swapped, or reloads one file's entries                                                                   |
| `org:refresh[=<graph id>]`                                                                                 | At the next adoption point, the graphs that looked that id up are built again (every graph without one), through `Builds::Ask`. For stress runs |
| `org:rebuild`                                                                                              | Builds every graph again. Expect one frame-start wait line, no withdrawal, and sequences above 0 after it                                       |

A command's switch is one of the [validation page's](./dclf-validation.md#switches-for-one-run). Runs set them with `--set` or `[env]`.

**Sequence the run in game, never from outside.** Every step goes in the cs-test config; a script that watches the log
to swap files or call DevBench races the frames (a reload asked 10 frames after a file swap ran before the swap landed).
Steps that help:

- A step's `wait` holds it until a condition holds: `reload` (the last `org:reload-shaders` finished and its rebuilt
  pipelines swapped in; one takes ~20 s), `settled` (the frames draw under the requested toggles on the pipeline they
  choose; at once with the feature off), `nvperf` (the last NvPerf capture done), `signal:<name>` (a remote client's
  `signal=<name>`) and `shaders` (Community Shaders' compile queue is empty: a run that compiles on demand, as
  `CS_DISABLE_FEATURES` makes one, has every shader in view built).
- `capture[=<seconds>]` takes a [diagnostic capture](./diagnostic-capture.md) at the next Present (no Explorer window, nothing on the clipboard).
- `graph-trace` writes every attached epoch's schedule at the next frame (passes in order, their barriers with each
  resource's state before and after, and cross-queue waits) to `<log directory>/graph-trace-<frame>/epoch-<n>.txt`, to see
  which pass writes what another epoch reads. `CS_ORG_GRAPH_RESOURCES_FRAME=<n>` does the same at frame n.
- `telemetry=<label>` starts a BasicTelemetry session for a phase, and `telemetry=off` ends the last. Each writes per-Present frame times, scope totals, off-CPU stalls and DCLF's zones by thread to `<log directory>/dclf-telemetry`, and a frame time summary and each thread's DCLF zone time to the log. DCLF's zones are `DCLF_ZONE` / `DCLF_ZONE_NAMED` (`Utils/Zones.h`), which open a Tracy zone and, during a phase only, a BasicTelemetry scope and a per-thread tally, so they record in builds without Tracy too. Use them in place of `ZoneScopedN` / `ZoneNamedN` under the tree.
- `mark=<label>` marks a phase's boundary in the log; `org:gpu-window=<label>` makes the GPU event timers
  (`CS_GPU_EVENT_TIMERS`, with an interval too large to reach) log the frames from there to the next window as one block,
  frames in flight included ("[GpuEvents] window '<label>'"; `-` is not logged).
- `org:nvperf=<range>|<range>...[#<samples>]` starts an NvPerf capture at that frame.

DevBench's `communityshaders.dclf` queues one such command line (`<command>[=<arg>]`, or a console command) for the next
Present.

### Commands for other plugins' stores

These make the stores [mod-compatibility.md](./mod-compatibility.md) describes, with no mod needed, and find them.

| Command                                                                                               | What it does                                                                                                                                               |
| ----------------------------------------------------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `unreported-writes <frames>,<player\|radius>[,report]`                                                | Logs each hidden bit, buffer and position that changed with no report. With `report` it also reports them, which shows whether a report is all a mod needs |
| `plain-hidden <player\|player-first>,<object\|body>,<hide\|show>`, `plain-hidden static,<hide\|show>` | A hidden bit written with no hook told                                                                                                                     |
| `ck-markers show,<radius>[,plain]`                                                                    | Shows Creation Kit markers, plainly or through SWF                                                                                                         |
| `plugin-texture <rrggbb>`, `again=<rrggbb>`, `every=<n>`, `check`                                     | A texture made with `CreateTexture2D` on the player's hair, and drawn again                                                                                |
| `tint <static\|npc\|weapon>,<asked\|setter\|reported>[,clear]`                                        | Changes an effect property's data in each way (`effect-data` config)                                                                                       |
| `presentshot <name>`                                                                                  | Saves the next present as `shots/<name>.png`                                                                                                               |
| `dikey <scan code>[,up]`                                                                              | Presses a key through the device poll's input dispatch, which plugin overlays read; `key` does not reach them                                              |

`game.mods_on` in a config turns mods on for one run ([Lab](../../tools/cs-test/README.md)), and `--set build.cs_off=true` checks that they
load without Community Shaders: it names any message box shown before the load ends, and the plugins' logs go into the run's `skse` folder.

## Configs and switches by area

| Area                                               | Run it with                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                |
| -------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| The start and a few places                         | `native-tour`                                                                                                                                                                                                                                                                                                                                                                                                                                                                                              |
| Validation layers                                  | `core-validation` for Vulkan: the start location, the menus, the upscalers, FSR frame generation, a resize, cell loads and a short flight. Any validation error fails it. A shot does not show generated frames. `--set org.validation=true` turns the layer (or D3D12's debug layer) on in another config; `org.device_generated=false` is `CS_ORG_DEVICE_GENERATED=0`                                                                                                                                    |
| Writes outside a pass's declaration                | `memcheck`, or `--set org.memcheck=guards` in another config. The step `org.memcheck=<frames>` arms the content check. The session folders are copied into the run folder's `memcheck`, and the status report's `memcheck` object has the counts ([render-graph.md](./render-graph.md))                                                                                                                                                                                                                    |
| Menus and the map, which render on the game thread | `menu-scenes`, `menu-main`, `map`                                                                                                                                                                                                                                                                                                                                                                                                                                                                          |
| Shader hot reload                                  | `shader-reload`                                                                                                                                                                                                                                                                                                                                                                                                                                                                                            |
| Foliage visibility                                 | `foliage-check`. More than 10% of the pixels apart in a target fails the run                                                                                                                                                                                                                                                                                                                                                                                                                               |
| Terrain LOD                                        | `CS_LOD_COVERAGE=1` records what covers each cell on every terrain update (`src/Testing/LodCoverage.cpp`): a cell can be drawn twice, or by nothing                                                                                                                                                                                                                                                                                                                                                        |
| Effects11                                          | `effects11`, which changes the chain and the rays mid-session                                                                                                                                                                                                                                                                                                                                                                                                                                              |
| Diagnostic capture                                 | `capture-cancel` cancels it in every phase. `--set env.CS_TEST_PASS_FAULT=vignette-nan` gives it a wrong pass to find                                                                                                                                                                                                                                                                                                                                                                                      |
| Captured pass contents                             | `CS_TEST_CONTENTS_RENDERDOC=1` takes a RenderDoc capture of the same frame. Run `tools/capture/renderdoc_contents.py <zip> <rdc>` on a pair from native D3D12: it replays the capture on a desktop of its own and compares the texels after each pass. On Vulkan RenderDoc replays other texels than the game had, so there the script can only show that the copies hold what the replay's textures do (exit code 3)                                                                                      |
| Capture's screen section                           | `CS_TEST_PIN_COMPOSITE_SIZE=1` keeps the deferred composite at the smallest size it ever had. The capture's `screen/summary.txt` must name it                                                                                                                                                                                                                                                                                                                                                              |
| Engine reads and the mirror                        | `--set dclf.mirror_strict=true` on every run of a change to it.                                                                                                                                                                                                                                                                                                                                                                                                                                            |
| Held objects                                       | A `holders-json` step writes `CommunityShaders-Holders-<n>.json`: one object per row, and the scope epochs. `[expect.holders]` reads them (`tools/cs-test/cstest/holders.py`): `world_zero`, `max_items` / `max_bytes` for rows a config allows to hold, `at` for the census to read, and `steady`, which fails when a `Process` row without `varies` grew between the second census and the last. The [lifetime checks'](./lifetimes.md) log lines fail every run (`ALWAYS_NO_LOG` in `cstest/runner.py`) |
| Repeated and skipped snapshots                     | `--set snapshot.cadence=repeat:3` or `drop:3`                                                                                                                                                                                                                                                                                                                                                                                                                                                              |
| Memory over time                                   | `CS_AB_PROBE=1` writes a row of figures a second to `CS-AB-memory.csv`, which `tools/cs-test/compare.py` reads                                                                                                                                                                                                                                                                                                                                                                                             |
| Fewer features                                     | `CS_DISABLE_FEATURES`. Such a run compiles on demand: give its first shot `wait = "shaders"`                                                                                                                                                                                                                                                                                                                                                                                                               |

At exit the log names each declared hook that never ran (`[Native hooks]`). A run fails on any line the log should never have: a graph
resource made at the wrong size, a clipped attachment, or a render-thread wait that `ThreadSide::RefuseRenderWait` refused.

The steps run in `Testing::OnGamePresent`, after the engine's frame-job wait: a step can run engine code, such as a `coc`, which must
not run beside the engine's job lists. Start a config with `tgm` where NPCs are hostile; the pinned-scene steps also stop AI and combat.

## Flicker

Ordinary shots are about a dozen frames apart and miss a fault that lasts one frame. Choose by the situation:

| Situation                                                          | Tool                                                                          | Config                     |
| ------------------------------------------------------------------ | ----------------------------------------------------------------------------- | -------------------------- |
| You know the place, the camera is still                            | `burst`: every frame for up to 600 frames, scored                             | a `pin` and a `burst` step |
| The camera moves, or you don't know where it happens (graph modes) | **FlickerScope**: aligns frames to one view, so motion doesn't count          | `flickerscope-cellfly`     |
| A person plays and looks for it                                    | `flicker-watch`: scores every frame until the game closes                     | `flicker-watch`            |
| It only shows while turning                                        | a `mouse` step with `sweep:`, the watch with `:record`, then `cstest.revisit` | a config of your own       |

The usual hunt with FlickerScope:

```
python tools/cs-test/cs_test.py run native-vulkan+flickerscope-cellfly --stage mine      # the whole flight, once
cd tools/cs-test
python -m cstest.flickerscope <run folder>              # the events, strongest first
python -m cstest.flightpath <run folder> --events       # which flight segment each one is in
```

1. Look at the strips in `flickerscope/<name>/crops/`. They show the frames before, during and after each event.
2. Replay only the segment that shows it: `--set fly.segment=2`.
3. Run it twice and compare with `python -m cstest.flickerdiff <run A> <run B>`. Events in both runs depend on the place. The
   others point to timing or threads.
4. Point an instance at an earlier target (`source=normal`, `source=shadowmask`) to find the first pass that flickers.
5. After the fix, run the same segment again.

Some events are real motion: an object that passes close to the eye, fire, a fight. Judge by the strip, not by the count.
All options are in [FlickerScope](../../tools/cs-test/README.md#flickerscope).

## Crashes, hangs and lost devices

**First copy the run folder.** For a crash without a finished run, also copy the logs from the slot's `home` folder
(`cs_test.py status` names them): the next run in that slot deletes them. The debugging page says
[what to look at](./debugging.md#crashes-hangs-and-lost-devices) in them.

| Outcome                | It means                                                                          |
| ---------------------- | --------------------------------------------------------------------------------- |
| `crashed`              | A CPU crash                                                                       |
| `hang`                 | The hang watchdog wrote its report                                                |
| `device-lost`          | The GPU device was lost. `fault` in `result.json` has the address and the markers |
| `failed` with `fatal:` | The message names the rule that was broken. These stops are deliberate            |

- `dxvk.debug = "hang"` is on in every run and records how far the GPU got. Don't switch it off in a run that is meant to catch a
  lost device: without it the loss says nothing.
- Runs that are not timing runs have the GPU memory ledger at `ORG_GPU_LEDGER=2`, and the summary line counts its findings. A finding
  fails the run.
- Startup faults: a config with an `exit` step soon after `world-ready`, the game relaunched at once.

### Page heap

Windows page heap puts every heap block at the end of its own page, so a write past a block's end, or to a freed block, stops the game
at the instruction that does it. Use it for heap corruption that shows up far from its cause.

1. Turn it on in PowerShell as administrator. It is limited to the two lab slots' copies of the game; the installed game is not
   affected. Change `D:\CSLab` if your lab is elsewhere.

    ```powershell
    $k = 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Image File Execution Options\SkyrimSE.exe'
    if (-not (Test-Path $k)) { New-Item $k | Out-Null }
    Set-ItemProperty $k UseFilter 1 -Type DWord
    foreach ($n in 0, 1) {
        $s = New-Item "$k\CSLabSlot$n" -Force
        Set-ItemProperty $s.PSPath FilterFullPath "D:\CSLab\slots\$n\game\SkyrimSE.exe" -Type String
        Set-ItemProperty $s.PSPath GlobalFlag 0x02000000 -Type DWord
        Set-ItemProperty $s.PSPath PageHeapFlags 3 -Type DWord
    }
    ```

2. Run the `page-heap` config: `cs_test.py run native-vulkan+page-heap` stays in the world for a minute and exits. For another test's
   steps, add its config after it and raise its time limit: `native-vulkan+page-heap+<config> --set run.timeout_s=3600`.
3. Read the result. A bad write ends the run as `crashed`, and the crash logger's file in the run folder has the stack of the code that
   did it. `[PAGEHEAP]` lines in `CommunityShaders.log` are bad reads by the game or another mod that were let through.
4. Turn it off again. While it is on, every run in those slots is slow and large.

    ```powershell
    $k = 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Image File Execution Options\SkyrimSE.exe'
    foreach ($n in 0, 1) { Remove-Item "$k\CSLabSlot$n" -ErrorAction SilentlyContinue }
    Remove-ItemProperty $k UseFilter -ErrorAction SilentlyContinue
    ```

A start to the world takes about 4 minutes, and the game uses over 40 GB of memory, so run one at a time. Frame times mean nothing.

The config changes four things, so a run differs from a normal one:

- Engine Fixes uses the Windows heap (`data/ef-crt`). With its own allocator, page heap can't see the game's blocks. The copy of
  `EngineFixes.toml` there has to follow the mod's when the mod is updated.
- Bethesda.net is off: the game reads past the end of its reply at the main menu.
- `CS_PAGE_HEAP_READS=log` lets bad reads by the game, other mods and the driver go on. Set it to nothing to stop at them too.
- The hang watchdog waits 10 minutes.

Not checked: what follows from a bad read that was let through, and later reads of the same page; overruns of under 16 bytes that stay
in a block's alignment padding (noticed only when the block is freed); pools and arenas that the game, mods or we carve out of a
larger block (only the whole block is guarded); and GPU memory. The game's main, scrap, Scaleform and Havok heaps are guarded, because
Engine Fixes passes each of their blocks to the Windows heap.

## One build for several worktrees

A change that rebuilds everything (a new submodule pin, an edit to a header in the PCH) needs one full build, not one per
worktree:

1. Build one worktree with `tools\lab-build.cmd <worktree>`.
2. Check out the same commit and submodules in the next worktree. It may have commits or edits of its own on top.
3. `python tools/seed-build.py <built worktree> <next worktree> --replace` copies the build folder.
   It refuses while a build uses either folder, and when the next worktree's submodules lack files: a file checked out after the
   seed counts as changed, and everything that includes it is compiled again.
4. Build the next worktree. `--configure` is not needed, and keeps the copied objects. Don't pass `--fresh`: it deletes them. It compiles only what differs from the first, and `BuildInfo.cpp`. The step count starts at several
   hundred and drops to the real one within seconds, when the dependency checks turn out unchanged. Stop it when it goes on
   compiling files you didn't change. A dry run (`ninja -n`) can't tell: it ends at the CMake step.

The compiler writes absolute paths into the PCH, the objects and ninja's records, so a build folder normally works only where it
was made. `lab-build.cmd --configure` therefore runs the build through `tools/build-root.py`, which shows each build its own
worktree as `W:\`, on a drive letter that no other process sees. Build folders configured at their real path still build, but
can't be copied.

Paths in the PDB, in `__FILE__` and in compiler messages start with `W:\`. To step through sources in a debugger, map `W:\` to
the worktree in its source settings. Don't use `subst W:` for that while you build: `build-root.py` stops when the PC already has
a drive `W:`.

## Sharing one machine

Several people or agents can use one lab. The locks and holds are described in
[Sharing the lab](../../tools/cs-test/README.md#sharing-the-lab-holds-instead-of-messages).

- Give every stage its own name, and pass `--wait 3600` so a run waits for a free slot.
- Build through `tools\lab-build.cmd`, which waits while somebody measures.
- Measure with `run.timing = true` or a hold. Use `--set run.exclusive=true` when no other game may run.
- Set `CS_TEST_BACKGROUND=1` so runs don't take the focus.
- Stop only what you started. `status` says whose run is whose.

## Reporting a result

Give the run folder's name, the build, the mode, the graphics card, what you saw and what you did **not** test. File an issue for a
defect you leave open, with the command that shows it.
