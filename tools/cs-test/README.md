# cs-test

Runs Community Shaders game sessions, several at once, and reports a definite outcome for each. Every game runs in a lab slot: a copy
of the game built from the Mod Organizer 2 profile (see [Lab](#lab)). To set it up on a machine, or to choose a tool for a problem, start
with [devtools.md](../../docs/development/devtools.md). The contract with the game is in [testing.md](../../docs/development/testing.md).

`<root>` is `CS_TEST_ROOT` (runs, stages, locks, references), `<lab>` is `CS_TEST_LAB` (the slots), `<MO2>` is `CS_TEST_MO2`. Their
defaults are one development machine's (`cstest/paths.py`). `<root>\lab\settings.json` holds a machine's other settings: `slots` and
`extra` (see [Configs kept elsewhere](#configs-kept-elsewhere)). It needs Python 3.13 and nothing else; the tests need pytest.

## Commands

```
python tools/cs-test/cs_test.py <command>

stage <worktree|aio folder> --name p35 [--preset Dev-Fast] [--base-aio DIR] [--pdb] [--no-address-audit] [--wait S]
run <config>[+<config>...] [--stage p35] [--set key=value]... [--label x] [--dry-run] [--wait S] [--slots N] [--hold-owner NAME] [--no-hold]
sweep <config> --base "features.*=false" --vary features.Skylighting,features.ScreenSpaceGI [--mode on-one|off-one] [run options]
compare <run A> <run B> [--no-shots] [--no-memory]
ref accept <run> [--shot NAME]... | ref check <run|png> [--against <png|run|key>] | ref list
status
hold take --owner NAME --minutes N [--reason TEXT] [--pid PID] | hold release --owner NAME | hold status | hold wait [--owner NAME]
roster | roster set <name> active|finished ["<note>"]
restore
```

- **stage** mirrors a build into the MO2 mod `CS AB <name>`. From a worktree it takes `build/<preset>`'s DLL, PDB, crash helper and
  Agility SDK, and the shaders of `package` and every feature; the first stage of a name needs `--base-aio` for the files a DLL build
  lacks. From an AIO folder it takes everything. A worktree's Address Library ids are checked first. `<root>\stages\<name>.json` records
  the git shas and the DLL's hash and time: read them in the output, since staging does not build.
- **run** prints the config's difference from `base`, runs it, prints one summary line and writes `result.json`. The exit code is 0 only
  for `passed`. `--dry-run` prints the resolved JSON and touches nothing.
- **sweep** makes a base run, then one run per key with that key turned on (`on-one`) or off (`off-one`).
- **compare** shows two runs' outcomes, config differences, milestone times and error kinds, and compares their shots and memory.
  `shotdiff.py a.png b.png [diff.png]` and `compare.py <run>...` (memory at each `mark`, from runs with `CS_AB_PROBE=1`) also run
  alone, and `perfwindow.py <run>...` prints the frame rate between the marks `start` and `end`.
- **status** shows the slots, the locks, the running games and the shader caches' generations.
- **restore** puts back the mod that an older version of this tool swapped in MO2's mod list.

A run folder is `<root>\runs\<MMdd-HHmmss>-<stage>-<config>[-<label>]`.

## Configs

Configs are `configs/*.toml`. `a+b` applies `a`, then `b`; `extends = ["base"]` pulls a file in first, once. Each `--set` follows, in order.

- Tables merge key by key. Lists and `steps` are replaced whole, so only the last config's steps run.
- `--set` values are TOML when they parse (`true`, `12`, `[...]`), else plain text: `--set game.save=MySave`,
  `--set 'steps=[{at="world-ready", frames=5, do="exit"}]'`.
- A switch goes in `[env]` by name, as in the game's table (`src/Utils/SwitchTable.h`); `--set CS_DCLF_CULL=frustum` sets one for a run.
  `true` and `false` are written as `1` and `0`. `[features]` turns features off or on at boot. An unknown key, `CS_*` switch or feature is a config
  error before launch.
- `<root>` in a switch's value becomes the lab root.

Each file's first lines say what it covers and what a failure looks like. Put a mode first: `native-vulkan+quick`.

| Group                 | Configs                                                                                                                                                                                                                         |
| --------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Modes                 | `native-vulkan`, `native-d3d12`; `native-vulkan-lockstep`, `native-d3d12-lockstep` (no render thread)                                                                                                                           |
| Shared                | `base`; `make-calm-save` makes the save it loads                                                                                                                                                                                |
| First look            | `quick` (one shot at the save), `native-tour` (cells and menus), `native-interior`, `quit-cycles` (to the main menu and back, five times), `load-questions` (menus that wait during a load)                                     |
| Views and menus       | `first-person-switch`, `fp-spells`, `menu-scenes`, `menu-main`, `menu-underlay`, `menu-filters`, `menu-window-resize`, `map`, `map-close`, `map-local-interior`, `map-local-pbr`, `cs-editor`                                   |
| Window and output     | `window-resize-stress-taa`, `tabout`, `upscale-quality`, `upscale-slots`, `fg`, `hdr`                                                                                                                                           |
| Water, sky and light  | `river`, `water-pitch`, `underwater`, `sky-native`, `clouds`, `storm-replacement`, `rain`, `llf-local-shadows`, `interior-sun-windows`, `interior-sun-openings`, `emat-terrain-vt`                                              |
| Threads and streaming | `lane-tour`, `lane-combat`, `lane-slow`, `switchin-stress`, `vram-stream-budget`                                                                                                                                                |
| Settings              | `feature-toggles`, `feature-toggles-post`, `effects11`, `effects11-arrays`, `shader-reload`                                                                                                                                     |
| Other plugins         | `compat-imgui2` (needs the mods it names), `compat-foreigndepth`, `compat-foreignapi`, `compat-foreigncompute`, `compat-presenthook`, `vram-pie`                                                                                |
| Ray scene             | `ray-scene`, `ray-scene-whiterun`, `ray-scene-dragonsreach`, `ray-scene-surfaces`, `ray-scene-poses`, `ray-scene-lod`, `ray-scene-grass`, `ray-scene-tree-lod`, `ray-scene-budget`; `ray-scene-drop` over one of them must fail |
| Field capture         | `capture-engine`, `capture-cancel`                                                                                                                                                                                              |
| Flicker hunting       | `flicker-watch` (a person plays), `flickerscope-cellfly` (a flight)                                                                                                                                                             |
| Input                 | `pad` (a simulated gamepad; compose it with a mode)                                                                                                                                                                             |
| Validation and speed  | `core-validation` (needs the Vulkan SDK), `memcheck`, `page-heap`, `perf-taa`, `flight-mem-quick`                                                                                                                               |
| The tool              | `harness-selftest`                                                                                                                                                                                                              |

### Steps

`steps` is a text with one step a line: `<when> [options] <command> <argument>`.

```toml
# Riverwood's river with two DLSS qualities. Wrong: shifted, magnified or smeared reflections.
extends = ["base"]
steps = """
world-ready      pin SkyrimClear 13          # god mode, AI off, time and weather held
+20              console coc Riverwood
world-ready+60   moveto 19300 -45300 -80 look 12 0
+1               upscale dlss
+1               setting Upscaling.qualityMode=0
+400             shot river-native
+1               setting Upscaling.qualityMode=1
+1               [wait=elapsed wait_s=6] shot river-quality
+10              exit
"""

[expect]
reach = "world-ready"
shots = ["river-native", "river-quality"]
```

- **When.** `+N` is N updates after the step before. `<milestone>` or `<milestone>+N` counts from the milestone's first occurrence after
  the step before: `plugin`, `data-loaded`, `shaders-ready`, `main-menu`, `pipelines-ready`, `load-start`, `loading-screen`,
  `held-frame`, `world-ready`. Every load reaches `load-start` and `world-ready` again, so a step after a `coc` or `load` uses
  `world-ready+N`: 400 for a shot, since the fade-in takes long. A `coc` to where the player stands is no load.
- **Options** in brackets hold the step longer. `wait=elapsed wait_s=6` is a pause of 6 seconds; `wait=settled`, `shaders`, `defines`,
  `capture-done`, `signal:<n>` and the others in `WAITS` (`cstest/config.py`) wait for that state, at most `wait_s` seconds.
  `await=adopted` waits until the frame graph holds the step before's change.
- **Drawn frames.** `+N` counts game updates, and a slow GPU draws far fewer frames: 400 updates are about 20 frames at 3 fps. So a `shot`
  waits until 120 frames were drawn since the last load or move, which lets lighting settle. `drawn=<n>` sets that number for any step, and
  `drawn=0` takes an early shot. `wait=drawn:<n>` waits for n drawn frames since the step before. The log names each shot's count.
- **Argument.** The rest of the line. `#` after a space starts a comment; an argument that holds ` #` is written as a JSON string.
- **Commands** are registered in `src/Testing/`. The common ones: `console`, `shot`, `burst`, `mark`, `exit`, `menu <name>=show|hide`, `key`,
  `mouse`, `pov`, `weather`, `setting <Feature>.<key>=<value>`, `upscale`, `fg`, `hdr`, `window <w>x<h>`, `cs-menu`, `load`, `save`, `fly`,
  `capture`, and `<owner>:<name>` or `call <owner>.<name>[=<arg>]` for a feature's own (`org:rebuild`, `dclf:tex-stats`).

Three commands stand for the console steps most configs share (`cstest/steps.py`):

| Line                                              | Steps                                                                                                                |
| ------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------- |
| `pin [<weather> <hour>]`                          | `tgm`, `tai`, `tcai`, time stopped, the hour and the weather when given, full health, the Health Low tutorial closed |
| `moveto <x> <y> <z> [look[+N] <pitch> <heading>]` | `player.setpos` for each axis, then `player.setangle` N updates later (1)                                            |
| `face <pitch> <heading>`                          | `player.setangle` for both                                                                                           |

`[[steps]]` tables with `at`, `frames`, `do`, `arg`, `wait`, `wait_s`, `await` and `drawn` mean the same and still load.

**A held spell needs the AI on.** `pin` and `tai` stop the game's update of the player's caster too: the hand keeps its casting pose, and the
stream ends within a second or so. Put `console tai` after `pin`, and read the `[TEST] cast at` lines, which `cast` logs twice a second: the
caster's state, the spell's projectiles and the hand's art as the game has them.

**Pin the scene** of a config with shots: guards and animals move, and the clock and the weather run. `game.god_mode`, on in `base`, puts
a `tgm` at world-ready unless the steps have one of their own. `game.survival_prompt`, off in `base`, keeps Survival Mode's question from
pausing a new game, in Release builds too.

**A flight** is `fly <signal>:<speed>:<height>:<x,y;...|random:<seed>:<legs>>`. Its options `:from=`, `:for=`, `:settle=`, `:start=<signal>` and
`:marks=<signal>@<s>,...` replay a part and give signals on the way. `--set fly.segment=N` flies only the Nth 20 seconds
(`fly.segment_s`); `fly.from_s` and `fly.for_s` name the part directly.

### Files a run gets

- `[saved_settings."Screen Space GI"]` is merged into the slot's saved settings, by section of `SettingsUser.json`.
- `[prefs_ini.Display]` and `[game_ini.General]` set values in the slot's `SkyrimPrefs.ini` and `Skyrim.ini`.
- `game.data_files = ["fx-adapt"]` copies `data/fx-adapt` into the slot's Data, and turns on a plugin at its root. `isw-dragonsreach` is
  written by `data/make_isw_plugin.py` and `data/make_isw_mask.py`, `texture-takeover` by `data/make_texture_takeover.py`.
- `game.mods_off` and `game.mods_on` turn mods of the profile off, and mods it leaves disabled on, with their plugins after the
  profile's. A missing master stops the run. Other plugins' logs are then kept in `<run>\skse\`.
- `game.save` names a save, and turns the mod `game.autoload_mod` off. `"none"` loads none: start from the main menu with a `coc`.
- `game.uncapped = true` removes SSE Display Tweaks' limit and makes the run exclusive.
- `game.frame_limit = 60` sets its limit instead, with vsync off.

All of it is the slot's own, and the next run in the slot starts clean.

`[first]` plays another game before the run's, for what a game finds of the one before it: the same game with `first.env` on top and
`first.steps`. It ends by itself, or is killed once its log holds `first.kill_at_log`.

### Expectations

`[expect]` is checked after a run that the game itself calls passed.

| Key                                 | Fails the run when                                                                                                                                                                                   |
| ----------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `reach`                             | the milestone was never reached                                                                                                                                                                      |
| `shots`                             | a shot is missing                                                                                                                                                                                    |
| `no_log`, `log`                     | a text is in the logs, or is in none (Community Shaders', DXVK's; `log` reads other mods' too). Some texts fail every run: `ALWAYS_NO_LOG` in `cstest/runner.py`                                     |
| `graph_frames.min`                  | a client ran on the graph in fewer frames: `{ "cs.ssgi" = 300 }`                                                                                                                                     |
| `shot_refs`                         | a shot looks grossly different from its reference (below)                                                                                                                                            |
| `flicker`                           | a burst flickers (below)                                                                                                                                                                             |
| `flicker_scope`                     | FlickerScope found more than `max_events` (below)                                                                                                                                                    |
| `shot_pairs.<name>`                 | shots `a` and `b` differ in `region`: more than `max_off` of its cells moved by `cell_off`, or its mean by `max_mean`. `min_off` asks for a difference; `exposure = true` evens out brightness first |
| `capture_sections`, `capture_files` | the run's capture says something else of a section (`"frames.csv" = "ok"`), or a file does not match the expressions (`!` before one: must not match)                                                |
| `capture_engine`                    | the capture's `engine/` files are not whole, or lack the wait described                                                                                                                              |
| `streaming`                         | the `dclf:tex-stats` samples passed the memory target, or textures did not come back (`cstest/streaming.py`)                                                                                         |
| `holders`                           | the `holders-json` censuses hold more than allowed (`cstest/holders.py`, [render-thread.md](../../docs/development/render-thread.md))                                                                |
| `live_frames`                       | two frames that many apart are the same picture                                                                                                                                                      |

Name a check's success line in `log`: a check that never ran logs no failure.

### Reference shots

A reference belongs to a run name and a shot: `native-vulkan+quick/start`. References depend on the machine's mods and saves, so
they are not in the repository. They are PNGs in `<root>\refs`, listed in `refs.json` beside them (`CS_TEST_REFS` names another list).

- Look at a run's shots, then `ref accept <run>` makes them the references. Nothing accepts one by itself.
- A shot without a reference is logged and does not fail the run. `--set expect.shot_refs=[]` turns the check off.
- With `CS_TEST_MO2` naming another instance, the keys start with that instance's folder name.

The check is coarse, since two runs of one build differ in poses, wind and exposure. It compares brightness and detail in 16x9 tiles, and
finds a black frame, a world in a corner or a missing layer, not a wrong shade (`cstest/shotref.py`).

### Bursts and flicker

`burst <name>:<count>` captures 3-600 consecutive rendered frames, for flicker that lasts one frame. `:grid` keeps no PNGs. `@<target>`
after a `burst` or `shot` captures an engine render target instead: a name (`main`, `normal`, `motion`, `shadowmask`, `indirect`, ...) or an
index into `RE::RENDER_TARGETS`. The copy is made after the frame's last pass. `shadowmask`, `indirect` and a few others live only within
the frame, so other passes may have reused their memory by then. The step refuses such a target unless the configuration gives it memory
of its own:

```toml
[env]
ORG_FRAME_PLACEMENT_EXCLUDE_NAMES = "Engine::kSHADOW_MASK"
ORG_FRAME_PLACEMENT_EXCLUDE_MODE = "1"
```

```toml
[expect.flicker]
max_spike = 20            # the worst tile's jump that comes back within two frames, 8-bit luma
max_tiles = 8             # tiles with two or more such events
[expect.flicker.bursts.river]
max_spike = 35            # this burst's own limit
max_unsettled = 0.1       # the share of tiles off the last frame: a wrong state that holds, as after a menu closes
```

- `<run>\bursts\<name>\` has `burst.json`, `grid.bin` and the PNGs around the worst spikes (`keep_pngs = true` keeps all).
- Real motion spikes too, such as a water wheel: a still scene stays under 5, a flickering river reaches 54.
- Capturing costs frame time: compare `pre_frame_ms` and `burst_frame_ms` before you read a pacing-sensitive result.
- `python -m cstest.flicker <run>` (from `tools/cs-test`) scores a run again.

**Flicker watch.** `flicker-watch <name>[:<threshold>][:record]` scores every frame until the game exits, for a run that a person plays
(`run.interactive = true`, or the config `flicker-watch`). Each event is a log line, a line in `events.jsonl` and PNGs of the frames around it.
It needs a steady view. For a defect seen while turning, script a camera that comes back to the same views,
`mouse sweep:<counts>:<frames>:<passes>` (`sweep-pitch:` up and down), add `:record`, and run `python -m cstest.revisit <run>`: it lists the
frames that differ from others drawn from the same camera.

### FlickerScope

`flicker-scope <name>[:<option>]...` finds one-frame flicker under a moving camera. It keeps the last frames on the GPU, aligns them with the
motion vectors and reports what changes and comes back. It can run through a whole flight. Graph modes only, not in Release builds.
`flicker-scope-stop <name>` ends it, and so does `exit`.

| Option                                                                       | Meaning                                                                                                                               |
| ---------------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------- |
| `source=<target>`                                                            | `clean` (the frame before the UI, the default), `main`, `normal`, `motion`, `shadowmask`, `sao`, `indirect`, `vl`, `ssr`, or an index |
| `motion=mv`, `camera`, `none`                                                | aligned by motion vectors (the default), by depth and camera (exact for what doesn't move), or not at all                             |
| `hold=<1-8>`                                                                 | the longest change that still counts, in frames (3)                                                                                   |
| `floor=<f>`, `ratio=<f>`                                                     | the smallest change that counts (0.05), and how far over the place's usual noise (4)                                                  |
| `area`, `strong`, `minratio`, `blink`, `isolation`, `warm`, `scale`, `depth` | the finer gates; `Desc` in `src/FlickerScope/FlickerScope.h` explains each                                                            |
| `inject[=<seed>]`, `period=<frames>`, `kinds=<bits>`                         | draws known artifacts into its own copy, to measure how many it finds                                                                 |
| `record`                                                                     | keeps every readback in `features.bin`                                                                                                |

`<run>\flickerscope\<name>\` has `events.jsonl`, `crops/`, `summary.json` and `fingerprint.bin`. `[expect.flicker_scope]` takes `max_events`, `kinds`,
`instance`, `min_recall`, `max_false_per_min` and `deterministic_vs`. From `tools/cs-test`:

```
python -m cstest.flickerscope <run>... [--watch <name>]    # events, strongest first; --watch compares with a flicker watch
python -m cstest.flickerdiff <run A> <run B>               # which events come back in a second run
python -m cstest.flightpath <run> [--events]               # which flight segment they are in, and how to replay it
```

### Configs kept elsewhere

A config of one investigation, or one that needs a private save, does not belong in the suite. Keep it in a folder laid out like
this one, and name it by its path:

```
python tools/cs-test/cs_test.py run native-vulkan+C:/mine/cs-test/configs/my-bug.toml --stage p35
```

- What it extends is looked up here first (`base`), then beside it. The run's name uses the file's name alone.
- `C:/mine/cs-test/data/<name>/` works for `game.data_files`.
- `C:/mine/cs-test/cstest/extra_*.py` are loaded with it. They can add checks, config keys, recorders beside the game and commands
  (`cstest/extras.py`).

`CS_TEST_EXTRA` (paths separated by `;`), or `"extra": ["C:/mine/cs-test"]` in `<root>\lab\settings.json`, adds a folder for every command.
Its configs then need no path, and its keys and commands work with this suite's configs.

## Lab

`<lab>` is on the game's drive, so that its files can be hard links:

- `mods\`: copies of the profile's enabled mods and of MO2's overwrite, brought up to date by each run.
- `slots\<n>\game\`: a game folder with MO2's view of Data: the game's, each enabled mod by priority, the staged build, overwrite. Whatever a
  game may write is a copy; the rest are hard links. The run never writes through a link.
- `slots\<n>\home\`: the slot's Documents and AppData, with the INIs, the one save it loads, `plugins.txt` and the logs.
- `ShaderCaches\<stage>\`: each stage's shader cache. A run starts from it and puts its own copy back, however it ended.

Nothing outside the lab changes: not MO2, not the installed game, not your INIs or saves.

**The helper.** `lab\plugin\build.cmd` builds `!CSTestLab.dll`, which goes into every slot. It points the game and its plugins at the slot's home,
lets several games start, reports how far loading came, and records who touched the cursor or the focus.

**Slots.** `--slots`, `CS_TEST_SLOTS` or `slots` in the settings (3) is how many runs go at once. Without a free slot a run is refused, or
waits up to `--wait S`. A run with `run.exclusive` or `game.uncapped` takes every slot. Only one run with frame generation goes
at a time, since two hang the GPU.

**Shader caches.** Reuse a stage name whose cache is recent, or take a new name: its cache starts as a copy of its `--base-aio` stage's, or else the newest one. A run that timed
out while it compiled kept what it had, so run it again. `build.shader_cache = "cold"` starts from nothing and `"private"` from the stage's
cache; both keep nothing. `cache.json` in the run folder says what was used.

**Your desk.** Background runs open their window behind yours and never take the focus or the mouse; one that does fails, and names the
module that did it. An exclusive run focuses its game unless `CS_TEST_BACKGROUND=1`. Displays may sleep during a run
(`CS_TEST_KEEP_DISPLAY_ON=1` keeps them on). `expect.focus_windows` lists the window classes a mod may open in front.

**Other game versions.** Set `CS_TEST_MO2`, `CS_TEST_LAB` and `CS_TEST_DOCUMENTS` to another instance's. The slots' locks are shared through `<root>`.

**Without Community Shaders.** `build.cs_off = true` leaves the build out, for a load check of other mods: no steps and no shots, passed after
`build.cs_off_s` seconds in the game.

## Sharing the lab: holds instead of messages

Timing runs need quiet CPUs, and builds make them noisy. A hold settles it without anyone asking.

- **Build** with `tools\lab-build.cmd <worktree>` from the main checkout. It waits while a timing run holds the lab, builds at low priority, and
  lets one build at a time into a folder. Never run ninja there by hand or delete `<dir>.lock`: two builds damage the dependency log.
- **A timing run** (`run.timing = true`, such as `perf-taa`) takes the hold for its own length, under its stage's name or `--hold-owner`.
- **For a block of timing runs,** take the hold yourself and give every run the same owner:

    ```
    python tools/cs-test/cs_test.py hold take --owner fog --minutes 40 --reason "perf-taa A/B"
    python tools/cs-test/cs_test.py run native-vulkan+perf-taa --stage fog --hold-owner fog
    python tools/cs-test/cs_test.py hold release --owner fog
    ```

A hold lasts at most 60 minutes, and ends with the process its `--pid` names. `hold status` shows it and who waits. `roster` lists the people or
agents at work; one listed as finished takes no hold. Both are files in `<root>\lab`.

## What a run does

1. Takes a slot. A lock whose process is gone is taken over.
2. Builds the slot's game folder and home, and copies the stage's shader cache in.
3. Starts SKSE's loader in the slot, one game at a time until every plugin has loaded. Steam must be running.
4. Watches the game's status file until the game says how it went, or it is `never-launched`, `crashed`, `never-loaded`, `hang` (the status
   file stopped) or `timeout`. The game runs above normal priority, so a build beside it does not starve it.
5. Dumps a game that has to be stopped (`CommunityShaders-Kill-*.txt`, `.dmp`), then kills it by its PID. If cs-test itself is killed, its game goes too.
6. Collects the logs, shots, dumps and captures, checks the expectations and writes `result.json`.

"Passed" means only that nothing checked was wrong. Look at the shots.

`result.json` also has `cpu_load` (seconds other processes saturated the CPUs, named in the summary from five on), `gpu_ledger` (GPU
memory findings, in builds with `CS_GPU_LEDGER`), `detectors` (misplaced engine reads) and `shader_cache`.

## Tests

```
python -m pytest tools/cs-test/tests -p no:anyio
```

They use temp folders only, never MO2, the game or the lab.
