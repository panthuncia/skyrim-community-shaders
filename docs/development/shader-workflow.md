# Shader Development Workflow

## Quick Reference

```bash
# Fast shader-only deployment (recommended for dev iteration)
cmake --build build/ALL --target COPY_SHADERS

# Full deployment (DLL + shaders)
cmake --build build/ALL --target DEPLOY_ALL

# Prove an HLSL refactor changed no behavior (compares the SPIR-V and DXIL with a git ref)
python tools/verify-shader-refactor.py package/Shaders/Foo.hlsl

# Compile every variant of a shader
python tools/validate-shaders.py --from-source --filter DiffuseIBLCS

# Build a shader to SPIR-V and DXIL, and check its push block (see "Dual-target shaders")
python tools/validate-shaders.py features/IBL/Shaders/IBL/DiffuseIBLCS.hlsl
```

## Verifying refactors

`tools/verify-shader-refactor.py` compiles a shader from a base git ref and from the working tree, to SPIR-V and to DXIL, and compares
the outputs. The base ref's whole include tree is extracted (`git archive`), so each side compiles against its own `.hlsli` headers, and
a refactor that also edits a shared header is compared correctly.

- **identical**: the same bytes, so the refactor changes nothing.
- **DIFFERS**: the script prints the lines of the disassembly that differ, to review a change that only moves instructions.

Exit codes: `0` all identical, `2` some differ, `1` compile error. The base is `merge-base(HEAD, origin/dev)`; pass `--base <ref>` for
another. The engine's shaders need `--hlsl-version 2018`. The default permutations are the stage's define alone and with `HDR_OUTPUT`,
not the shader's full set of variants: pass `-p "DEFINE OTHER=2"` for each more that matters.

## Dual-target shaders (Vulkan and D3D12)

DXC builds each shader to SPIR-V for Vulkan and to DXIL for D3D12, as `*_6_6` (`ComputeProgram`, `RasterProgram`). The shader finds its
resources through handles in a push block, which index the descriptor heap. `package/Shaders/Common/OrgResources.hlsli` makes both from
one resource list, when `CS_ORG_BINDLESS` is defined. Every graph program defines it (`src/RenderGraph/ProgramService.cpp`). The scene
renderer builds the engine's shaders without it, with `DCLF_BINDLESS`: those read the shared headers' resources from registers.

**Writing one.** List the resources once, then expand the list twice:

```hlsl
#include "Common/OrgResources.hlsli"

#define DIFFUSE_IBL_RESOURCES(X)               \
	X(SRV, TextureCube<float4>, EnvTexture, 0) \
	X(UAV, RWTexture2D<sh2>, IBLTexture, 0)    \
	X(SAMPLER, SamplerState, LinearSampler, 0)
ORG_PUSH_BLOCK(DIFFUSE_IBL_RESOURCES(ORG_HANDLE))
DIFFUSE_IBL_RESOURCES(ORG_RESOURCE)
```

The shader body does not change. Each entry is `X(kind, type, name, register number)`:

| Kind           | Becomes                                                                                                     |
| -------------- | ----------------------------------------------------------------------------------------------------------- |
| `SRV`          | `static T name = ResourceDescriptorHeap[handle]`                                                            |
| `UAV`          | as `SRV`                                                                                                    |
| `SAMPLER`      | `static T name = SamplerDescriptorHeap[handle]`                                                             |
| `CBUFFER`      | `static ConstantBuffer<T> name = ResourceDescriptorHeap[handle]`                                            |
| `LATCH`        | `static T name = ((ByteAddressBuffer)ResourceDescriptorHeap[handle]).Load<T>(offset)`                       |
| `PUSH`         | the struct itself, inside the push block                                                                    |
| `EXTERN`       | its handle; the header reads `OrgHandle_<name>`                                                             |
| `EXTERN_LATCH` | its handle and offset; the header, or the shader's `ORG_GLOBAL_LATCH_BEGIN` block, declares the `LATCH`     |
| `UNREAD`       | nothing in the push block: `OrgHandle_<name>` is a constant 0, for a header resource the shader never reads |
| `UNREAD_LATCH` | as `UNREAD`, with `OrgOffset_<name>` also 0, for a header's `LATCH` the shader never reads                  |
| `SHARED`       | three handles, in that order: `FrameBuffer`, `SharedData` and `FeatureData`                                 |

