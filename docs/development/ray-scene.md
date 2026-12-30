# The ray scene

The ray scene is a ray tracing acceleration structure of the world that DCLF draws. It has a bottom level structure (BLAS) per distinct mesh and per
deformed object, and a top level structure (TLAS) with an instance per object slot. Any pass after the depth epoch can trace it.

It is off by default. `CS_DCLF_RAY_SCENE=1` turns it on, on devices with acceleration structures and ray queries. The code is
`src/Features/DrawcallLimitFix/Features/RayScene/`. It reads no engine memory: everything comes from the scene tables, the geometry pool and the frame
values, so an object is in it in the state in which DCLF draws it.

## Tracing it

A pass outside DCLF needs three things:

1. **At setup**, call `DrawcallLimitFix::GetRayScene()`. If `available` is false, this session has no ray scene: declare no client.
2. **In the client's `active` and `commit`**, ask again, and trace only when `built` is true. In other frames, as in the main menu, the buffers still
   name the last world.
3. **In the pass**, read the published resource `RaySceneAccess::kFrameId` (`Bind::Published`) on the graphics queue, and give its descriptor index to
   the shader. The read orders the pass after the build. That buffer holds the indices of everything else, so declare nothing more, and keep no index:
   they change when the scene grows.

In the shader (`Common/RayScene.hlsli`, `CS_ORG_BINDLESS`):

| Function                          | Use                                                                                          |
| --------------------------------- | -------------------------------------------------------------------------------------------- |
| `RayScene_Load(index)`            | The frame's anchor and indices                                                               |
| `RayScene_ToAnchor(scene, world)` | A world position as rays need it: relative to the frame's anchor                             |
| `RayScene_Trace`                  | The nearest hit, with the alpha test                                                         |
| `RayScene_Occluded`               | Whether anything is in the way, with the alpha test. Stops at the first hit                  |
| `RayScene_TraceOpaque`            | The nearest hit without texture lookups. The mask leaves cutouts out, or takes them as solid |
| `RayScene_SurfaceAt`              | What was hit: kind, colour, opacity, normal, texture coordinates, material                   |

`spread` is the ray's width per unit of distance. The alpha test picks its mip by it. Rays ask [texture streaming](./texture-streaming.md) for
nothing, so a surface that only rays see stays at a coarse mip.

**What `RayScene_SurfaceAt` leaves out:** the normal map, a landscape's other layers, vertex colours, tints and decals. A skin has only the triangle's
normal. An effect's opacity lacks what its own shader adds.

## What is in it

Each kind of surface has its own bits in the instance mask, so a ray says what it looks for:

| Constant               | Mask                      | What it is                                                                                                |
| ---------------------- | ------------------------- | --------------------------------------------------------------------------------------------------------- |
| `kRaySceneAll`         | `0x01`, with holes `0x02` | What the opaque depth pass draws, and tree LOD. The default                                               |
| `kRaySceneEffects`     | `0x04`                    | Effects that are blended or have holes: glows, light beams, webs, mist                                    |
| `kRaySceneBlended`     | `0x08`                    | Lighting surfaces that blend or refract: glass, ice, ghosts, hair                                         |
| `kRaySceneWater`       | `0x10`                    | Water planes, flat                                                                                        |
| `kRaySceneShadowOnly`  | `0x20`                    | What only shadow maps draw, such as the player's body in first person                                     |
| `kRaySceneFirstPerson` | `0x40`                    | The arms and what they hold. They are placed for the first-person camera, which has another field of view |
| `kRaySceneGrass`       | `0x80`                    | Grass, only with `CS_DCLF_RAY_SCENE_GRASS=<radius>`                                                       |

To look through a blended surface, blend what `RayScene_SurfaceAt` gives and trace on from the hit.

**Left out** (`RayEligibility.cpp`; the test command `rayscene.census` counts the reasons):

- Decals. They lie on another surface at the same depth, so a ray would hit one or the other by chance.
- Particles. Their quads turn to the camera, and would have to be made for each ray direction.
- Blended parts of the first person, and shadow-only casters with holes.

**How it differs from the picture:**

- An object that is partly faded is there whole: a ray has no partial cover. Out of view nothing steps a fade, so an object is there up to its own
  fade-out distance.
- Grass and tree LOD stand still. For both, `RaySceneHit::Object` is not an object slot: check the kind first.
- An actor that no view sees may be in an old pose, because the engine animates only those that are seen.

## How it is built

| Step                                                                  | Where                                                                                 |
| --------------------------------------------------------------------- | ------------------------------------------------------------------------------------- |
| Classify the changed slots and number the distinct meshes             | The scene's build, `RayRegistry.cpp`                                                  |
| Choose this frame's builds                                            | The depth commit, `RayStructures.cpp`                                                 |
| Pose the deformed objects, build, write the instances, build the TLAS | GPU, in the depth epoch before the first draw: `RayPasses.cpp`, `RayInstancesCS.hlsl` |

