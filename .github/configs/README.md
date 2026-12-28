# Shader Validation Variants

`tools/validate-shaders.py` compiles every shader with DXC, to SPIR-V and to DXIL. The files here say which variants. CI runs it on
each pull request that changes shaders (`.github/workflows/_shared-build.yaml`).

- `shader-validation.yaml`: the shaders the engine's draws use (Lighting, Effect, Water, ...). For each file and stage it lists the
  variants by the descriptor the engine draws with, and each variant's defines.
- `shader-validation-terrain-vt.yaml`: the same for Lighting and Utility with `EM_TERRAIN_VT`, with every feature on that shares Lighting.
  Add an entry when a new technique uses the terrain virtual texture.
- `feature-shader-variants.json`: the features' shaders. The script finds most entry points by itself, from the file's name and its
  `[numthreads]` functions. An entry is only needed for a variant whose defines C++ makes, for a file whose name gives no stage, or
  for HLSL 2018 sources.

All are edited by hand:

- **A new variant of an engine shader**: add its entry under the file's stage. Run the game with `CS_DCLF_STAGE_DUMP=<folder>`: its
  `stages.jsonl` lists each stage built, with its descriptor and defines.
- **A new define in a feature shader**: add a variant with it to `variants` in the JSON file.
- **A new define in every engine shader**: add it to the `common_defines` of the file's stage.

Check with `python tools/validate-shaders.py --from-source --filter MyShader`.

Most objects draw with a form of Lighting and Effect whose source the game rewrites when it reads the file
(`src/SceneRenderer/Gpu/Pipelines/PulledSource.cpp`). The script compiles that form too when `tools/pulled-source` is built: its
`CMakeLists.txt` has the two commands. Without it, the script says that this form was not checked.
