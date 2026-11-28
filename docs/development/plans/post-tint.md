# post-tint: the device loss at the face tint copy

Lead post-tint, branch `post/tint` (from org_integration fa4b4c4fa, post-hang merged). Stage `post-tint`. Dev-Fast throughout.
RTX 5080.

Status: **not reproduced (0 losses in 10 menu-loading runs, plus menu-scenes, facegen and quick).** The cause is not
proven. Two hazards on the copy's path are fixed, and the fault report now names the image or unbound gap at a faulting address.

## 1. What the run shows

Run `1128-120126-post-hang-native-vulkan-menu-loading-post-hang-b-ml`.

- The face tint bake was queued at 01.467, the held frame came at 01.500, and the copy ran at the next world frame (bake done
  at 01.580). The loss was seen at 01.591.
- One list was in flight: `ORG Graphics CommandList #17`. Its last finished marker is the copy's label; its last begun
  marker is "command list end". A native context operation is one list (label, barriers, the copy, barriers, end label).
  So the GPU was inside the copy or its barriers. No other queue reported a checkpoint, and no other list was in flight.
- The fault: an invalid write at 0x240468c000. That address is inside a live 64 MiB memory block allocated about 1 s before
  (named after its first placed image, `cs.native.texture.10648`, made on a loader thread; the head's tint texture is made on
  a loader thread at that point of the load). 13 images were bound in it: 10648, three unnamed native textures, sky and lens
  flare textures, `TerrainShadows::HeightMap`, the overlay default texture, and `SSGI::AOPartner` and `SSGI::AccumFrames`
  (new versions placed on the revision lane 18 ms before the loss). No image in that block was unbound before the loss.
- The driver reports a placed image's bind with the whole memory's range, so the report could not say which image, or which
  unbound gap, the address is in. A write past an image's bound memory loses the device (decision 239's guest resize), so an
  unbound gap is the likely place.

Older "invalid write" losses (1126 effects11 and window-resize, 1126 wr-stress, 1127 resize) have other checkpoints (sao minify,
z.depth, list begin) and predate the binding report. None is this copy. In 25 earlier native-vulkan menu-loading runs that
copied a tint, only this one lost the device.

## 2. Candidates checked

- The head's texture is not replaced while the bake waits. PrepareHeadPartForShaders (AE 0x14042c27b) makes a new
  NiSourceTexture for every job, with `CreateRenderTexture` at the tint size, and the bake holds a reference to it. Nothing in
  CS writes a head's renderer texture.
- Sizes: the bake checks the head's texture against the tint target's properties; the tint target has no plan, so its shape is
  those properties. An in-bounds copy is expected.
- The destination is a tracked texture (a persistent, never-aliased ORG PixelBuffer). RunOp keeps both records until the
  context's timeline passes the copy. No relocation or defrag ran (both off; no "new images" lines).
- Recording timing: `ExternalWork::Submit` records the copy synchronously, so its by-reference captures are valid.
- The copy queue's uploads (new SSGI and Skylighting versions zeroed at 01.569-01.573) had no list in flight.
- Not the class of decision 248: the address is not a descriptor index.

What is left that the report could not tell apart: a copy written past the head's image (a destination smaller than the
source, which a released and recycled texture handle would give), or a write into the head's own range that the driver had
not mapped.

## 3. Fixes and diagnostics

- The bake held raw `ID3D11Texture2D*` pointers for the head's texture and the tint target, taken in the game-half capture and
  used by the render side a frame or more later. Each is now a `winrt::com_ptr` that holds a reference, so a handle cannot be
  released and recycled into another texture before the copy.
- The copy checks that the head's texture matches the tint target (size, format, mips, slices) and is fatal with both shapes
  if not. Its extent is the source's, so a smaller destination would be written past its end.
- The native context drops an image-to-image copy whose region lies outside either subresource, as D3D11's runtime does, and
  logs it (first 32, with names and sizes). Formats with different block sizes are not checked. This never fired in these runs.
- BasicRHI (branch `post/tint`): the fault report lists the live images placed in the memory that holds the address, each with
  its offset, size, extent and format, says whether the address is in one or in an unbound gap, names the nearest image below
  and above, and lists destroyed images that covered or neighboured the address (a new ring of the last 2048 destroyed images
  with memory BasicRHI bound).

How to read the next occurrence: "live image 'X' ... inside" names the image written; "in no live image (an unbound gap)" with
the nearest image below names the copy that ran past its end; a "destroyed image" line names a use after free.

## 4. Commits

| Repo | Branch | Commit | What |
|---|---|---|---|
| BasicRHI | post/tint | f247bec | feat(vulkan): name the placed image at a fault |
| CS | post/tint | ee154b285 | fix(native): check face tint and context copy sizes |
| CS | post/tint | e0957f31a | chore: BasicRHI names the placed image at a fault (pointer to f247bec) |

## 5. Runs (build e0957f31a)

| Labels | Config | Result |
|---|---|---|
| a-ml1..5 | native-vulkan+menu-loading | passed 5 |
| a-menu-scenes | native-vulkan+menu-scenes | passed |
| a-facegen | native-vulkan+facegen | passed |
| a-quick | native-vulkan+quick | passed |
| b-guest+quick | guest+quick | passed |
| b-native-d3d12-quick | native-d3d12-quick | passed |
| b-ml6..10 | native-vulkan+menu-loading | passed 5 |

No copy was dropped and no face tint check fired in any run.

## 6. Decisions to confirm

- PT-a. Context copies outside a subresource are dropped and logged, not fatal. Decided by the agent: D3D11's runtime drops
  them, and engine calls reach this path; a fatal would stop the game for a call D3D11 ignores.
- PT-b. The face tint shape mismatch is fatal. Decided by the agent: it is CS's own copy, and a mismatch is a bug.
- PT-c. No fix is claimed for the loss itself. Decided by the agent: the bake's raw handles are a real hazard and fit the
  fault, but nothing shows they were recycled in that run.

## 7. Open items

- The loss itself: wait for the next occurrence with the new report.
- No checkpoints are reported for the copy and compute families on NVIDIA, so a copy-queue fault would show only the
  graphics queue's position.
