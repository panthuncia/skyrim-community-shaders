# Glossary

The words this code uses in a sense of its own, and where each lives. Paths are relative to `src/`.

## The frame

| Word | Meaning | Where |
| --- | --- | --- |
| Render graph, ORG | Passes say what they read and write. The graph finds the order, the barriers and the memory. ORG is OpenRenderGraph, the library. | `RenderGraph/`, [render-graph.md](./render-graph.md) |
| Port | A class that holds a feature's graph work, or our version of something the engine drew (an engine port). | `RenderGraph/Port.h`, `EnginePorts/` |
| Client | One feature's group of passes, registered under an id such as `cs.ibl`. Its key says what its passes were built from: a new key builds them again. | `RenderGraph/Frame/Declare.h` |
| Anchor | A named point of the frame where clients attach passes. | `FrameAnchors::Anchor` in `RenderGraph/FrameAnchors.h` |
| Step, stage | A step is an anchor with its clients. A stage is an ordered list of steps that is submitted at once. | `RenderGraph/Frame/Recipe.h` |
| Recipe | The table with every stage, step and client in order, one for each kind of frame. | `RenderGraph/Frame/RecipeTable.h` |
| Epoch | A part of the frame with a graph and a submission of its own. A CS stage is one epoch, and each place where DCLF draws is one. | `RenderGraph/RenderGraphRuntime.h`, `SceneRenderer/Render/Epochs/` |
| Recording | A command list. It is kept and submitted again until something it was made from changes. | `RenderGraph/Frame/EpochRecordings.h` |
| Run | One submission of an epoch, with its own upload memory. | `RenderGraph/RenderGraphRuntime.h` |
| Commit | The callback in which a client, or a DCLF epoch, writes a run's values. | `RenderGraph/AnchorPasses.h`, `SceneRenderer/Render/Payload/Uploads.h` |
| Latch | A small buffer with a run's values. The kept recording points to it, so the values change without a new recording. | `SceneRenderer/Render/Resources/GpuLayouts.h` (`BuildDrawsLatch`) |
| Run gate | Dispatch or draw counts that a commit writes. A closed gate means zero, so the pass does nothing. | `RenderGraph/RunGate.h` |
| Late recording | A batch the submission thread records after the frame has handed it over. | `RenderGraphRuntime::JoinLateRecording` |
| Tripwire | The stand-ins for the engine's D3D11 objects. A call the engine or a plugin makes on them is reported or handled there. | `EnginePorts/Tripwire/` |
| Tap error | A frame did something the recipe does not list, or left out something it does. | `NoteTapError` in `RenderGraph/Frame/FrameDriver.h` |

## Threads and what passes between them

| Word | Meaning | Where |
| --- | --- | --- |
| Lane | A queue whose jobs run one after another, on any thread of the shared executor. It is not a thread. It owns its data, so that data needs no lock. | [render-thread.md](./render-thread.md) |
| Scene lane | The lane that keeps the mirror of the scene and makes its tables. | `SceneRenderer/Scene/Coordinator/` |
| Simulation lane | NPCs, physics and the world, updated at their own rate. | `Simulation/Lane/` |
| Game half, render half | The parts of one frame's work on the game's main thread and on the render thread. | `SceneRenderer/Render/FrameDriver.h` |
| Snapshot, block | An unchangeable copy of the game's state that one update leaves for drawing. A block is one feature's part of it. | `Snapshot/FrameSnapshot.h` |
| Repeat, skip | A repeat is a render that draws the same snapshot again. A skipped snapshot is one that no render took. | [render-thread.md](./render-thread.md) |
| Ticket | What DCLF's game half hands to the render half beside the snapshot. One ticket serves one or more renders. | `SceneRenderer/Render/FrameTicket.h` |
| Route | Which thread renders. When it changes, the threads wait for each other once. | `RenderGraph/Native/RenderThread.h` |
| Parked | The render thread stands still while another thread renders or frees what it reads. | `RenderGraph/Native/RenderThread.h` |
| Copy group | The jobs that read one game update's state. They run from the render-safe point of the update to their end, and the engine does not wait for them. | `Snapshot/CopyGroup.h` |
| Cut | The scene's values as of one point in the order of the writes, made for one sampling job. | `SendCut` in `SceneRenderer/Gpu/ScenePublish.h` |
| Chain | The frame values' jobs, one at a time in kick order. Each builds on the rows the one before it left. | `SceneRenderer/Gpu/ValuesChain.h` |
| Holder | Anything that keeps an object alive past a call. Each is a row in one table. | `Snapshot/Holders.h`, [lifetimes.md](./lifetimes.md) |

