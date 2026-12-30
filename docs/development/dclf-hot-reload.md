# Shader hot reload

An edited shader reaches a running game without a restart. This covers every pipeline of the render graph: compute and fullscreen programs, and
Drawcall Limit Fix's (DCLF) graphics pipelines.

## Using it

Edit the file in the installed `Data/Shaders`, then do one of these:

- Turn on **Enable File Watcher** in the menu's Advanced settings. Each saved file reloads by itself.
- Press **Reload shaders** in the Shaders settings or in DCLF's menu. Both reload everything. The one in the settings also has the features draw again
  what they draw only once, such as the glint noise.
- Call the DevBench tool `communityshaders.pipelines` with `action` `reload`, and optionally `file`. `status` gives the last reload's counts and
  errors.

An edited `.hlsl` rebuilds the pipelines made from it. An include rebuilds all of them, because pipelines don't list their includes; those whose
result is the same are found quickly in the [shader cache](./shader-cache.md) and stay as they are.

The game goes on with the old shaders until the new ones are ready. A shader that does not compile keeps its old pipeline, and the log has the
compiler's message. In `CommunityShaders.log`, search for `shader reload`:

- `[ORG] shader reload asked: ...` when it starts.
- `[ORG] shader reload: N of M pipelines rebuilt (K failed, U unchanged) ...` when everything is compiled.
- `[ORG] shader reload: pipeline generation G adopted ...` when frames use the new shaders.

## How it works

`org::services::PipelineRegistry` (`extern/ORGModuleServices`) holds every live pipeline. CS has one, `RenderGraphRuntime::PipelineRegistry()`.

1. **A pipeline registers once**, with the shader files it is made from and a function that builds it again. It gets a slot (`LivePipelineSlot`) that
   holds its versions.
2. **A reload builds new versions** off the render thread. When all are in, they are published together under the next _generation_. Old versions
   don't change.
3. **Every graph is pinned to a generation**, and so is each command list recorded for it. A pass asks its slot for the version at its pin, so an old
   command list keeps its old pipelines and no frame mixes the two.
4. **A frame revision switches.** All graphs are built again with the new generation, and DCLF records its scene on them. Then one frame adopts
   everything. The render thread neither waits nor compiles.
5. **Old versions are released** once no graph is pinned to them and the GPU is done.

DCLF keeps pipelines in its own tables, by index. After a reload it takes the new ones from the slots into new versions of those tables, so an index
in an older table keeps its meaning.

## In a new pass

`ComputeProgram` and `RasterProgram` do all of this. A pass only has to bind through the program when it records, and to have the program in its
`Revision`.

A pipeline made by hand registers with `PipelineRegistry::Register` and binds `RenderGraph::PipelineVersions::VersionFor(slot, recording)`
(`src/RenderGraph/PipelineVersions.h`). Code that copies pipelines into structures of its own adds a listener and takes the new ones when the
generation moves.
