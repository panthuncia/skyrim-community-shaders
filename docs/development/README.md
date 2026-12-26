# Development Documentation

## Your first day

1. **Build.** The [README](../../README.md) lists what to install. Then run `./BuildDev.bat` once: it makes the DLL and the full mod folder. After
   that, `./BuildDevFast.bat` builds the DLL alone and is the fastest.
2. **Read [Engine rules](./engine-rules.md).** One page: the threads, what may wait, how data crosses threads, and which helper to use.
3. **Start the game** with your build and look at a place you know. [Debugging](./debugging.md) says how to choose the mode.
4. **Copy [the feature template](../new-feature-template/NewFeatureReadme.md)**, register it, and see it change the picture.
5. **Read [Writing ORG passes](./org-passes.md)** while you turn the template into your own feature.

## What to read for a task

| You want to | Read |
| --- | --- |
| Add a feature | [Feature template](../new-feature-template/NewFeatureReadme.md), then [Writing ORG passes](./org-passes.md) |
| Port a feature written for D3D11 | [Porting a feature](./porting-features.md) |
| Write or change a shader | [Shader rules](./shader-rules.md), [Shader workflow](./shader-workflow.md) |
| Draw scene objects from your own cameras | [View sets](./view-sets.md) |
| Use game data in a pass | [Writing ORG passes](./org-passes.md#game-data-for-a-pass), [Engine mirror rule](./engine-mirror.md) |
| Hold a pointer to an engine object | [Lifetimes](./lifetimes.md) |
| Change threading, snapshots or interpolation | [Native render thread](./render-thread.md) |
| Change the scene renderer | [DCLF architecture](./dclf-architecture.md), [DCLF layout](./dclf-layout.md) |
| Fix a flicker, crash or slow frame | [Debugging](./debugging.md) |
| Run the game from a script | [Developer tools](./devtools.md), [Testing](./testing.md) |
| Support another mod | [Mod compatibility](./mod-compatibility.md), [Known mod issues](./known-mod-issues.md) |

## All pages

- **[Engine rules](./engine-rules.md)** - The rules every change to the renderer follows, the threads, and which helper to use
- **[Lifetimes](./lifetimes.md)** - Who may hold engine objects, and where they are released
- **[Known mod issues](./known-mod-issues.md)** - Defects that come from other mods
- **[VSCode Setup](./vscode-setup.md)** - IDE configuration, extensions, and auto-deploy
- **[Debugging](./debugging.md)** - Start here when something looks wrong, is slow or crashes: the workflow, which tool to use, crashes, and the Address Library audit
- **[Shader Workflow](./shader-workflow.md)** - Fast shader iteration and deployment
- **[Writing ORG passes](./org-passes.md)** - How to write and schedule render-graph passes in CS: the pass contract, scheduling, recording ahead and on workers, resources, readback, synchronization rules, worked examples
- **[Porting a feature from D3D11](./porting-features.md)** - For a feature that works in D3D11: what changes, the order of work, reaching the scene shaders, and what usually goes wrong
- **[View sets](./view-sets.md)** - Drawing every scene object in a set of view bits from your own cameras: registering a set, its pipeline rule, targets, face culls and scheduling
- **[Ray scene](./ray-scene.md)** - The acceleration structure of the static world: what it holds, how it is built within a budget, and how it is checked
- **[Shader rules](./shader-rules.md)** - Correctness and performance rules for native-path shaders, per GPU generation: early exits, helper lanes, early depth, constants, descriptor indexing, unwritten reads, waves, precision
- **[Build speed](./build-speed.md)** - Why incremental builds are fast (unity batches, the render-graph PCH, narrow headers) and the rules that keep them fast
- **[Nsight Perf](./nsight-perf.md)** - GPU hardware counters per render pass, D3D11 and DXVK/Vulkan backends (Developer Tools, `NVPERF_SUPPORT`, `CS_NVPERF_*`)
- **[OpenRenderGraph in Community Shaders](./render-graph.md)** - The reference for how the graph runs: anchors, imports, publishing, native mode, switches
- **[Render graph schedule](./render-graph-schedule.md)** - The persistent schedule inspector window and the `communityshaders.schedule` DevBench tool: batches per queue, barriers, cross-queue waits and their causes
- **[DCLF architecture](./dclf-architecture.md)** - Drawcall Limit Fix's design: the frame by thread, the scene from engine events to GPU draws, ownership, shading, fades, object classes and views
- **[DCLF layout](./dclf-layout.md)** - DCLF's code layout: the folders, the extension points, the view and schedule contracts, and the rules `tools/dclf-layout-check.py` enforces
- **[Engine mirror rule](./engine-mirror.md)** - Engine memory is read only in its write hooks; downstream reads CS records. Where values come from, missing records and strict mode, the live-read census, adding a value, observe mode and the ratchet
- **[The diagnostic capture](./diagnostic-capture.md)** - What a player's capture zip holds, how to read it, what a crashed session leaves, and how a feature adds to it
- **[DCLF validation](./dclf-validation.md)** - DCLF's switches, parity checks, diagnostics and probes, how to validate a change, crash triage, and the bugs parity found
- **[Mod compatibility](./mod-compatibility.md)** - The mods checked, per group: install, load checks without CS, categories, and the `src/Compat` home
- **[External mod requirements](./external-mod-requirements.md)** - Per mod, what it would change for DCLF to draw it without workarounds (RaceMenu first)
- **[CS plugins API needs](./cs-plugins-api.md)** - What a CS plugins API needs, built on ORG's contributor ABI and SWF: the consumers per mode, the capabilities, the constraints, the `src/Compat` workarounds it would remove, open questions
- **[Native render thread](./render-thread.md)** - Native mode's render thread: frame snapshots, the game and render halves, where each part lives, the rules that keep it correct, how to test it, and what is open
- **[Developer tools](./devtools.md)** - Automated game runs: setting up cs-test, reading a run, flicker hunts, page heap and sharing one machine
- **[Testing](./testing.md)** - The contract between cs-test and the game: configurations, commands, the status file and what a run checks
- **[DCLF hot reload](./dclf-hot-reload.md)** - How a shader edit reaches the render graph's live pipelines without a restart
- **[Shader cache](./shader-cache.md)** - The V2 shader store
- **[ORG FX runtime](./org-fx-runtime.md)** - How Effects11 loads ENB-style `.fx` presets and runs them on the render graph
- **[Texture streaming](./texture-streaming.md)** - DCLF's texture streaming and its budget

## Subsystems

- **[Scene Settings Framework](./scene-settings-framework.md)** - Interior/time-of-day/weather/location setting overrides, the generated catalog, and what the port left out

## Quick Links

### Common Tasks

- **Fast shader deployment:** `cmake --build build/ALL --target COPY_SHADERS`
- **Full build with deployment:** `.\BuildRelease.bat ALL-WITH-AUTO-DEPLOYMENT`
- **Validate shader permutations:** `tools/validate-shaders.py` (see `.claude/CLAUDE.md` "Shader validation")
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

With `AUTO_PLUGIN_DEPLOYMENT`, the plugin's own build copies its DLL and PDB to every deploy target, so building just
the `CommunityShaders` target deploys it too; `DEPLOY_ALL` adds the rest of the package. The deploy targets are taken
from `CommunityShadersOutputDir` when CMake configures and cached (`CS_DEPLOY_DIRS`), so a later reconfigure from a
shell without the variable keeps them.

## Contributing

When adding new features or documentation, please keep development docs organized under `docs/development/`.
