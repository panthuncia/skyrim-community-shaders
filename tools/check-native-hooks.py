#!/usr/bin/env python3
"""
check-native-hooks.py — Every hook on the engine's rendering is declared as one that runs in native.

CS drives the frame itself, so most of the engine's render functions are never entered and a hook on one installs without an
error and never runs. A hook that does run is declared with NativeHooks::Reached (src/Utils/NativeHooks.h) beside the install, and
a test run reports at exit each declared hook that never ran. This check fails on:

  1. A hook on a shader, shader property's passes, image effect, accumulator, culling process, shadow light or cube camera vtable,
     or inside or on one of RENDER_FUNCTIONS, that its file does not declare.
  2. A declared hook whose thunk never calls NativeHooks::Fired, so it would always be reported as missed.

It sees a hook only when the install statement itself names the vtable or the RelocationID, not one kept in a variable first.

Usage:
    python tools/check-native-hooks.py          # CI mode: exit 1 on any violation
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC_DIR = ROOT / "src"

# The ports themselves (what they hook is their own entry), and code that only names draws in a capture.
EXCLUDED = (
    "src/EnginePorts/",
    "src/RenderGraph/",
    "src/SceneRenderer/",
    "src/Snapshot/",
    "src/Simulation/",
    "src/FrameAnnotations.cpp",  # draw names for the D3D11 frame debuggers
)

RENDER_VTABLE_RE = re.compile(
    r"VTABLE_(?:BS\w*Shader|BSShaderAccumulator|BSCullingProcess|BSCubeMapCamera|BSShadow\w*Light|BSImagespaceShader\w*|ImageSpaceEffect\w*)\["
)
# The shader properties' render pass slots; their other slots are loading.
PASS_SLOTS = {"0x27", "0x2A", "0x2B", "0x2C", "0x2D"}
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

INSTALL_RE = re.compile(r"\bstl::(write_vfunc|write_thunk_call|write_thunk_jmp|detour_thunk|detour_thunk_ignore_func)\s*<")
DECLARE_RE = re.compile(r"\bNativeHooks::Reached\s*<")
FIRED_RE = re.compile(r"\bNativeHooks::Fired\s*<")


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
        slot = args[0].lower()
        return bool(RENDER_VTABLE_RE.search(call)) or (
            bool(PROPERTY_VTABLE_RE.search(call)) and slot in {s.lower() for s in PASS_SLOTS}
        )
    found = re.search(r"\bRelocationID\(\s*(\d+)", call)
    return bool(found) and found.group(1) in RENDER_FUNCTIONS


def main() -> int:
    failures = []
    fired = set()
    reached = []
    hooks = 0
    for path in sorted(p for p in SRC_DIR.rglob("*") if p.suffix in (".cpp", ".h")):
        name = path.relative_to(ROOT).as_posix()
        text = path.read_text(encoding="utf-8-sig", errors="replace")
        if "stl::" not in text and "NativeHooks::" not in text:
            continue
        text = strip_comments(text)
        for match in FIRED_RE.finditer(text):
            fired.update(short(a) for a in template_args(text, match.end())[0])
        declared = set()
        for match in DECLARE_RE.finditer(text):
            line = text.count("\n", 0, match.start()) + 1
            for arg in template_args(text, match.end())[0]:
                declared.add(short(arg))
                if name != "src/Utils/NativeHooks.h":
                    reached.append((name, line, short(arg)))
        if name.startswith(EXCLUDED):
            continue
        for match in INSTALL_RE.finditer(text):
            args, end = template_args(text, match.end())
            if not draws(match.group(1), args, statement(text, end)):
                continue
            hooks += 1
            hook = short(args[-1] if match.group(1) == "write_vfunc" else args[0])
            if hook not in declared:
                line = text.count("\n", 0, match.start()) + 1
                failures.append(f"{name}:{line}: {hook} hooks the engine's rendering without NativeHooks::Reached beside the install")
    for name, line, hook in reached:
        if hook not in fired:
            failures.append(f"{name}:{line}: {hook} is declared, but its thunk does not call NativeHooks::Fired")
    for failure in failures:
        print(failure)
    if failures:
        print(f"\n{len(failures)} problem(s). Native never enters most of these functions, and a hook on one never runs. See src/Utils/NativeHooks.h.")
        return 1
    print(f"{hooks} hooks on the engine's rendering are declared.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
