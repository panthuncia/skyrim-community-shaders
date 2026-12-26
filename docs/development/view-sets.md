# Using view sets

Drawcall Limit Fix (DCLF) keeps one list of the scene's objects. Each object carries view bits, such as `kViewMain` or `kViewReflection`, that say
which cameras see it. A **view set** draws "every object in these view bits, from these cameras" without culling or draw code of its own. The GPU
culls the list for each camera (a _face_ of the set), sorts what passes into one bucket per pipeline, and draws each bucket with one indirect draw.

The contract is `src/SceneRenderer/Api/Views.h`. Three sets exist, and each is an example:

| Set                     | Code, in `src/Features/DrawcallLimitFix/`                         | What it shows                                                                |
| ----------------------- | ----------------------------------------------------------------- | ---------------------------------------------------------------------------- |
| Reflection cube faces   | `Features/Reflection/`                                            | takes work from the engine, draws into an engine texture, tree LOD           |
| First person            | `Features/FirstPerson/`                                           | draws into the main depth and colour                                         |
| Terrain virtual texture | `Integrations/ExtendedMaterials/ExtendedMaterialsIntegration.cpp` | only queries, draws into a texture of the feature. Start here for a new view |

The main view, shadow maps and the ordered families (decals, blended draws, refraction, water) are not view sets.

## Registering a set

At install, a feature calls `InstallContext::RegisterView(Api::ViewContribution)` and keeps the `Api::ViewSetId` it returns. There can be
`Api::kMaxViewSets` sets. A contribution the set cannot have stops the game at install with the reason.