## The scene renderer

In the order the data takes.

| Word | Meaning | Made by, when | Where |
| --- | --- | --- | --- |
| Mirror | Our copy of the game's scene, kept up to date by hooks on the engine's writers. | scene lane, on each event | `SceneRenderer/Scene/Model/SceneMirror.h` |
| Tables | One record for each object, with slots for its geometry, material and pipeline. | scene lane | `SceneRenderer/Scene/Model/Tables.h` |
| Publication | A finished, unchangeable set of the scene's tables, with its claims. | scene lane, when the scene changed | `ScenePublication` in `SceneRenderer/Scene/Model/Publication.h` |
| Claims | The objects a publication says the renderer draws. | scene lane | the same |
| Payload | The GPU buffers made from one publication, in parts that later payloads can share. | snapshot builder, when a part changed | `SceneRenderer/Render/Payload/` |
| Shape | What an epoch's recording depends on: its buffers, sizes and buckets. Two equal shapes can use one recording. | snapshot builder | `SceneRenderer/Render/Epochs/`, `SceneRenderer/Gpu/ShapeFields.h` |
| Scene revision | The sealed set of versions a scene snapshot was recorded with. `EpochRevision` is one epoch's part of it. | snapshot builder | `SceneRenderer/Render/Revision/Revision.h` |
| Scene snapshot | A payload, the shapes and the recordings that fit together. | snapshot builder | `SceneSnapshot` in `SceneRenderer/Render/Impl/SnapshotBuilder.h` |
| Frame revision | A new version of sizes, settings, graphs and the scene snapshot. It is prepared in the background, and one frame adopts it whole. | render thread, at each Begin | `RenderGraph/Frame/Revision.h` |
| Fragment | One source's part of a frame revision. The scene snapshot is the value of DCLF's. | its source | `RenderGraph/Frame/Revision.h` |
| Coverage | Whether every epoch that claims objects has a recording it can use. Without it the frame does not draw the scene. | render thread, each render | `SceneRenderer/Render/Revision/Coverage.cpp` |
| View set | Cameras of a feature's own that draw the scene's objects. | the feature, at install | `SceneRenderer/Extensions/Views.h`, [view-sets.md](./view-sets.md) |
| Gate (LOD) | Holds the engine's swap of distant and near blocks until the new ones can be drawn. It has nothing to do with a run gate. | game thread | `Features/DrawcallLimitFix/Features/Lod/LodGates.h` |

## One word, several things

| Word | Which one |
| --- | --- |
| Revision | The **frame revision** (`RenderGraph/Frame/Revision.h`) is what a frame adopts. The **scene revision** (`SceneRenderer/Render/Revision/Revision.h`) is inside the scene snapshot, which is a part of it. The **presentation revision** (`Features/Upscaling/PresentationRevision.h`) is the swap chain's part. A pass's `Revision()` is the words that decide whether it is recorded again. |
| Publication | `Snapshot/Publication.h` publishes the game's snapshot. `Simulation/Publication.h` publishes a step of the simulation. `SceneRenderer/Scene/Model/Publication.h` is the scene's tables, and `Scene/Coordinator/State/Publication.h` is what the scene lane keeps to make them. |
| Publish (the headers) | `SceneRenderer/Gpu/WriterPublish.h` and `ScenePublish.h` take the values the engine's writers changed. `RenderGraph/PublishedResources.h` is how one feature gives its textures to others. |
| Snapshot | `FrameSnapshot` is game data. `SceneSnapshot` and the snapshot builder are DCLF's buffers and recordings. |
| Segment | `RenderGraphRuntime::Segment` names every epoch of the frame. `RenderGraph::Frame::SegmentId` names CS's own stages. `LodSegments::Segment` is a piece of a LOD block's index list. |
| Switch | `Switches::` (`Utils/Switches.h`) reads a `CS_*` switch by name. `SceneRenderer::Switch` (`SceneRenderer/Settings/Switches.h`) is the enum of those DCLF's core reads. |
