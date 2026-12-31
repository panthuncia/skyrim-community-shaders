# Mod compatibility

What Community Shaders (CS) does for other SKSE plugins, what they can rely on, and what they have to report themselves.

CS draws every frame itself, on Vulkan or D3D12, and usually on a render thread of its own. The engine's D3D11 device, context and swap
chain are handles that CS answers (`src/EnginePorts/Tripwire/`). So three kinds of plugins need care:

- plugins that draw with the engine's D3D11 device;
- plugins that hook the engine's render functions;
- plugins that write into scene objects without an engine function. Drawcall Limit Fix (DCLF), the scene renderer, draws from its own copy
  of the scene, and follows changes through hooks.

Contents: [src/Compat](#where-a-workaround-goes-srccompat), [overlays](#overlays-other-plugins-draw-with-d3d11),
[render hooks](#render-hooks), [scene writes](#reporting-writes-through-swf), [plugins' buffers and textures](#buffers-and-textures-a-plugin-makes),
[input and motion](#input-and-motion), [threads](#plugins-that-write-beside-the-simulation-lane), [known issues](#known-issues-that-come-from-other-mods).

## Where a workaround goes: src/Compat

`src/Compat/Compat.h` lists the mods CS knows, each by its DLL. `Compat::Detect()` runs once at SKSE's kPostLoad and logs
`[Compat] loaded mods that CS works around: ...`. After that `Compat::IsLoaded(Compat::Mod::...)` answers from any thread.

A workaround for one mod goes in its own file there. One that belongs to a feature (EVLaS in Sky Sync, SSE Display Tweaks in Upscaling)
stays in the feature and asks `IsLoaded`. To add a mod, add it to the enum and to the table in `Compat.cpp`, in the same order. The log line
`[ORG native] loaded DLLs in SKSE's plugin folder: ...` lists every plugin by its file.

| File               | What it does                                                                                                                     |
| ------------------ | -------------------------------------------------------------------------------------------------------------------------------- |
| `ImprovedCamera`   | Keeps the player's last character controllers referenced, and keeps Havok steps from running beside its change of their shape    |
| `Precision`        | Keeps the mod's main update and hit jobs from running beside the simulation lane's Havok step, and follows its trails' materials |
| `LocalMapUpgrade`  | Reads the look the mod asks for, since CS draws the local map with its own shader                                                |
| `LocalMapEnhanced` | Reads the mod's filter settings, since CS draws the local map with its own shader                                                |

When Precision is loaded but its compat hooks are not in, every lane step runs inside its pass, which costs frame time.

## Overlays other plugins draw with D3D11

Menus made with ImGui's D3D11 backend, crosshairs and letterbox bars work without a change in the plugin. `ForeignDraws`
(`src/EnginePorts/Tripwire/ForeignDraws.h`) tells a plugin's calls from the engine's by the return address, and sends them to a side D3D11 device:

- On Vulkan it is DXVK on the renderer's own Vulkan device and queue (`ForeignDraws/SideDeviceVulkan.cpp`). On D3D12 it is Windows' D3D11On12 on its device
  and queue (`SideDeviceD3D12.cpp`). There is no second GPU device.
- A plugin's draws go into a deferred context for each thread. Its lists run once, on that thread, when its frame ends (its present, or the game update's
  end on the main thread), so the plugin's thread pays for them. They draw on an overlay of the thread's own. A copy of it is the picture that CS's ImGui
  frame draws over the scene, a frame or two late. It stays on screen until the thread's next frame ends, so a menu does not blink when more frames are
  rendered than game updates run.
- Draws in a menu's PostDisplay hook become a layer below the menus that are displayed after it, as in the engine.

What a plugin sees:

- **Render targets.** An engine render target that the plugin binds is replaced by the overlay. The swap chain's `GetBuffer` gives it the overlay too.
  After a resize, a plugin's draws are missing until it draws its next frame.
  State getters answer with the plugin's own state.
- **Reading the scene.** A plugin may read engine textures (depth, the main colour). It gets a copy, which only a present can make. So a list that reads
  one, and what the thread records after it, runs at the next present and not when the frame ends. A CPU read of such a copy before that present gets
  what the staging resource held before, which is zeros the first time, so a plugin that copies and maps once, such as a screenshot of its own, gets a
  black picture. It has to map the resource a few frames later, or map it with `D3D11_MAP_FLAG_DO_NOT_WAIT` until that succeeds. The map can't wait
  for the present, which may itself wait for the calling thread. It does wait for the GPU, on the calling thread. While a plugin has a resource
  mapped, the lists that write it wait.
- **Writing the scene does not work.** A plugin's copy, update or clear into an engine texture is dropped: outside the render graph it would run at
  the wrong point of the frame. An effect that writes its result into the engine's main target therefore does not show.
- **Reading a draw back in the same frame does not work** when the engine makes the draw. It runs later. A plugin's own draws have run when it maps a
  copy of them, so a map without `D3D11_MAP_FLAG_DO_NOT_WAIT` waits for the GPU as on plain D3D11.
- **Only blends that layer by alpha are exact.** The overlay is laid over the picture by its alpha, so a blend that adds or multiplies acts on the
  overlay and not on the scene.
- **Queries around draws that read an engine texture measure nothing.** The query is answered at once, and those draws run at the next present.
- `CreateDeferredContext` fails on D3D12, because D3D11On12 crashes with such lists. It works on Vulkan
  for the plugin's own objects and the texture from the swap chain's `GetBuffer`. Engine objects are not translated there, and binding one crashes.
  The log names each plugin that makes such a context.
- **Copies, updates and draws keep their order.** An `UpdateSubresource` or a copy between two draws of a thread acts between them. With nothing recorded
  before it in the thread's frame, it runs at once.
- The swap chain's frame statistics fail with `DXGI_ERROR_INVALID_CALL`.
- The swap chain is always borderless, and `ResizeBuffers` to another size from a Present hook is refused.

The log lists what a plugin asked for and did not get (`PluginGaps.h`). `CS_FOREIGN_DRAWS=0` drops all these draws, which shows whether a problem
comes from an overlay.

**Rule for CS code: `OuterCaller`.** The caller is found by its return address. A CS detour on a method of these handles puts its own address between the
plugin and the handle, so the call would look like CS's and the plugin's work would be lost. Such a detour names the real caller for the call's duration:

```cpp
const Tripwire::ForeignDraws::OuterCaller outer(_ReturnAddress());
```

### Present and Renderer::End hooks

The engine runs menus' PostDisplay, `Renderer::End` and the swap chain's Present on one thread, and plugins count on that: some draw ImGui from whichever
comes first. The render thread presents beside the game's next update, so CS calls plugins' hooks on the game thread instead, once at the end of each game
update (`src/RenderGraph/Native/PluginPresents.h`):

- The hook runs once per game update, not per rendered or generated frame. A frame counter in it shows the update rate, and a sleep in it slows
  the updates, not the picture.
- Its Present shows nothing and returns the last real present's result.
- A frame that another thread draws (a loading screen, a menu that stops the world, lockstep) presents through the hooks on that thread.
- Hooks on `Renderer::End`'s timer call and on `Main::DrawFrame`'s call of `Renderer::End` run at the update's end too. The second one matters: Hitch
  Hunter counts frames there, and puts actor 3D tasks back in the engine's queue until the count moves. Each task holds a reference to its actor, and
  an actor's 10-bit count wraps at 1,024, after which the engine destroys an actor that is in use.
- All of these hooks run after CS published the update's snapshot, so a slow one doesn't make the drawn world older. What a hook changes in the game
  is seen by the next update's capture.
- A frame-rate limiter inside `Renderer::End` would hold a frame that is already recorded, so what it shows gets old. CS's own limiter takes SSE Display
  Tweaks' limit over and waits before the frame, or gives the limit to Reflex while that is on (`FrameLimiter.h`). `CS_FRAME_LIMITER=0` turns that off. The
  wait of a limiter CS does not know is measured, and CS sleeps that long before the next frame instead (`EndWaitMover.h`, `CS_NATIVE_MOVE_END_WAIT=0`).

`CS_NATIVE_PRESENT_HOOKS=0` runs the Present hooks on the render thread.

## Render hooks

CS does the work of `Main::RenderPlayerView`, `RenderDepth`, `RenderShadowMaps`, `RenderWorld` and what they call, and enters none of them. So a hook
**inside** those functions, on their batches and passes, on the engine's shadow caster selection or on a shader's `SetupGeometry` never runs. It
installs without an error.

CS looks for such hooks and names the mods, so that a player knows which part of a mod is missing: in the log (`[Compat] <plugin>.dll changes ...`), as
warnings on the Drawcall Limit Fix page and in a capture's `plugin-hooks.json` (`src/EnginePorts/ForeignHooks/`).

- `NeverRun.cpp` lists the functions and vtable slots, for each game version. A function whose every caller is in the list is in it too, such as
  `BSCullingProcess::Process` and the single draws. One that a menu, a load or the game update still calls is left out.
- The check looks at vtable slots, function entries and the calls and jumps inside each function, also behind CS's own hooks. It runs once after
  kDataLoaded and once when a world is loaded, since some plugins hook that late.
- Of two plugins' hooks on one function only the last is visible. CS also looks at kPostPostLoad and kDataLoaded and keeps what it saw, so the first
  one is missed only when both plugins hook between two looks.
- A hook over CS's detour of a function that CS replaces at its entry, or over a call that CS makes itself, runs and gets no warning
  (`NeverRun::Entry`, `RenderGraph/Native/ChainedCalls.h`).
- A hook that goes through code made at run time, as xbyak and SafetyHook make, belongs to no module. The log only counts those.
- When CS starts to do a mod's work for it, add the mod to `kHandled` in `ForeignHooks.cpp`.

A hook on a **call** that `RenderPlayerView` makes still runs. CS calls the call site's hook chain at that point, with its own version at the end
(`src/RenderGraph/Native/RenderScene.h`).

- The call of `RenderShadowMaps` is special: plugins change the player's scene graph there. Improved Camera shrinks parts of the first-person body,
  which moves collision objects in Havok. So the plugins' hooks run on the game thread, with CS's own hook doing nothing
  (`Deferred::Hooks::Main_RenderShadowMaps::PluginsOnly`), and the render thread runs CS's hook alone.
- A redirect of `Main::DrawFrame`'s interface call (PGLite, SKSE Menu Framework) is called after CS recorded the interface.
- The hooks on `Main::DrawFrame`'s call of the screenshot function (Photo Mode) run one frame after the request, with a file name that saves
  nothing (`EnginePorts/ImageSpace/Screenshots.cpp`). The menus come back, but a picture that the hook reads from `kSCREENSHOT` is black, as described
  under "Reading the scene". The game's own screenshot is saved in every case.
- SSE Engine Fixes replaces the water's flow timer in `BSWaterShader::SetupMaterial`. CS reads the plugin's timer (`WaterPortCapture.cpp`).
- A plugin that measures the frame between `Main::Update` and Present, as Shadow Boost does, measures the game's update and not the drawing. It
  then always chooses its longest shadow and object distances. Turn it off, or set its maximums to the distances you want.
- A detour of `BSImagespaceShader::Render`, its explicit-target form, `DispatchComputeShader` or `ImageSpaceManager::RenderEffect` that lies over
  CS's own is removed at the first frame that draws the world, so the main menu still runs it. The game's code behind it draws through D3D11,
  which draws nothing here. The log names the module.
- Replacing the pixel shader of an engine ImageSpace effect has no effect. The log names it once. The local map (`ISLocalMap`) is the exception: a
  replaced shader there says that a mod wants its own map, and `ImageSpace::ReadLocalMapLook` picks the look that CS's shader draws. Local Map Upgrade
  names its look in a message, Local Map Enhanced's comes from its settings file, and the map of any other mod gets the scene's colours. While the
  effect has the game's shader, as when Local Map Enhanced's colours are turned off, the game's black and white map is drawn
  (`[ORG] image effects: a plugin replaced the pixel shader of ...`).
- A plugin that calls the engine's `LocalMapRenderer::Render`, or submits a local map scene as a minimap does, gets its map in `kLOCAL_MAP` in a later
  frame, not when the call returns (`MenuViews/PluginMapScenes.h`). Any other scene that a plugin submits is not drawn, and the log names the plugin
  (`[ORG] scene views: ... fell through to the engine`).
- `Inventory3DManager::Render` and `UI3DSceneManager::Render` draw only on the thread that renders, inside a menu's `PostDisplay`. A plugin that
  calls them from the game thread, as from a hook at `Renderer::End` to capture an item preview, gets nothing drawn: the render thread may be drawing
  a frame then, and the back buffer cannot be read back in the same frame. The log names the plugin
  (`UI3DSceneManager::Render: off the render thread`).

**Where CS hooks matters too.** .NET Script Framework overwrites `Main::Update`'s first call with a jump, whether a script uses it or not. A CS hook
on that call would find no call there, so CS detours the function it calls (SE 68163, AE 69510) instead. `Main::Update` is its only caller, so the
time is the same. Prefer that to a call-site hook where a function has one caller. A plugin may also copy a function's first bytes into its own
trampoline as they are, and a relative jump copied that way leads nowhere: CS's detour of the hair visibility function therefore goes in after every
plugin has handled kDataLoaded (`SceneRenderer/EngineAccess/Capture/HairVisibility.cpp`).

## Reporting writes through SWF

For plugin authors. DCLF keeps a mirror of the scene. Engine functions that change an object are hooked, so a change made through them needs nothing.
A plugin that stores straight into an object in the world is not seen, and the object is drawn as it was until something captures it again.
SceneWriterFramework (SWF) is how a plugin reports such a store. It is optional: without a provider, `SWF_Connect` returns null and the plugin carries
on as before.

```c
#include "swf/swf_loader.h"  /* extern/SceneWriterFramework/include/swf/, header only */

static const SWF_Api* swf = SWF_Connect(SWF_ABI_MINOR);  /* at kPostPostLoad or later */

if (swf)
    swf->Write(SWF_WRITE_HIDDEN, object, hidden ? 1 : 0);   /* makes the store and reports it */
else
    object->SetAppCulled(hidden);

if (swf)
    swf->NotifyWritten(geometry, SWF_FIELD_SKIN);           /* after a store of your own */
```

- **`Write`** makes the store. Prefer it where a kind exists: `SWF_WRITE_HIDDEN`, `SWF_WRITE_SHADER_PROPERTY`, `SWF_WRITE_ALPHA_PROPERTY`,
  `SWF_WRITE_ALPHA_FLAGS`. It reports nothing when the field already has the value, so it can't report a store made before it.
- **`NotifyWritten`** reports a store that is already made. Call it on the thread that made it.
- **A model you move** needs no report when the engine's update writes its worlds: `NiAVObject::Update` on any object, or your own call of a
  node's `UpdateDownwardPass`. A direct `UpdateDownwardPass` call on a shape or a light is not seen, so call it on the node above.

| You changed                                                                                                                   | Report                                                 |
| ----------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------ |
| The hidden bit, with your own store                                                                                           | `SWF_FIELD_HIDDEN` on the `NiAVObject`                 |
| A material's values or textures, a property's emissive values, another view in a `NiSourceTexture` that a drawn material uses | `SWF_FIELD_MATERIAL` on the shader property            |
| The shader or alpha property, or the alpha threshold                                                                          | `SWF_FIELD_PROPERTIES` on each geometry that has it    |
| The skin instance or partition, or the positions in a `BSDynamicTriShape`'s `dynamicData`                                     | `SWF_FIELD_SKIN` on each geometry that shares the skin |
| A shape's `rendererData`, that `TriShape`'s buffers, its vertex description or counts                                         | `SWF_FIELD_MESH` on the geometry                       |
| A node's transform, outside the engine's update                                                                               | `SWF_FIELD_TRANSFORM` on the object                    |
| `BSFadeNode::currentFade`                                                                                                     | `SWF_FIELD_FADE` on the fade node                      |
| A node's child slots, in place                                                                                                | `SWF_FIELD_CHILDREN` on the parent                     |

Rules:

- **Report after the stores, and before you release what they replaced.** DCLF knows a mesh by its `TriShape`'s address. Once the old one is freed, another
  shape can get the address, and one of the two is then drawn with the other's mesh.
- **A new bound needs the engine's update.** CS and the game cull with a shape's `worldBound`, never with its `modelBound`. A mesh that
  reaches outside the old bound needs its `modelBound` stored and then `NiAVObject::Update` on the shape, which makes the new
  `worldBound` and is seen by itself.
- **Objects that are not in the world yet need no report.** DCLF captures an object whole when it is attached. Finish an object first, then attach it.
- **Use the engine's setters where they exist.** `SetMaterial`, `SetFlags` and `SetMaterialAlpha` are hooked. What you store into a Lighting or
  effect material or property right after `SetMaterial` or `SetFlags`, in the same update, is seen too. A store in a later update needs a
  report.
- **A tint needs no report** when `AcceptsEffectData` is asked first on the main thread, as CommonLib's `TintScenegraph` does. The property is read
  again after it.
- **New skin data needs a new `NiSkinPartition`.** Each partition needs its buffers and, if there are several, its CPU indices (`rawIndexData`). A
  skin that can't be drawn is named in the log with the reason.

**A hidden bit that is not reported comes late.** CommonLib's `SetAppCulled` is compiled into the plugin, so nothing can hook it. DCLF reads some
hidden bits of the world back in every update ([engine-rules.md](./engine-rules.md#the-one-exception-to-rule-6)), the player's most often. It finds
such a store when it comes to the object, and misses a bit that was changed back before that. Of a scene object no other field is read back. The log names what was
found, once per object: `[DCLF] hidden sweep: '<object>' of reference <form id> was shown by a store that no hook saw`.

**A light's radius, fade and diffuse colour need no report.** Any plugin may store them straight into the `NiLight` of a light in the scene, as Light
Placer does for keyframes, pulses and region colours, and light editors do from their menus. CS compares each active light with its record where it gathers the lights of a frame. A light that
differs is read at the end of every game update from the next one on, also while the game is paused or its time is frozen, until an update leaves it as it was (`LightLane::Compare`). So a change that
comes with no engine call can show one update late when it begins, and is followed from there. A light that keeps its values costs no read of its own.
Move a light through the engine's update (`NiAVObject::Update`), or report it with `SWF_FIELD_TRANSFORM`. A report on the light's `NiLight` also
reads all its values.

Some mods are followed without their help, because so many load orders have them:

- **RaceMenu** deep-copies a skin partition, writes the morphed vertices and stores the copy into the skin. `SkinPartitionWatch.h` watches the copy
  until a capture has it. OBody's morphs go the same way. NiOverride stores its shader
  values straight into the property and its material. They are seen when a texture override comes with them, and a drawn actor's hair and skin
  tint always is. An emissive colour or multiple, alpha, glossiness, specular strength or lighting effect that changes alone is seen only with
  a later report or texture change.
- **Improved Camera** hides the player's body or arms by storing 0 into the root's `fadeAmount`. The main thread reads that amount of the
  player's two roots at each frame's start. With the arms' root at 0 the first-person view is not drawn.
- **Faster HDT-SMP** writes bones after the actor's world pass. The capture compares actors' bones with their records and publishes the changed actors
  again (`WriterPublish.cpp`). A plugin can have it move placed objects too, such as banners. The skins of placed models that name a physics
  file (extra data `HDT Skinned Mesh Physics Object`) are read at the same
  point (`ValueLane::PublishPhysicsSkins`).
- **XPMF** stores a new mesh into a shape and then releases the old one through the game. `MeshReleaseWatch` takes the release as the event. A plugin
  that swaps meshes in another way has to report the store (`SWF_FIELD_MESH`).

Some mods have to report before DCLF can follow them:

- **SmoothTerrain** stores a finer mesh into a land quad, or its own mesh back, and does the same to decals. It calls no engine function and keeps the
  old mesh, so nothing tells DCLF, and the ground is drawn with the mesh it had. A
  `NotifyWritten(&shape, SWF_FIELD_MESH)` at the end of its `TerrainSubdivision::setMesh` covers every swap: all its stores are made by then, and
  the old mesh is released later. Its swaps run on the main thread, as the report has to. The `modelBound` it stores with the mesh
  differs from the game's by a few units, so its land needs no update for it.

## Buffers and textures a plugin makes

What a plugin creates with the engine's device belongs to the side device, which the render graph can't read. CS copies what the scene draws with:

- **Vertex and index buffers** get a copy in the geometry pool (`EngineBuffers.cpp`, `PluginGeometry.h`). Later writes with `Map` or
  `UpdateSubresource` follow by themselves. Buffers the GPU writes (unordered access, stream output) are not copied. Storing the buffer into a shape
  still has to be reported.
- **Textures** in a material get a copy too (`SideTextures.h`), and the object joins the scene once it is there. The plugin's later writes are
  followed. The copy takes as much video memory again, and is converted when the device can't read its format, such as BGRX on Vulkan. Of a
  texture array the material reads the first slice its view shows, and of a cube array the first cube. Multisampled and 3D textures are not copied,
  since no game shader has a slot for them.
- **A view of a game texture** in a material reads the game's own texture with the view's format and mips, without a copy. A view of a texture the
  game draws into, or one that starts at another slice than the first, can't be read. For a
  [streamed](./texture-streaming.md) texture the plugin gets the game's own view, and a view of only some of its mips fails.

## Input and motion

**Mouse.** CS reads it on an input thread with Raw Input (`src/Input/InputThread.h`), and the game's own mouse read gets the thread's counts. The game
never acquires its DirectInput mouse.

- A hook on the game's mouse state, or on the input events made from it, sees what it saw before.
- A process has one Raw Input target per device class. A plugin that registers the mouse, or acquires a DirectInput mouse of its own, takes it from
  CS. CS checks once a second and takes it back. After three losses in a minute it reads the DirectInput mouse at 1 kHz instead. For a plugin that
  needs Raw Input, turn off "Read the Mouse With Raw Input" in Camera Latency Fix.
- Ten user32 functions are detoured for the whole process (`src/Input/CursorGate.h`), because plugins confine the cursor without asking who has
  the focus. They act as usual while the game's window is in the foreground. While another program is, `ClipCursor`, `SetCursorPos`, `ShowCursor`
  and `SetCapture` don't touch its cursor, and `SetForegroundWindow`, `SetActiveWindow`, `SetFocus` and `BringWindowToTop` can't bring the
  game's window back. `ShowWindow` and `SetWindowPos` still change the window, but don't activate it.

**Motion Interpolation.** A frame shows moving objects between their last two samples, so a plugin's transform is drawn up to one game update late.

- A step of more than 1,024 units is taken as a teleport and shown at once. A shorter scripted move slides over one update. A turn is always blended,
  whatever its size.
- A plugin that projects a world position for a marker uses the newest transform, so the marker can be slightly ahead of the drawn body.

## Plugins that write beside the simulation lane

The simulation lane lets NPC work run on after `Main::Update` returns. A plugin that writes actor bones or nodes from the main thread would race the
engine's world pass for the same skeletons, because nothing in the engine orders the two. While one of these is loaded, CS opens a window in which the
pass waits (`LaneWindows.cpp`):

| Plugin                                           | Window                                                       |
| ------------------------------------------------ | ------------------------------------------------------------ |
| CBPC                                             | `Main::Update`'s entry                                       |
| HDT-SMP                                          | from the temp effects call to CS's capture                   |
| Immersive Equipment Displays, Simple Dual Sheath | `Main::Update`'s epilogue, where they run their queued tasks |

The log line `[Lane] read windows:` names them. The windows cost main thread waits when many NPCs are loaded. Reporting the writes through SWF doesn't
replace them: a report says what changed, not when it is safe to write.

## ReShade

ReShade's installer puts one of two things on a PC, and which one works depends on the graphics mode:

| Install                                                                | DirectX 12 mode                      | Vulkan mode                                         |
| ---------------------------------------------------------------------- | ------------------------------------ | --------------------------------------------------- |
| "DirectX 10/11/12": its DLL as `dxgi.dll` or `d3d*.dll` beside the exe | works, with depth and its own menu   | kept idle, or the game stops with a message (below) |
| "Vulkan": a layer in the registry and a `ReShade.ini` beside the exe   | does nothing                         | works, with depth and its own menu                  |

A DirectX ReShade beside the exe also keeps the layer out: a second copy refuses to load into a process that has one.

ReShade wraps the devices that `D3D12CreateDevice` makes, and draws nothing on others. Where Windows' own D3D12 is too old, CS makes its device with
the factory of the Agility SDK it ships. With a DirectX ReShade in the process it calls `D3D12CreateDevice` instead, which then uses the same SDK
(`Native/D3D12Device.cpp`).

**Why the DirectX install can't stay in Vulkan mode.** NVIDIA's driver presents Vulkan through a D3D12 device and a DXGI swap chain of its own, and
ReShade hooks both for the whole process. As `dxgi.dll` it stops watching Windows' `dxgi.dll` at the game's first DXGI call. The driver then
makes its swap chain with a factory ReShade doesn't know and a command queue that is ReShade's wrapper, and the first presents crash in
`D3D12Core.dll` or `nvwgf2umx.dll`, on the driver's thread. It needs neither CS nor an overlay: a small Vulkan program that calls `CreateDXGIFactory1`
first crashes the same way.

`Compat/ReShade.cpp` looks for the export `ReShadeVersion` at plugin load, since other tools use the name `dxgi.dll` too. In Vulkan mode it:

1. loads Windows' `dxgi.dll` by its path before the game's first DXGI call, so ReShade watches it, and checks that ReShade wraps a factory made there;
2. sets `RESHADE_DISABLE_EFFECT_RUNTIME`, which ReShade 6.9 and later read at every swap chain, so it makes no effects and no menu;
3. shows a warning over the game and on the menu's home page.

If ReShade is older than 6.9 or doesn't watch Windows' `dxgi.dll`, the game stops with a message that says what to do.

## Known issues that come from other mods

Look here before you hunt one of these. They happen without CS too.

- **Held weapons jump for one frame, a few seconds after a load.** XPMSE's script `XPMSEWeaponStyleScaleEffect` sets node scales through RaceMenu's
  NiOverride. That rewrites the whole local transform from its stored base, so for one update the `WEAPON` node has the skeleton's default pose. NPCs
  show it as they load. Hide the script to confirm.
- **Crash some seconds into a load after "Yes" to activating a save's inactive content.** One of the plugins to activate has a missing master.
  `TESDataHandler::LoadFiles` stops at it before it loads anything, `Main::ResetGame` ignores that, and the game goes on without any plugin until
  `TESObjectREFR::InitItemImpl` reads through a null player base. The crash log lists 0 plugins. Answer No, or install the master.
- **Cloaks and hair blow further at a low update rate.** HDT-SMP's wind depends on the length of its step. The game shows the same when it is limited
  to that rate.
- **A blue or grey sheet sweeps through a hall and hides its far end, like missing walls with the sky behind.** It lasts some seconds and starts
  about 15 seconds after you arrive. The game blends the fog of two weathers value by value, and Helios.esp's weathers have a fog of near 0, power 0
  and maximum 0. Blending to one from a weather with fog, the power falls towards 0 while there is still some fog. The fog is then nothing before the
  near distance and at its maximum right behind it, and the near distance moves to the eye. Two weathers of Helios blend without it. Interiors that
  take their fog from the weather show it.