**Meshes.** A mesh is known by its contents, so objects that share it share a structure, also when the pool moves it. A structure is built at full
size, then copied to its smaller, compacted size once the GPU has reported that. Each batch is limited, nearest meshes first.

**An address exists only if its structure does.** The commands that build a mesh's structure also write its address, by mesh index. Deformed
objects get theirs from an upload at the commit. The instance shader goes from slot to mesh to address, and an address of zero makes the instance inactive. So a run that is dropped before it executes leaves nothing behind.
Results come back with a stamp that proves the run, and nothing waits for them.

**Grass and tree LOD** have no object slots. Their meshes have the first mesh indices (`kFirstGeometry`) and are built like all others, before
them. Two GPU passes place their instances after the object slots, from the tables the draws read.

**When an object's ranges change**, as object LOD's do when a cell loads, the object keeps its old mesh until the new one is built
(`Registry::Replace`). It is never without a structure in between.

**Instances** are written anew each frame from the placements the depth pass draws with. So moving objects need nothing of their own. Instance `i` is
object slot `i`. Positions are relative to an anchor near the eye, to keep precision.

**Deformed objects** are skins, faces, trees and plants in the wind, and LOD land, which is lowered around the loaded cells. Each has a structure of
its own (`RayBodies.cpp`):

- `ray-scene.deform` writes its positions with the same rows and blend as the vertex shaders, and `ray-scene.refit` refits the structure. A refit
  keeps the tree of an older pose, so each run also builds one of them anew, in turn.
- Only objects whose pose changed are posed again (`RayPoses.cpp`). That is known from what writes a pose: the rows of the frame's upload, the
  generation of a face's rows, the wind. Bones are blended around the eye, and weights often don't sum to one, so an object can also change a little
  when the eye moves.
- The choice needs the frame's rows, which a job computes after the commit. It is made at the end of that job, so the render thread doesn't wait
  (`FrameValues::AfterValues`).

**Budget.** `CS_DCLF_RAY_SCENE_BUDGET_MB` (2048 by default) covers the structures of meshes and deformed objects, not the scratch memory or the top
level. `RayBudget.h` has the rule: sorted by distance, structures are kept up to where their sizes fill the room, and those beyond are let go or not
built. Meshes and deformed objects have a cut each, with the same rule. It is made again when meshes, sizes or distances change. A structure that is
there stays up to the cut, and a new one has to be a tenth nearer, so nothing goes back and forth at the edge. One that takes more than half of the
room is left out. Stand-ins, grass and tree LOD count as nearest. A size is known after the first build, and guessed from the others before.

**The end of a world** frees all structures at once. The next world's builds start when the old ones are gone.

## Checking it

With `CS_DCLF_RAY_SCENE_VERIFY=1`, the test command `rayscene.verify=<kind>:<percent>` compares rays with the picture. It traces a ray through every
pixel of a finished depth buffer and logs one line, `[RayScene] VERIFY PASS` or `[RayScene] VERIFY FAIL`. The percentage is the least share that must
match. It depends on how much foliage is in view, so it belongs to one place and camera.

| In the line                     | Means                                                                                                                                                |
| ------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------- |
| `match`                         | The ray hit what the raster drew                                                                                                                     |
| `bvhFront`                      | The ray hit something that the raster doesn't have there. Always a defect: a wrong transform, a stale instance, or an object that should be left out |
| `edge`, `alphaEdge`, `skinEdge` | The two disagree only about a silhouette, a cutout's edge, or a deformed object's edge                                                               |
| `rasterOnly`                    | The raster has something that a default ray doesn't look for, such as the first person's arms                                                        |
| `fading`                        | The ray hit an object that is fading, which the raster blends in later                                                                               |

| Kind                                                            | Checks                                                                                            |
| --------------------------------------------------------------- | ------------------------------------------------------------------------------------------------- |
| `static`                                                        | One frame, once every structure is built                                                          |
| `movers`, `skins:<percent>:<frames>`, `sway:<percent>:<frames>` | Moving objects; skins and trees over many frames in a row                                         |
| `poses:<percent>:<frames>`                                      | Each deformed object's pose against one made anew: a changed object left out, or still ones posed |
| `walk`                                                          | A moving camera with object LOD that changes                                                      |
| `land`, `tree-lod`, and the masks' names, such as `water`       | That kind alone                                                                                   |
| `budget`                                                        | A small budget: only what is near must match                                                      |

Check a city, an interior, a place with many actors and trees, and one with a wide view of the LOD. `CS_DCLF_RAY_SCENE_TEST_DROP_EVERY=N` leaves
out every Nth mesh, to show that the check can fail.
