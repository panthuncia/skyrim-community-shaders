# Effects11: running ENB presets on the render graph

The Effects11 feature runs ENB-style presets (`.fx` files) in place of the game's tonemap. ENB runs them with Microsoft's effects framework (FX11) on
D3D11. Here nothing of that exists, so Community Shaders reads the `.fx` text itself and runs each pass as a render graph pass at the `Tonemap`
anchor.

| Step                                                                 | Where                                                                                                        |
| -------------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------ |
| Load a preset's files, values and menu                               | `src/Features/Effects11/Effects/`                                                                            |
| Parse the FX language and turn each pass into HLSL that DXC compiles | `extern/ORGModuleServices/include/ORGModuleServices/Fx/`, described in `extern/ORGModuleServices/docs/fx.md` |
| Plan the passes and run them                                         | `src/Features/Effects11/Passes/FxRuntime.h`                                                                  |

**The rule behind the details:** where a preset can see a difference (lookup order, a state a pass leaves unset, an unbound texture), the runtime
gives FX11's answer. Preset authors tuned their files against it.

## What a preset runs

| #   | What                         | Reads                                    | Writes                                                  |
| --- | ---------------------------- | ---------------------------------------- | ------------------------------------------------------- |
| 1   | Colour correction (CS's own) | the scene                                | the scene                                               |
| 2   | `enbdepthoffield.fx`         | the scene                                | aperture and focus, kept between frames; then the scene |
| 3   | Downsample (CS's own)        | the scene                                | `TextureDownsampled`, at 1024, 512 and 256              |
| 4   | `enbbloom.fx`                | `TextureDownsampled`                     | `TextureBloom`                                          |
| 5   | `enblens.fx`                 | `TextureDownsampled`                     | `TextureLens`                                           |
| 6   | `enbadaptation.fx`           | the smallest downsample, without the sun | `TextureAdaptation`, kept between frames                |
| 7   | `enbeffect.fx`, required     | the scene in HDR                         | the image in SDR                                        |
| 8   | `enbeffectpostpass.fx`       | the last result                          | the image in SDR                                        |
| 9   | Dithered copy (CS's own)     | the last result                          | the tonemap's output                                    |

Other files of a preset, such as `enbeffectprepass.fx`, `enbunderwater.fx` and `enbsunsprite.fx`, are not run. The volumetric and sun rays are CS's
own shaders (`SunRaysPasses`).

**Techniques form chains.** `Name`, `Name1`, `Name2` and so on are one chain. Each reads the result of the one before as `TextureColor` and writes the
other texture of a pair. One with a `RenderTarget` annotation writes that texture instead and leaves the chain where it was. A technique whose
`UIBinding` variable is off is left out.

## Loading a file

`Effect::LoadFXFile` applies the text patches for known presets (`ShaderPatches.json`), converts KiENBExtender's extra syntax, preprocesses the text
with the preset folder's includes, and parses it. The result is a model of the effect (techniques, variables, annotations) and its values.

- **Variables with a `UIName`** appear in the Effects11 editor and are saved in the effect's `.ini`, in ENB's form. Weather files and times of day
  blend them each frame.
- **ENB's own globals**, such as `Timer`, `Weather` and `TimeOfDay1`, are set by name each frame (`EffectManager`).
- **Textures** named by `ResourceName` are read from the preset folder. One that cannot be read is black.

## Running

**The plan.** At each tonemap, `FxRuntime::Prepare` notes what the chain depends on: the targets, which effects run, and which techniques are on.
From that shape a worker makes the plan, the list of passes with fixed textures, and builds every program in it. A frame revision then switches the
plan, its textures and its programs in together. A value moved in the menu does not change the shape, so it costs no new plan. A toggle that turns a
technique on or off does.

**The passes.** The plan is one client, `cs.effects11`. Each frame its commit copies the variables' values into a latch, so the recorded passes stay
valid. The commit also writes what follows the display's size, so a resize keeps the plan.

**Textures.** Those a preset may read before anything wrote them, or from the last frame, are kept and start black. The rest share memory with other
passes. A texture exists only while the plan uses it, so one that comes back starts black again, except the single-texel ones, which keep their
value. A slot that names the pass's own target reads black, as on D3D11.

**A frame without a plan** draws the game's own tonemap: before the first plan is ready, or in a menu's scene. The log gives each reason once,
`[ORG] Effects11 draws no chain this frame`.

## When a file does not run

One bad file does not stop the game or the preset. It is skipped, and the chain runs without it. Without `enbeffect.fx` there is no chain, and the
game's tonemap draws. The overlay and the Effects11 editor list each skipped file with the reason (`FxRuntime::GraphSkips`). The reasons:

- **An encrypted file** (it starts with `KIEFX`). There is no source to read.
- **HLSL that DXC rejects.** Presets were written for Microsoft's older compiler, FXC. The FX compiler rewrites the known differences; for others,
  DXC's message is in the log.
- **Geometry shaders and UAVs.**
- **A pass with more textures and samplers than its push block holds.**

A pass with hull or domain shaders draws nothing, as on D3D11, and a compute shader on a pass is ignored. Any other failure is a defect of ours and
stops the game with its name.

## Testing

Set **Post Processing Mode** to Effects11 with a preset installed. The log has `[ORG] Effects11: <effect> parsed and lowered` for each file and
`[ORG] Effects11: FX chain built for the next revision` for each plan. Change settings, resize the
window and reload the shaders during play. Also try a preset with array textures.
