# Build speed

What keeps the plugin's incremental builds fast, and the rules that keep it so. The settings are in `cmake/BuildSpeed.cmake`.

## Where the time goes

- **Parsing headers.** A file of the scene renderer, DCLF, the engine ports or the render graph spends most of its compile in headers that come after
  the precompiled one (PCH): its own tree's, then OpenRenderGraph's, ORGModuleServices' and Vulkan's. A lower optimization level doesn't help.
- **Fan-out.** Hundreds of files include `RenderGraph/FrameAnchors.h`, `RenderGraph/RenderGraphRuntime.h` or `RenderGraph/Frame/FrameDescription.h`,
  mostly through other headers. An edit to one of them is most of a full build.

## What the build does about it

1. **No module scanning** (`CXX_SCAN_FOR_MODULES OFF`). CMake would run the preprocessor over every source to look for C++20 modules, and the plugin
   has none.
2. **Unity builds** (`SC_UNITY_BUILD`, on in `Dev-Fast` and presets that inherit it, off in `ALL`, `PR` and `Release`). Sources in the trees of
   `SC_UNITY_DIRS` compile in batches of about 8. A hash of a file's path decides whether it starts a batch. So adding a file changes one or two
   batches, where batches cut by count would all shift. Files with compile options of their own stay alone. A one-file edit compiles its batch, which
   takes about as long as the file alone, because the headers are parsed once.
3. **Render graph headers in the PCH** (`include/PCHRenderGraph.h`). An edit to one of them rebuilds everything. In a build directory where you change
   them, configure with `-DSC_PCH_RENDER_GRAPH=OFF`.
4. **A header of its own for the segment list** (`Frame/SegmentId.h`). `RenderGraphRuntime.h` needs only that from the frame description, so an edit
   to the description's fields rebuilds few files.
5. **The git state outside the PCH.** `Plugin.h` only declares the commit and branch, and `cmake/BuildInfo.cpp.in` defines them. The first build after
   a commit compiles one more file, not all.

`ALL` and `Release` link with ThinLTO, which adds a minute or two to each link. The presets for iteration leave it out.

After a pull that changes the PCH's list of headers, CMake may not rebuild the PCH. Builds still work, only slower: touch `include/PCH.h` once.

## Rules

- **Widely included headers must not include headers that are edited often,** such as `Frame/FrameDescription.h` and `Frame/RecipeTable.h`. Include
  the narrow header (`Frame/SegmentId.h`) or forward-declare. `ninja -t deps` shows who includes what.
- **Respect the include layers** (`tools/layer-rules.txt`, checked by `python tools/layer-check.py`). A lower layer that includes a higher one pulls
  the higher one's headers into every file that uses it.
- **Nothing that changes with each commit belongs in the PCH,** also not through a generated header.
- **No more project headers in the PCH.** The five at the end of `PCH.h` stay, because hundreds of files rely on them. `include/PCHRenderGraph.h` takes only stable submodule headers, and none that include Vulkan's: volk must come
  first.
- **File-local names must be unique within a batch,** in all trees of `SC_UNITY_DIRS`. Prefer names that say what they are (not just `State` or
  `Table`) in anonymous namespaces. Qualify namespaces that a neighbour could shadow (`SceneRenderer::Engine::`, not `Engine::`). A new file can move
  a batch's border, so a clash can appear in a file you didn't touch: rename the newer name.
- **A unity build hides a missing include,** because an earlier file of the batch had it. CI builds without unity. Before you push, build the files
  you changed with `-DSC_UNITY_BUILD=OFF`.
- **A file that calls Vulkan's exported functions itself** needs `SKIP_UNITY_BUILD_INCLUSION`: each batch starts with `volk.h`, which hides them.

## Why not more

- **Larger batches** mean more name clashes, and a one-file edit compiles more.
- **Unity builds for all of `src/`** would need renames in many files, which would conflict with work on other branches. Those files parse less.
- **`Buffer.h` and `Globals.h` out of the PCH:** hundreds of files rely on the PCH for them, and each would need its own includes.
