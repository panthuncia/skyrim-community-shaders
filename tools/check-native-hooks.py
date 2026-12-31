#!/usr/bin/env python3
"""
check-native-hooks.py — Every hook on the engine's rendering is a known one that runs.

CS drives the frame itself, so most of the engine's render functions, Main::RenderScene and what it calls among them, are never
entered. A hook on one of those installs without an error and never runs: port its work and don't install it.

This check fails on a hook that RUNS does not name, on a shader, shader property's passes, image effect, accumulator, culling
process, shadow light or cube camera vtable, or inside or on one of RENDER_FUNCTIONS. It also fails on a name in RUNS that no such
hook has. Add a hook to RUNS once a log line in its thunk has shown that it runs.

It sees a hook only when the install statement itself names the vtable or the RelocationID, not one kept in a variable first.

Usage:
    python tools/check-native-hooks.py          # CI mode: exit 1 on any violation
"""

import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cpp_code import sources  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent

# The ports themselves: what they hook is their own entry.
EXCLUDED = (
    "src/EnginePorts/",
    "src/RenderGraph/",
    "src/SceneRenderer/",
    "src/Snapshot/",
    "src/Simulation/",
)

RENDER_VTABLE_RE = re.compile(
    r"VTABLE_(?:BS\w*Shader|BSShaderAccumulator|BSCullingProcess|BSCubeMapCamera|BSShadow\w*Light|BSImagespaceShader\w*|ImageSpaceEffect\w*)\["
)
# The shader properties' render pass slots; their other slots are loading.
PASS_SLOTS = {"0x27", "0x2a", "0x2b", "0x2c", "0x2d"}
PROPERTY_VTABLE_RE = re.compile(r"VTABLE_BS\w*ShaderProperty\[")

# SE Address Library ids: the functions the frame draws with, and those whose call sites CS's driver runs. The post chain's call
# sites (99023, 100430) are left out: only the ImageSpace port hooks them.
RENDER_FUNCTIONS = {
    "35560": "Main::RenderPlayerView",
    "35561": "Main::RenderWaterEffects",
    "75570": "Renderer::SetPerFrameBuffers",
    "75580": "BSGraphics::SetDirtyStates",
    "79947": "MenuManager::DrawInterface",
    "99938": "Main::RenderWorld",
    "100306": "VolumetricLighting::Render",
    "100411": "Main::RenderFirstPersonView",
    "100419": "CalculateActiveShadowCasterLights",
    "100458": "BSShaderRenderTargets::Create",
    "100475": "VolumetricLighting::Apply",
    "100486": "VolumetricLighting::Blur",
    "100565": "BSLightingShader::SetupGeometry",
    "100847": "BSInstanceTriShape's draw",
    "100852": "BSBatchRenderer's pass loop",
    "100854": "BSBatchRenderer::RenderPassImmediately",
    "100871": "BSBatchRenderer's pass loop",
    "100877": "BSBatchRenderer's pass loop",
    "100952": "BSImagespaceShader::DispatchComputeShader",
    "101339": "BSShader::LoadShaders",
    "101341": "BSShader::BeginTechnique",
    "101495": "BSShadowDirectionalLight::RenderShadowmaps",
    "101499": "BSShadowDirectionalLight::UpdateCamera",
    "101633": "BSLightingShader::GetPixelTechnique",
}

# The hooks on the engine's rendering that run, and when.
RUNS = {
    "AppendVirtual": "a cull by the engine or a plugin",
    "BSLightingShaderProperty_SetupGeometry": "as an object's 3D loads",
    "BSShaderRenderTargets_Create": "startup",
    "BSShader_LoadShaders": "startup",
    "CreateCubemapRenderTarget_Reflections": "startup",
    "CreateDepthStencil_PrecipitationMask": "startup",
    "CreateDepthStencil_Reflections": "startup",
    "CreateDepthStencil_VolumetricLighting": "startup",
    "CreateRenderTarget_Main": "startup",
    "CreateRenderTarget_MotionVectors": "startup",
    "CreateRenderTarget_Normals": "startup",
    "CreateRenderTarget_NormalsSwap": "startup",
    "CreateRenderTarget_RefractionNormals": "startup",
    "CreateRenderTarget_SnowSwap": "startup",
    "CreateRenderTarget_UnderwaterMask": "startup",
    "Main_Precipitation_RenderOcclusion": "each world frame",
    "Main_RenderFirstPersonView": "each world frame in first person",
    "Main_RenderShadowMaps": "each world frame",
    "Main_RenderWorld": "each world frame",
}

INSTALL_RE = re.compile(r"\bstl::(write_vfunc|write_thunk_call|write_thunk_jmp|detour_thunk)\s*<")


def strip_comments(text: str) -> str:
    """Blank comments, keeping strings and newlines (length-preserving)."""

    def blank(match: re.Match) -> str:
        found = match.group(0)
        return found if found.startswith('"') else re.sub(r"[^\n]", " ", found)

    return re.sub(r'"(?:[^"\\\n]|\\.)*"|//[^\n]*|/\*.*?\*/', blank, text, flags=re.S)


def template_args(text: str, start: int) -> tuple[list[str], int]:
    """The template arguments that begin after the '<' at start - 1, and the position after the closing '>'."""
    args, depth, begin, i = [], 1, start, start
    while i < len(text):
        c = text[i]
        if c in "<(":
            depth += 1
        elif c in ">)":
            depth -= 1
        if depth == 0 or (c == "," and depth == 1):
            args.append(re.sub(r"\s+", "", text[begin:i]))
            begin = i + 1
            if depth == 0:
                return args, i + 1
        i += 1
    return args, i


def short(name: str) -> str:
    """The hook's own name: without the scopes before it, and without template arguments."""
    return name.split("<", 1)[0].rsplit("::", 1)[-1]


def statement(text: str, start: int) -> str:
    end = text.find(";", start)
    return text[start : end if end >= 0 else len(text)]


def draws(kind: str, args: list[str], call: str) -> bool:
    if kind == "write_vfunc":
        return bool(RENDER_VTABLE_RE.search(call)) or (args[0].lower() in PASS_SLOTS and bool(PROPERTY_VTABLE_RE.search(call)))
    found = re.search(r"\bRelocationID\(\s*(\d+)", call)
    return bool(found) and found.group(1) in RENDER_FUNCTIONS


def main() -> int:
    failures = []
    found = set()
    for name, text in sources(ROOT, "src", suffixes=(".cpp", ".h")):
        if "stl::" not in text or name.startswith(EXCLUDED):
            continue
        text = strip_comments(text)
        for match in INSTALL_RE.finditer(text):
            args, end = template_args(text, match.end())
            if not draws(match.group(1), args, statement(text, end)):
                continue
            hook = short(args[-1] if match.group(1) == "write_vfunc" else args[0])
            found.add(hook)
            if hook not in RUNS:
                line = text.count("\n", 0, match.start()) + 1
                failures.append(f"{name}:{line}: {hook} hooks the engine's rendering and is not in RUNS")
    failures += [f"RUNS names {hook}, but no hook on the engine's rendering has that name" for hook in RUNS if hook not in found]
    for failure in failures:
        print(failure)
    if failures:
        print(f"\n{len(failures)} problem(s). CS never enters most of these functions, and a hook on one never runs. See tools/check-native-hooks.py.")
        return 1
    print(f"{len(found)} hooks on the engine's rendering are known to run.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
