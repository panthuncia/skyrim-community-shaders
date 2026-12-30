# Texture streaming

Game textures are the largest part of what a save puts into video memory. With streaming on, each file texture has only the mips that its surfaces
need now. An object is drawn once its textures' smallest version is there.

It is the "Texture Streaming" feature in the menu, on by default, and needs DCLF. Turning it on or off takes a restart, because it starts with the
first texture that loads. The core is `src/TextureStreaming/`, which knows nothing of DCLF. DCLF's side is
`Features/DrawcallLimitFix/Features/TextureStreaming/`.

## Shells and windows

The engine needs its texture objects: it keeps the view's pointer, reads its description, and takes null for "not ready yet". It also loads a texture
before anything knows who will use it, and different objects share a file. So each streamed file has two textures:

- **The shell** is what the engine holds: a texture and view with the file's real description and no storage.
- **The window** holds the mips from some top mip down to the last. It is an ordinary texture of the render graph's allocator (`GraphWindows.cpp`), made
  and filled on a background thread. The renderer finds it through the shell's address.

The hook is on the engine's DDS loader. It reads the header through a stream of its own, because the engine's load needs its stream untouched. These
stay whole and the engine's:

- anything but a block-compressed 2D texture with mips that is larger than the base window;
- files whose sides are not a multiple of 4, or that name more mips than their size has;
- textures under `interface`, `sky`, `water`, `effects` and `cubemaps`;
- streams with no name, which can't be opened again.

**Other plugins** that read a game texture's contents directly find a shell without storage.

## When an object may be drawn

A streamed texture's import waits for its base window, through two artifacts of DCLF's graph: `TextureWindow` reads the file and makes the window, and
`TextureGate` waits for it and then runs the import. A worker submits the window's upload. When it is done, a lane shows the window: the graph's
retired callback wakes it, and `GraphWindows::FrameTick`, after each Present, shows what no submission followed. Only a first window that nobody can
hold yet goes that way. The render thread shows the others, after a Present. Until then the material stays unresolved, which keeps its objects out of the set. That is a
short hole in every view. Drawing only the depth would be worse: a flat silhouette of the empty G-buffer.

**A new window** takes the old one's place as any moved texture does: it is named in `GpuTextures::RelocatedViews`, and holders resolve it again. The
old window lives until its last user lets go. Objects never leave the set for it. Holders that don't follow such changes use `ResolveBinding`, which
pins their texture at full size: tree LOD, landscape seams, frame textures.

**Grass** tells complex grass by one texel of the diffuse's finest mip, which a coarse window doesn't have. A job reads that texel from the file
(`TextureStreaming::FileTexel`), and the grass row carries it.

**A window that failed to load** leaves what was there. The worker asks again, for a missing base after about a second and for an upgrade after ten,
until 8 tries in a row have failed (`TextureStreaming::TriesAgain`). A file that is given up is still tried now and then.

**A texture the game loaded but we could not take over** is a failure, never a normal state. `GpuTextures` logs each one with its path, its reason and
`FAILURE`, once when it fails and once when it is given up, and says when a later try works. The regular report and a diagnostic capture hold the
session's totals. What happens to its objects depends on whether the import can still work (`FailedImportAnswer`):

- **It is tried again:** the request stays unanswered, so the objects stay out of the scene. This holds for a file that is still tried, and for an
  import that found no descriptor or memory. It is tried again when another import lets go of its own, or when anything frees a descriptor slot.
- **It is given up:** a broken file, a format or view we can't read, another plugin's texture that can't be copied. The slot reads the empty texture
  (zero, flat or cube), as the engine reads a file it can't load, and the objects are drawn. The slot still owns the failed import. When the file
  loads after all, that import is superseded, and the slot asks again as for a new window.

A file that doesn't exist is no failure here: the engine puts its default texture in the material.

## What decides the size

One low-priority worker ticks four times a second, since memory use, waits, the rate limit and retries have no event to follow. Before a tick, the
timer asks a frame for the objects' bounds, and the frame's answer runs the tick. While no frame runs, the next timer runs it with the last bounds.
A change of worldspace (`WatchPlayerWorld`) runs a tick at once. For 32 ticks what the new scene does not want then goes without its wait. Ticks
without a scene and its bounds, or under a load hold, release nothing that way and don't count. Memory over the target is freed at every tick. The render thread publishes its cameras once a frame, as one value. All demand is a **footprint**: log2 of the UV distance that one screen pixel covers. It doesn't
depend on a texture's size, so one value serves all textures of a material.

| Source                                  | What it gives                                                                                                                                                                                                 |
| --------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Distance ("Use Distance")               | An estimate from the distance to the near side of the object's bounding sphere, with one UV repeat across the sphere. It is not limited to the view, so most surfaces are ready when the camera turns to them |
| Shader feedback ("Use Shader Feedback") | What Lighting's pixel shaders measured on the visible surface, one value per material                                                                                                                         |
| Grass                                   | What a plant 4 radii from the camera needs, and finer where its shader measured more                                                                                                                          |

A material measured in the last 8 s ignores its estimates. A wrong estimate would ask for more than any surface shows.

**Inside a bounding sphere** the distance says nothing about how near the surface is, so the object asks for nothing there and waits for its
measurement. Merged meshes that span a cell are therefore blurred for a moment when they come into view.