`SRV` and `UAV` cover `Texture2D`, `Texture3D`, `TextureCube` and their arrays, the `RW` textures, `(RW)StructuredBuffer`,
`(RW)ByteAddressBuffer` and typed buffers. `SAMPLER` covers `SamplerState` and `SamplerComparisonState`. `CBUFFER`, `LATCH` and
`PUSH` take a struct, and code reads its fields as `name.field`.

**The push block** is `cbuffer OrgBindings : register(b0)`: the pipeline's push constants on Vulkan, its root
constants on D3D12. It holds one `uint` handle per `SRV`, `UAV`, `SAMPLER`, `CBUFFER` and `EXTERN` entry, two (the handle,
then the byte offset) per `LATCH` and `EXTERN_LATCH` entry and four for `SHARED`, in list order, then each `PUSH` struct, each on a 16-byte
boundary. Put `PUSH` entries last.

**Which constants go where.**

- **`PUSH`**: small values fixed in the recording that change between dispatches of one pass (a mip, a slice, a step).
  They are recorded with the dispatch, so they cost no upload. Never a value that changes by frame: async epochs prepare and
  record ahead of the frame's values, and kept recordings are submitted again.
- **`LATCH`**: values that change every frame (a camera, a time, a stripe of a rolling update). In an `AnchorPasses` builder, the pass's `prepare`
  gives them and `Bind::Latch<T>()` names them ([org-passes.md](./org-passes.md#the-constants)). By hand, the client's `commit` writes
  them into its `org::LatchBlock` for the current run (`latch->WriteValue(RenderGraph::RunGate::Current(), offset, value)`), and
  `Record` names that run's region with `ShaderBindings::LatchOf(*latch, a_recording.Run(), offset)`. `AnchorPasses`' `Bind::Latch(offset)`
  does the second half for you. The recording stays the same from
  frame to frame. The struct must have the same layout packed tightly as in cbuffer packing (no member crosses a 16-byte row,
  no gaps), because DXC loads it from a raw buffer.
- **`CBUFFER`**: constants that change only with the graph's build (settings, sizes), in a graph buffer with a CBV. Also per-frame
  constants read through the latch region's own constant view (below), which `Bind::Constants<T>()` names in a builder's pass.
- **The limit.** The whole push block is at most 32 words (128 bytes), Vulkan's guaranteed push-constant size. D3D12's root
  signature holds 64 words. Handles take one word each, so a pass with 12 resources has 20 words left for `PUSH` data.
  `ShaderBindings::Words<Block>()` fails to compile above the limit, and `tools/validate-shaders.py <file>` checks the
  shader side.

**Which build a scene shader is.** `Water.hlsl`, `Effect.hlsl`, `Particle.hlsl` and `Utility.hlsl` hold several `main` functions. These defines
choose. All but the first are the scene renderer's (`src/SceneRenderer/Gpu/Pipelines/ShaderPrograms.cpp`).

| Define                 | Set for                                                       | What it changes                                                                          |
| ---------------------- | ------------------------------------------------------------- | ---------------------------------------------------------------------------------------- |
| `CS_ORG_BINDLESS`      | every graph program (`ProgramService.cpp`)                    | Resources come from handles in the push block. The engine draw families use these.       |
| `DCLF_BINDLESS`        | every scene pipeline                                          | Per-object values come from the scene's rows, by the draw's object index.                |
| `DCLF_PULLED`          | plain indirect draws                                          | The vertex stage fetches the draw's words, indices and vertices itself.                  |
| `DCLF_PULLED_ROWS`     | pulled Lighting and the feature families                      | The material and pipeline constants are read from the draw's rows.                       |
| `DCLF_PULLED_VERTICES` | unpulled vertex stages (the CPU pipeline's pushed draws)      | The vertex stage fetches its vertices through the draw's push data.                      |
| `DCLF_UNKEYED_DRAWS`   | pulled Effect, Water and Particle colour pixel stages, NVIDIA | A wave shades the pixels of several draws together, with no loop over the draws.         |

**Latched constants as a constant buffer.** On NVIDIA a raw `LATCH` load costs a memory read each time a field is used, in a loop
or in every sample. A `CBUFFER` view of the same region is read through the constant cache. Use it for a block that a hot loop reads,
and keep `LATCH` for small blocks, indexed tables and data over 64 KB:

- In a builder's pass, `Bind::Constants<T>()` does all of this. By hand, the client writes the block into its latch as usual, at an offset that is a
  multiple of 256.
- The bindings name it with `Bind::Constants(offset)` (`AnchorPasses`) or `ShaderBindings::ConstantsOf(*latch, run, offset)`. It takes
  one word of the push block, the handle, where a `LATCH` takes two.
- The shader declares `CBUFFER` and reads the fields as `ORG_CB(Name).field`. When many functions read
  them, copy them once into a `static const` struct: it is faster than reading the buffer at every use. Copy a member that holds the
  fields, not the buffer itself: DXC leaves fields of such a copy undefined in DXIL. Index arrays in the buffer, not in a copy.
- In a new constant block, list the fields once, with `CONSTANT_FIELD(type, name)` and `CONSTANT_FIELD_ARRAY(type, name, count)`, in an `.hlsli` that both the
  shader and the C++ struct expand (`package/Shaders/Common/ConstantFields.hlsli`, `src/RenderGraph/ConstantFields.h`).
  `CS_ASSERT_CONSTANT_LAYOUT(Struct, FIELDS)` then fails the build when C++ places a field elsewhere than cbuffer packing does.
  A block that no one reads field by field through such a list is a plain struct in one `.hlsli`, which `Bind::Constants<T>()` checks.
- A single number that both sides need, such as an offset, a flag or a size, gets a comment on the shader's line that names
  the C++ side: `// Mirrors kName` or `// Mirrors offsetof(Struct, field)`. `tools/check-shader-constants.py` compares the two. It reads scalars only.
- Many values and structs that both sides need go in one file that both include, as `package/Shaders/SceneRenderer/BuildDrawsLayout.hlsli`
  does for the scene's culling and `GrassLayout.hlsli` for grass, with the member types of `SharedLayout.hlsli`. Place each member at a multiple of its size, up to 16 bytes, so that no compiler moves it.

The latch owns the views: one per offset, made on first use and released with the memory after the GPU has finished with it.
`features/Screen Space GI/Shaders/ScreenSpaceGI/Constants.hlsli` is an example.

**Large constant buffers read as globals.** A shader that reads a cbuffer's fields by their bare names (Color
Grading, Depth of Field, Lens Flare) lists the fields once, as `M(type, name)` and `A(type, name, count)`, and declares them
with the `ORG_GLOBAL_*` macros:

```hlsl
#define MY_CB_FIELDS(M, A) \
	M(float4, Tint)        \
	A(float4, Weights, 3)
ORG_PUSH_BLOCK(MY_RESOURCES(ORG_HANDLE) ORG_HANDLE(LATCH, MyConstants, MyFrame, 1))
MY_RESOURCES(ORG_RESOURCE)

ORG_GLOBAL_LATCH_BEGIN(MyConstants, MyCB, 1)
MY_CB_FIELDS(ORG_GLOBAL_MEMBER, ORG_GLOBAL_ARRAY)
ORG_GLOBAL_LATCH_END(MyConstants, MyFrame, 1)
#define ORG_GLOBAL_LATCH MyFrame
MY_CB_FIELDS(ORG_GLOBAL_STATIC, ORG_GLOBAL_STATIC_ARRAY)
#undef ORG_GLOBAL_LATCH
```

This is `struct MyConstants`, a `LATCH` named `MyFrame`, and one static per field copied from it, so the shader body reads the
fields by their plain names. The latch is not in the resource list; the push block names it with `ORG_HANDLE(LATCH, ...)`. Members outside the
field list (Depth of Field's `OrgResetFocus`) go between it and `ORG_GLOBAL_LATCH_END`. The shader invokes the field list itself.

**Not covered.** Resource arrays (`Texture2D t[4]`) and append/consume counters.

**Resources that headers declare.** A header used by several shaders declares its own resource with `ORG_RESOURCE` (as
`IBL/IBL.hlsli` and `Common/Skylighting.hlsli` do for the deferred composite). The shader lists it as an `EXTERN`
entry. Its handle must exist before the header is included, so such a shader expands its push block first, then includes
the headers, then expands its own declarations.

Headers that many shaders include declare their resources with `ORG_HEADER_SRV(type, name, register)` instead:
`SharedData::DepthTexture` (t17), Light Limit Fix's `lights`, `lightList`, `lightGrid`, `LocalShadows` and `LocalShadowMaps`
(t35-t37, t102, t103), IBL's `EnvIBLTexture` and `SkyIBLTexture` (t76, t77), Terrain Shadows' `ShadowHeightTexture` (t60) and
Cloud Shadows' `CloudShadowsTexture` (t25). The scene renderer's builds bind them at those registers.
A graph shader that defines `ORG_HEADER_RESOURCES` before including `Common/OrgResources.hlsli` reads them from the
heap, and lists, as `EXTERN` entries, every one of them that the headers it includes declare (the height fog's
`VolumetricFogLightScatteringCS.hlsl` is the example).

Under `ORG_HEADER_RESOURCES` two headers declare a latch instead of a register-bound buffer: Light Limit Fix's strict lights
(`StrictLightData`, b3) and ShadowSampling's directional shadow record (`DirectionalShadowLight`, t98, read as
`DirectionalShadowLights[0]`). A shader that reads one lists it as `EXTERN_LATCH`, and its pass writes the latch (the water family
does both). Every header resource, latch or not, that a shader's headers declare under its defines but its body never reads is an
`UNREAD` or `UNREAD_LATCH` entry: it costs no push block word, its handle is a constant 0, and DXC drops the declaration. A header
resource missing from the list is a DXC error (`use of undeclared identifier 'OrgHandle_<name>'`), which stops the
game, so check the shader with the defines its program really gets: its own, plus every loaded feature's define
(`State::GetCommonDefines`). With all of them, ShadowSampling also includes Volumetric Shadows (t18) and IBL (t76, t77).

**The shared constant buffers.** `FrameBuffer` (b12), `SharedData` (b5) and `FeatureData` (b6) are
declared with the `ORG_SHARED_*` macros (`Common/NamespacedCBuffer.hlsli`). A graph shader that defines `ORG_SHARED_CONSTANTS` before including
`Common/OrgResources.hlsli`, and puts `X(SHARED, ConstantBuffer, Shared, 0)` first in its list, reads them from the heap:
each becomes a struct read as a `ConstantBuffer` through its handle, and aliases give the members back their names.
Shader bodies read `SharedData::BufferDim` and the rest unchanged. A `bool` member is declared
`ORG_SHARED_BOOL`: a `uint` in the struct, since DXC emits invalid SPIR-V for a `bool` read from a `ConstantBuffer<T>`.
The C++ side is `src/RenderGraph/SharedConstants.h`: a frame anchor client sets `ClientDesc::sharedConstants`, its passes
declare the buffers with `SharedConstants::Declare` and fill the three handles with `SharedConstants::Index`.

```hlsl
#define ORG_SHARED_CONSTANTS
#include "Common/OrgResources.hlsli"
#define MY_RESOURCES(X)                  \
	X(SHARED, ConstantBuffer, Shared, 0) \
	X(SRV, Texture2D<float4>, InputTexture, 0)
ORG_PUSH_BLOCK(MY_RESOURCES(ORG_HANDLE))
#include "Common/SharedData.hlsli"
MY_RESOURCES(ORG_RESOURCE)
```

A graph shader without `ORG_SHARED_CONSTANTS` still builds, as long as it does not read them.

**The C++ side** (`src/RenderGraph/ShaderBindings.h`). Mirror the push block in a struct, fill the handles from the pass's
declared views at record time, and push it:

```cpp
struct DiffuseIBLBlock
{
	ShaderBindings::Handle envTexture, iblTexture, linearSampler;  // list order
};

// Setup: the program, and a sampler kept while the program lives.
// Queue builds it off the render thread, and a failed build is fatal. A program that follows a setting uses Frame::DeclareProgram.
program = RenderGraph::Programs::Queue("IBL",
	ComputeProgram::Desc{ .source = "IBL/DiffuseIBLCS.hlsl", .constantWords = ShaderBindings::Words<DiffuseIBLBlock>() });
sampler = ShaderBindings::Sampler(ShaderBindings::SamplerPreset::LinearClamp);

// Record.
const DiffuseIBLBlock block{ a_recording.Index(a_bindings.env), a_recording.Index(a_bindings.ibl), sampler.Index() };
program.Get()->Dispatch(a_recording, ShaderBindings::Data(block), 1, 1, 1);
```

A `LATCH` entry is a `ShaderBindings::Latch` member (two words) in list order. A `PUSH` struct is an `alignas(16)` member
after the handles. Raster passes give `ShaderBindings::Data(block)` as
`RasterProgram::DrawDesc::constants`.

**Validating.** `tools/validate-shaders.py <file>` (see Quick Reference) builds one shader to SPIR-V and DXIL with `CS_ORG_BINDLESS` and
checks the push block's size. `-D NAME[=VALUE]` adds a define, for a shader's permutations (the composite:
`-D INTERIOR -D SSGI`). The `features` set also builds `tests/Shaders/OrgResourcesSampleCS.hlsl`, which uses every kind and resource type,
`tests/Shaders/OrgSharedConstantsSampleCS.hlsl` (the shared constant buffers and an `EXTERN` entry), and the feature template's shader.
For a file it includes `package/Shaders` and every `features/*/Shaders`, as `Data/Shaders` merges
them. It finds `dxc.exe` in the Vulkan SDK (`VULKAN_SDK` or `C:\VulkanSDK\*`).

## Overview

Two deployment targets for different workflows:

- **`COPY_SHADERS`** - Fast shader-only deployment (seconds)
- **`DEPLOY_ALL`** - Full build + deployment (minutes)

With `AUTO_PLUGIN_DEPLOYMENT=ON`, building the plugin alone (`--target CommunityShaders`) deploys too:

- its DLL and PDB, on every link;
- the changed shaders (`DEPLOY_SHADERS`), copied straight from `package/Shaders` and every feature's `Shaders` folder,
  whenever an `.hlsl` or `.hlsli` changed.

So the deployed DLL and shaders match after any plugin build. `DEPLOY_SHADERS` does not go through the AIO staging,
whose rules depend on the plugin. CMake takes the deploy targets from `CommunityShadersOutputDir` and caches them (`CS_DEPLOY_DIRS`), so
a later configure from a shell without the variable keeps them.

### Requirements

- Must have `AUTO_PLUGIN_DEPLOYMENT=ON` in your CMake preset
- Must have `CommunityShadersOutputDir` environment variable set to your Skyrim directory

### Usage

#### Manual

```bash
# Fast iteration: Only copy changed shaders to game directory
cmake --build build/ALL --target COPY_SHADERS

# Or in Visual Studio: Right-click "COPY_SHADERS" target -> Build

# Full deployment (same as running cmake --build with no target):
cmake --build build/ALL --target DEPLOY_ALL
```

#### Automatic (VSCode)

You can configure VSCode to automatically deploy shaders when you save `.hlsl` or `.hlsli` files using the [RunOnSave](https://marketplace.visualstudio.com/items?itemName=emeraldwalk.RunOnSave) extension.

**See [VSCode Setup](./vscode-setup.md) for complete configuration instructions.**

### Prerequisites

1. Run `cmake --preset ALL-WITH-AUTO-DEPLOYMENT` at least once to create build directory
2. Set `CommunityShadersOutputDir` environment variable to your Skyrim `Data` directory
3. Ensure `AUTO_PLUGIN_DEPLOYMENT=ON` in your CMake preset

### What COPY_SHADERS does

1. ✅ Transforms shaders from source layout → game layout (via AIO staging)
2. ✅ Copies only changed shader files (incremental robocopy)
3. ✅ Deploys to `$CommunityShadersOutputDir/Shaders`
4. ❌ Does NOT build the DLL
5. ❌ Does NOT deploy non-shader files

### Target Comparison

| Target            | Builds DLL | Copies Shaders | Use Case              |
| ----------------- | ---------- | -------------- | --------------------- |
| `COPY_SHADERS`    | ❌         | ✅             | Fast shader iteration |
| `DEPLOY_ALL`      | ✅         | ✅             | Full deployment       |
| `prepare_shaders` | ❌         | ✅ (AIO only)  | CI validation         |
