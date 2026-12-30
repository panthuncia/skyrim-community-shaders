# Development Documentation

## Your first day

1. **Build.** The [README](../../README.md) lists what to install. Then run `./BuildDev.bat` once: it makes the DLL and the full mod folder. After
   that, `./BuildDevFast.bat` builds the DLL alone and is the fastest.
2. **Read [Engine rules](./engine-rules.md).** One page: the threads, what may wait, how data crosses threads, and which helper to use.
   The [Glossary](./glossary.md) explains the words.
3. **Start the game** with your build and look at a place you know. [Debugging](./debugging.md) says how to choose the graphics API.
4. **Copy [the feature template](../new-feature-template/NewFeatureReadme.md)**, register it, and see it change the picture.
5. **Read [Writing ORG passes](./org-passes.md)** while you turn the template into your own feature.

## What to read for a task

| You want to                                  | Read                                                                                                        |
| -------------------------------------------- | ----------------------------------------------------------------------------------------------------------- |
| Add a feature                                | [Feature template](../new-feature-template/NewFeatureReadme.md), then [Writing ORG passes](./org-passes.md) |
| Port a feature written for D3D11             | [Porting a feature](./porting-features.md)                                                                  |
| Write or change a shader                     | [Shader rules](./shader-rules.md), [Shader workflow](./shader-workflow.md)                                  |
| Draw scene objects from your own cameras     | [View sets](./view-sets.md)                                                                                 |
| Use game data in a pass                      | [Writing ORG passes](./org-passes.md#game-data-for-a-pass), [Engine mirror rule](./engine-mirror.md)        |
| Hold a pointer to an engine object           | [Lifetimes](./lifetimes.md)                                                                                 |
| Change threading, snapshots or interpolation | [The render thread](./render-thread.md)                                                                     |
| Change the scene renderer                    | [DCLF architecture](./dclf-architecture.md), [DCLF layout](./dclf-layout.md)                                |
| Change how lists, images or memory are made  | [Driver traps](./driver-traps.md), [The render graph](./render-graph.md)                                    |
| Fix a flicker, crash or slow frame           | [Debugging](./debugging.md)                                                                                 |
| Read a capture that a user sent              | [Diagnostic capture](./diagnostic-capture.md)                                                               |
| Run the game from a script                   | [Developer tools](./devtools.md), [Testing](./testing.md)                                                   |
| Support another mod                          | [Mod compatibility](./mod-compatibility.md)                                                                 |

## All pages

**The engine**

- **[Engine rules](./engine-rules.md)** - The threads, the rules every change to the renderer follows, and which helper to use
- **[Glossary](./glossary.md)** - The words this code uses in a sense of its own, and where each lives
- **[The render thread](./render-thread.md)** - Snapshots, the two halves of a frame, interpolation, and the rules that keep them correct
- **[Lifetimes](./lifetimes.md)** - Who may hold engine objects, and where they are released
- **[Engine mirror rule](./engine-mirror.md)** - Engine memory is read only in its write hooks. Where values come from and how to add one

**The render graph**

- **[Writing ORG passes](./org-passes.md)** - How to write and schedule a pass, with examples
- **[The render graph](./render-graph.md)** - How the graph runs inside the game: anchors, epochs, resources, switches
- **[Render graph schedule](./render-graph-schedule.md)** - The order of the passes, their barriers and waits, and where to read them
- **[Porting a feature](./porting-features.md)** - From D3D11 to the graph: what changes, and what usually goes wrong
- **[Driver traps](./driver-traps.md)** - Driver faults that decide how lists, descriptors, images and memory are handled

**The scene renderer (Drawcall Limit Fix, DCLF)**

- **[DCLF architecture](./dclf-architecture.md)** - From engine events to GPU draws: who owns what, on which thread, in what order
- **[DCLF layout](./dclf-layout.md)** - The folders, the contracts features build on, and the layout rules
- **[DCLF validation](./dclf-validation.md)** - Switches, parity checks and probes, and how to check a change
- **[DCLF hot reload](./dclf-hot-reload.md)** - How a shader edit reaches running pipelines
- **[View sets](./view-sets.md)** - Drawing the scene from your own cameras
- **[Ray scene](./ray-scene.md)** - The acceleration structure of the world, and how to trace it
- **[Texture streaming](./texture-streaming.md)** - What is loaded at which size, and the budget

**Shaders**

- **[Shader rules](./shader-rules.md)** - Correctness and performance, per GPU generation
- **[Shader workflow](./shader-workflow.md)** - Fast iteration and validation
- **[Shader cache](./shader-cache.md)** - Where compiled shaders are kept, and when they are thrown away
- **[ORG FX runtime](./org-fx-runtime.md)** - How Effects11 runs ENB-style `.fx` presets

**Working on it**

- **[Debugging](./debugging.md)** - Start here when something looks wrong or is slow
- **[Crashes, hangs and lost devices](./crashes.md)** - What each leaves behind, the validation layers, and how to catch one
- **[Diagnostic capture](./diagnostic-capture.md)** - What a user's capture holds, and how to read it
- **[Developer tools](./devtools.md)** - Automated game runs with cs-test
- **[Testing](./testing.md)** - The contract between cs-test and the game
- **[Nsight Perf](./nsight-perf.md)** - GPU hardware counters per render pass
- **[Build speed](./build-speed.md)** - Why incremental builds are fast, and the rules that keep them so
- **[Mod compatibility](./mod-compatibility.md)** - What other plugins do to the renderer, how to report writes, known issues
- **[VSCode setup](./vscode-setup.md)** - IDE configuration, extensions and auto-deploy

## Subsystems

- **[Scene Settings Framework](./scene-settings-framework.md)** - Interior/time-of-day/weather/location setting overrides, the generated catalog, and what the port left out

## Quick Links

### Common Tasks

- **Fast shader deployment:** `cmake --build build/ALL --target COPY_SHADERS`
- **Full build with deployment:** `.\BuildRelease.bat ALL-WITH-AUTO-DEPLOYMENT`
- **Validate shader permutations:** `tools/validate-shaders.py` (see [the validation configs](../../.github/configs/README.md) and [Shader Workflow](./shader-workflow.md))
- **Create a worktree with submodules + local preset:** `pwsh ./tools/new-worktree.ps1 -Name my-branch`
- **Install optional git alias:** `pwsh ./tools/install-worktree-alias.ps1`

### Build Presets

- `ALL` - Standard build (no auto-deployment)
- `ALL-WITH-AUTO-DEPLOYMENT` - Build + deploy to game directory
- `Dev` - Optimized DLL + AIO folder (`BuildDev.bat`)
- `Dev-Fast` - Fastest iteration: /Od, DLL only (`BuildDevFast.bat`)

See `CMakePresets.json` for all available presets.

## Worktrees

Use `tools/new-worktree.ps1` when creating a new worktree for development. The script:

- Creates the worktree under a sibling `<repo>.worktrees/` directory by default
- Reuses an existing local branch or creates a new one from `HEAD`
- Runs `git submodule update --init --recursive` in the new worktree
- Copies `CMakeUserPresets.json` from the main checkout if it exists there
- Does not overwrite an existing `CMakeUserPresets.json` unless `-ForcePresetCopy` is passed

Examples:

- `pwsh ./tools/new-worktree.ps1 -Name reproj_fixes`
- `pwsh ./tools/new-worktree.ps1 -Name shader-debug -StartPoint dev`
- `pwsh ./tools/new-worktree.ps1 -Name clean-build -NoSubmodules`

If you want a Git-native command, install the optional repo-local alias:

- `pwsh ./tools/install-worktree-alias.ps1`
- Then use `git new-worktree reproj_fixes`

The alias is installed into local Git config by default, so it does not affect other users unless they opt in.

## Build Targets

| Target            | Builds DLL | Copies Shaders | Use Case               |
| ----------------- | ---------- | -------------- | ---------------------- |
| `COPY_SHADERS`    | ❌         | ✅             | Fast shader iteration  |
| `DEPLOY_ALL`      | ✅         | ✅             | Full deployment (auto) |
| `prepare_shaders` | ❌         | ✅ (AIO only)  | CI shader validation   |

## Contributing

When adding new features or documentation, please keep development docs organized under `docs/development/`.