**How feedback gets back** (`EnginePorts/Textures/TextureFeedback.h`): the shader writes a word per material slot, from one pixel in 64, on a pattern
that moves each frame. A word holds the epoch it was written in (64 frames, once through the pattern), so the CPU never clears it, and a copy that is
torn or late only gives older words. Writes are not atomic: a value that loses a race comes back on a later frame. The colour epoch's last pass copies
the words, and the worker reads the newest copy that is done. Nothing waits.

Only visible fragments report where a shader tests depth before it runs. Late-depth builds (`DCLF_LATE_DEPTH`) also report hidden ones. Effect, water
and particle shaders report nothing and stay on the estimate.

**When a size changes** (`TextureStreaming/Policy.h`):

- An upgrade waits one tick, or none when 3 or more mips are missing. The rate setting limits how much is started per second. What is on screen comes
  first. The workers have at most 8 upgrades at a time, so that a new object's base window doesn't queue behind them, and start the next one as
  each is built.
- A downgrade needs 2 mips of slack for about 5 s.
- For about 8 s after the player goes to another worldspace, or between interior and exterior, what nothing wants goes at once.
- The base window's largest side is 128 by default and always above 32: Lighting takes a texture of 32 or less for "no texture".

## The budget

The windows are fitted to an **allowance**: the shared video memory target, less a margin of 2 % of the budget, less all memory that isn't a window.
The target (`src/Vram/Target.h`) is the VRAM Budget feature's threshold, 80 % of the driver's budget by default and never above 92 %. "Memory Limit"
can only lower it.

| Reads the same target                       | What it gives back above it                                  |
| ------------------------------------------- | ------------------------------------------------------------ |
| Cell unloading (`Features/VRAMBudget`)      | The oldest cells the engine keeps. Nothing on screen changes |
| Texture streaming                           | Detail                                                       |
| `Vram/BlockTrim`                            | The allocator's empty blocks                                 |
| The graph's texture mover (`CS_ORG_DEFRAG`) | Free space inside shared blocks                              |

The windows settle at the margin below the target, so that growing windows don't set the others off.

Each tick `Policy::StepPullback` adds up what the windows would take, and pulls demand back until that fits:

1. First what only the distance estimate asks for: surfaces out of view, or not measured yet.
2. When nothing is left there, what is on screen, by at most the "On-Screen Detail Offset".
3. When there is room again for 5 s, a quarter mip per tick back.

It works with computed sizes, not with measured memory, so it doesn't overshoot while the windows catch up.

**The floor.** When everything else alone fills the target, the windows still get 10 % of the budget while that stays under the 92 %. Giving up every
texture would not bring the use under the target either, and all surfaces would stay at their base, however long you look at them.

**Measuring the rest** (`MeasureAllowance`) can't rely on the driver's figures:

- AMD's driver reports the use of its local memory as the budget at most. While it does, what lies outside our allocator can't be read, so it keeps
  its last value. Computing it then would show growth for each block we free, and collapse the windows.
- Free space in the windows' own blocks grows as windows shrink. Only a share of it counts, or each window given up would take room from the others.
- A rise counts within about a second, a fall over tens of seconds, because a replaced window is still held for a while.

**The target never goes above the driver's budget.** That budget is what other programs leave of the card. Beyond it, Windows moves memory to system
memory whatever we assume, and passes that read it are slow.

There is no cache of base windows on disk: loading one takes about a millisecond when the file is in Windows' cache.

## The memory report

Lines marked `[TextureReport]` say where file textures' memory is: when use first passes the target, at each new high, after a change of place, and at
a diagnostic capture's start and end.

| Part            | Read it as                                                                                                                         |
| --------------- | ---------------------------------------------------------------------------------------------------------------------------------- |
| `streamed`      | What the windows take, and why each has its size. `pinned to full size` can't be taken back; the next line names who pinned it     |
| `windows alive` | `LEFT BEHIND` counts windows that nothing shows and that should be gone: a leak, listed with the holders                           |
| Loaded whole    | What the engine loaded itself, by the reason                                                                                       |
| `UNEXPLAINED`   | Memory beyond those lists. It is large only while many textures are being freed. If it stays, something was let go and never freed |

A leak is a figure that grows from report to report while the place stays the same.

## Switches

| Switch                                                                                                                                                            | Effect                                                                                               |
| ----------------------------------------------------------------------------------------------------------------------------------------------------------------- | ---------------------------------------------------------------------------------------------------- |
| `CS_DCLF_TEX_STREAM`                                                                                                                                              | `0` turns streaming off, for comparisons. Over the menu's setting                                    |
| `CS_DCLF_TEX_STREAM_DELAY_MS`                                                                                                                                     | Delays each window, to show what late ones look like                                                 |
| `CS_DCLF_TEX_DISTANCE`, `CS_DCLF_TEX_FEEDBACK`                                                                                                                    | `0` turns one source off                                                                             |
| `CS_DCLF_TEX_STREAM_BASE`, `CS_DCLF_TEX_STREAM_BUDGET_MB`, `CS_DCLF_TEX_STREAM_RATE_MB`, `CS_DCLF_TEX_STREAM_DISTANCE_SCALE`, `CS_DCLF_TEX_STREAM_VISIBLE_OFFSET` | Over the menu's settings                                                                             |
| `CS_VRAM_BUDGET_MIB`                                                                                                                                              | A smaller budget for everything that reads the target, to test a smaller card. Not in Release builds |
