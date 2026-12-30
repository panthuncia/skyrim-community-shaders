# Shader cache

Every shader Community Shaders compiles goes through one store, `org::services::ShaderStore`
(`extern/ORGModuleServices/include/ORGModuleServices/ShaderStore.h`), kept in `Data/ShaderCacheORG/v3`. A saved shader is used only when every file it
was made from still has the same contents. File times play no part.

## How one shader is found

1. **Look it up** by root file, entry point, target, defines, compiler arguments and compiler.
2. **Check its files.** The record lists each file the compiler opened, and each path it tried in vain. If all still match, the saved shader is used.
   This is a _hit_.
3. **Otherwise look in the shipped store** (below), by the same rules.
4. **Otherwise preprocess it.** If a shader exists for that text, it is used and the record is updated. This is _absorbed_. It covers an edited
   comment, a change in code that is not active, and variants that come out the same.
5. **Otherwise compile and save it.**

Builds with shader debug info skip the sharing in step 4, because they contain the source text.

A file is read and hashed once per _generation_. A hot reload starts a new one, so its files are read again.

## What a start compiles

The engine asks for each of its shaders when it loads. For the types the graph draws from the engine's descriptors, `DrawcallLimitFix::QueueStartupStages`
queues a request (`src/ShaderTools/StartupStages.h`). The queue opens once the graph has a compiler, and the loading screen counts the requests and the
stages they start. Other pipelines are built from the lists of what earlier runs used, or when they are first drawn.

With **Enable Disk Cache** off, nothing is read from or written to disk, so every start compiles these stages again. The variants that features add ahead
of time are then left out and compile as they are needed.

**When you change a `packoffset`** in `Lighting.hlsl`, `Effect.hlsl` or `Water.hlsl`, change the C++ too. The scene renderer writes those constants at
places kept in tables (`LightingVSPlaces`, `LightingPSPlaces`, `kEffectVSPlaces`, `kEffectPSPlaces`, `PlacementOf` for water). For Lighting and Effect,
building a pipeline whose shader disagrees with its table stops the game with the variable's name. Water has no such check.

## The shipped store

A package can carry compiled shaders, so a first launch compiles only what the player's mods and settings add. They are ordinary stores, one per
subfolder of `Data/ShaderCacheORG/pack/shaders`, read in name order and never written.

`tools/make-shipped-shaders.py` makes one from the cache that a run with an empty cache left. Make the Vulkan one first, then run D3D12 with it
installed: that run saves only what the first lacks. Use the package's own build, its own shader files and default settings. A store made from other
files never hits, and the compiler (`dxcompiler.dll`) must be the package's, because it is part of the key.

### What players met that the package lacks

A player's game writes down what it had to make. A diagnostic capture and "Package its logs" take the lists along, in `shader-variants/`:

| File                       | What it lists                                                                           |
| -------------------------- | --------------------------------------------------------------------------------------- |
| `dclf-pipelines-<api>.txt` | the scene renderer's pipelines this player's sessions used                              |
| `engine-draw-programs.txt` | the pipelines of the other engine draws                                                 |
| `compiled-shaders.txt`     | shaders compiled although the package ships some: file, entry point, target and defines |

All three keep what earlier sessions met, so the capture need not come from the first start. The log names up to 200 compiled shaders that no earlier
session of this version had listed ("Shader compiled, not in the package"), and `compiled-shaders.txt` stops at 20,000 lines: a log that names none does
not mean that nothing was compiled. A player or mod that changes a shader file compiles every variant of it, so look for shaders that several players met.

`python tools/collect-shader-variants.py <package folder> <capture.zip>...` shows what is new, and `--write` adds the new pipelines and programs to
the lists in `package/ShaderCacheORG/pack`. The next cold run builds them, so `make-shipped-shaders.py` then finds their shaders in its cache. Compiled
shaders that no list asks for need a cold run with the settings that use them. Never ship a player's own compiled files.

A first start builds every shipped pipeline that fits the player's formats and features, so a list with one player's rare pipelines makes everyone's
first start longer. Add those that several captures share, and the world map's: `--shared 3`.

Each pipeline list starts with its key layout, and the game ignores a list of another one, with a line in the log that names its own. After a change to
the keys, make the lists again from captures or runs of the new build. If the keys still mean the same, `--same-keys OLD NEW` converts the package's
lists and reads the older captures.

## Reading the log

A line per batch says what happened, with these counts:

| Count                            | Meaning                                                      |
| -------------------------------- | ------------------------------------------------------------ |
| hits, shipped                    | found in the player's store, or in a shipped one             |
| absorbed                         | found after preprocessing                                    |
| compiled, failed                 | built now, or did not compile                                |
| remembered                       | failed before from the same files, so it was not tried again |
| not saved                        | compiled, but not written to disk                            |
| no record                        | new: other defines, flags or compiler                        |
| root changed, dependency changed | a file changed; the first one is named                       |
| artifact invalid                 | the saved shader was missing or damaged                      |

A start without changes should show only hits and nothing preprocessed. If shaders compile at every start, this line says why.

## On disk

- `index.a` and `index.b` hold the records. They are saved in turn, each with a hash, so an interrupted write leaves the other. Losing both costs
  preprocessing, not compiling.
- `packs/*.pack` hold the shaders, compressed with zstd and appended one after another. A new pack starts at 64 MB. Files are never renamed, because
  renames fail under Mod Organizer 2's virtual file system.

**A game that is killed** loses at most the shader it was writing. The next start reads what each pack has past the last saved index.

**Two games on one folder**: only the first writes. The second reads, and its new shaders count as not saved.

**Size.** At startup, a store over `Shader Store Max MB` (4 GB by default) drops shaders nothing refers to, then the longest unused. What the last
three starts used stays, or every start would compile it again. Packs that are mostly dead are then rewritten without the dropped shaders.

**Pipeline caches.** The graphics driver's compiled pipelines sit beside the store, in `pipelines-vulkan.dev<hash>.bin` (one set per combination of card,
extensions and features) and `pipelines-d3d12.bin`. A file over its cap (1 GB, on D3D12 512 MB) is not read, and the next save replaces it. Vulkan
sets not used for 30 days are deleted at a start, counted from the last start of any set, and so are the longest unused ones over 3 GB in all. A
`.used` file per set holds its last use and stays open while a game uses the set, so a second game never deletes it. **Full Recache** deletes all of
them.

**Other builds.** `Data/ShaderCache` belongs to builds of Community Shaders without the render graph, which delete what they don't know there. That is
why this store has a folder of its own, and switching between builds keeps both.

## Tests

`extern/ORGModuleServices/tests/ShaderStore` tests the store with a fake compiler: killed processes, many threads, eviction. It builds alone:
`cmake -S tests/ShaderStore -B build/store`, from the library's folder.