| Field                                                            | What it says                                                                          |
| ---------------------------------------------------------------- | ------------------------------------------------------------------------------------- |
| `shape.name`, `shape.prefix`                                     | The set's name and its graph prefix, both unique                                      |
| `shape.viewBits`                                                 | Which objects                                                                         |
| `shape.faces`                                                    | How many cameras, up to `Api::kMaxViewFaces`                                          |
| `shape.width`, `shape.height`                                    | A face's size, when the set has a target of its own                                   |
| `shape.trees`                                                    | Whether the faces draw tree LOD                                                       |
| `shape.pipeline`                                                 | How the faces cull and draw ([below](#the-pipeline))                                  |
| `targetImport`                                                   | Where they draw ([below](#targets))                                                   |
| `pipelines`                                                      | Which materials they draw ([below](#the-pipeline-rule)). Null: all, each as it is     |
| `keys`                                                           | What the set's Lighting programs differ in: key flags, culling, a pixel shader define |
| `phase`, `membership`, `covered`, `captureRoot`, `forwardDecals` | Only for a set that takes work from the engine                                        |
| `cpuPipeline`                                                    | Whether the set is also drawn in CPU frames ([below](#cpu-frames))                    |

### Ownership or query

**A set without a `phase` only queries.** Its view bits are ones other owners have, for example `kViewMain`. This is what a new view should do. It may
not ask for the ordered families' bits (`kViewDecal`, `kViewForward`, `kViewRefraction`, `kViewWater`), because a set draws its buckets in no order.

**A set with a `phase` takes objects away from the engine.** It needs a phase and a view bit of its own, and its `covered` callback decides each frame
whether DCLF draws them. Phases are bits of one byte, so take one only for that.

### The pipeline rule

```cpp
bool LodPipelines(const Api::ViewSetSlot& a_slot, Api::ViewSetPipeline&)
{
	return SceneRenderer::LodLightingTechnique(a_slot.passDescriptor);  // the reflection draws LOD techniques only
}
```

The rule gets a pipeline slot's descriptors and returns false for one the set does not draw. It may also change the output descriptors, to draw the
slot with another Lighting permutation. Slots that then have the same pipeline share a bucket. The rule runs on the scene's worker lane and must be a
pure function.

A rule can only choose among Lighting's permutations.

### Targets

| `targetImport`       | The faces draw into                                                                                                                                         |
| -------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `ColourWithOwnDepth` | An engine colour texture given to `ImportViewTarget`, with a depth DCLF makes. The colour is loaded, not cleared, because the engine's sky is already in it |
| `DepthTarget`        | The main depth and colour targets                                                                                                                           |
| `Owned`              | A colour array with a layer per face and a depth, each cleared by its face. DCLF makes the array, or the feature does and gives it to `SetViewOwnedTarget`  |
| `OwnedDepth`         | A depth array with a layer per face, drawn with the depth prepass's pipelines. Only for a query set without trees                                           |

Later passes read an array DCLF made as the graph resource `"<prefix>.<target>"`, with `shape.target` as the last part.

### The pipeline

`shape.pipeline` (`Api::ViewPipeline`) gives the stages:

| Field    | Values                                                                                                                     |
| -------- | -------------------------------------------------------------------------------------------------------------------------- |
| `cull`   | `None`: every member is drawn. `Frustum`: each face's frustum and cull shape. `TwoPass`: also the face's depth pyramid     |
| `depth`  | `None`: the colour pass writes depth. `Own`: a depth stage for a depth-only set. `Main`: a depth stage into the main depth |
| `colour` | `Direct`, or `None` for a depth-only set                                                                                   |

`TwoPass` keeps a depth pyramid per face. The first cull tests against last frame's pyramid, and what passes is drawn. A new pyramid is made from that
depth, the rejected objects are tested against it, and the rescued ones are drawn. It pays off when faces are large and much is hidden. First person
uses `None`: the bounds of a skinned weapon are not exact, and at some angles a frustum test dropped it.

`CS_DCLF_VIEW_OCCLUSION=<set>:twopass` or `<set>:frustum` overrides `cull`, to compare them.

## Scheduling

A set's epochs are rows of shape `View` in `src/Features/DrawcallLimitFix/Schedule/Frame.cpp` that give the set's name as `.viewSet`:

```cpp
{ .id = "reflection", .label = "reflection", .trigger = "depth.committed", .segment = SegmentOf(Segment::ZPrepass),
  .shape = Api::EpochShape::View, .viewSet = "reflection", .hostedBy = "main.depth" },
```

- **Hosted** in another epoch (`.hostedBy`): it saves an epoch's barriers and copies, and is recorded again whenever its host is. The host's pass list
  names the stages, as `"reflection/view.build-draws"`.
- **An epoch of its own**: better for a set that is idle in most frames, such as the terrain's. Its pass list starts with `view.latched-copies`.

The pass lists must name each stage of the set once, in this order (`Api::ViewPipelineStages`), or the install fails:

| Pipeline           | Stages                                                                                                 |
| ------------------ | ------------------------------------------------------------------------------------------------------ |
| Colour only        | `view.build-draws`, `view.faces`                                                                       |
| Depth only         | `view.build-draws`, `view.depth`                                                                       |
| Depth, then colour | `view.build-draws`, `view.depth`, `view.colour`                                                        |
| With `TwoPass`     | after the first draw stage: `view.hzb`, `view.retest`, then `view.faces-phase2` or `view.depth-phase2` |

Extra names do no harm. A set may split its stages over two epochs, as first person does with `.sharesWith`.

## Each frame

Register the work with `RegisterViewWork` at two points of the frame (`Api::ViewPoint`). It calls `IndirectDraws`
(`src/SceneRenderer/Render/IndirectDraws.h`):

1. **Prepare**, at `FrameStartAfterTreeLod`: `SetViewTargets` with the formats, `ResolveViewPipelines`, `SetUpView`, `ImportViewTarget`. With trees
   also `ResolveViewFaces` and `DecideViewFaces`. While the feature is off it asks for no pipelines.
2. **Execute**, inside the host's commit (`DepthCommitted`), or at `DepthSubmitted` for an epoch of its own: ask `ViewCovered`, fill the faces, call
   `TakeViewInputs` and then `SubmitViewEpoch`. Its result says why nothing was drawn; count the reasons in the feature's report.

A `Draws::ViewFace` holds the camera's `viewProj` relative to its `eye`, a per-frame constant block, `drawn`, and a cull shape (`org::cpu::CullShape`)
that can drop more than the frustum does:

```cpp
face.cull = org::cpu::CullShape{}
	.WithSphere(probe.x, probe.y, probe.z, probe.radius)  // drops what is out of reach
	.MinProjected(2.0f, pixelsPerUnitAtUnitDistance);     // drops what is under 2 pixels in radius
```

Give the set a fixed number of faces and set `drawn` on the ones in use. A face that is not drawn costs no culling and no draws, and the recordings
stay valid.

## CPU frames

DCLF culls on the GPU or on the CPU (`CS_DCLF_PIPELINE`; by default the CPU in interiors). A CPU frame records none of the view epochs' passes, so a
set without `cpuPipeline` draws nothing in one. With `cpuPipeline`, the CPU culls the set too. It then draws the faces with the main depth pass, into
the engine texture of a `ColourWithOwnDepth` set, or draws the one set that has depth `Main` at the first-person pass. No other target can have it,
because the graph makes those.

## Cost

- The list is read once per set, and each object is tested against every face. So the cull's cost grows with the number of faces.
- Each face records one indirect draw per bucket. A rule that leaves out slots or gives several the same pipeline makes that cheaper.

A pass that adds its own clears or draws can record a face's buckets with OMS's `org::services::RecordBuckets`
(`ORGModuleServices/Passes/BucketedDraws.h`), as `src/SceneRenderer/Render/Epochs/ViewEpochRecord.cpp` does.
