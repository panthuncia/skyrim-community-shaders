#!/usr/bin/env python3
"""Compile the game's and the features' shaders with DXC, to SPIR-V (Vulkan) and to DXIL (D3D12), as Community Shaders does at runtime.

- game: the shaders the engine's draws use (Lighting, Effect, Water, ...), in every variant of .github/configs/shader-validation.yaml and
  shader-validation-terrain-vt.yaml.
- features: every other shader below a folder, for each entry point it declares, with the variants of
  .github/configs/feature-shader-variants.json. Each is built with no global defines, with Linear Lighting, and with Linear Lighting plus
  ACEScg (LinearLighting::GetCommonShaderDefines).

DXC validates what it builds. With tools/shader-check built, it also looks for SPIR-V that a GPU driver compiles wrongly. With
tools/pulled-source built, it also compiles the form of the engine's shaders whose source the game rewrites.
Exit code 0 when every build passes.

Usage:
  python tools/validate-shaders.py [game|features ...] [--shader-dir build/ALL/aio/Shaders | --from-source] [--dxc PATH] [--jobs N]
"""

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from importlib import import_module
from pathlib import Path
from typing import NamedTuple

dual_target = import_module("check-dual-target-shaders")

ROOT = Path(__file__).resolve().parents[1]
GAME_CONFIGS = [ROOT / ".github/configs" / name for name in ("shader-validation.yaml", "shader-validation-terrain-vt.yaml")]
FEATURE_CONFIG = ROOT / ".github/configs/feature-shader-variants.json"
FORMATS = ("spirv", "dxil")

GAME_STAGES = {"PSHADER": "ps", "VSHADER": "vs", "CSHADER": "cs"}
STAGE_DEFINES = {"ps": "PSHADER", "vs": "VSHADER", "cs": "COMPUTESHADER"}
GLOBAL_VARIANTS = {
    "base": [],
    "ll": ["ENABLE_LL", "CS_GAME_GAMMA=1.6"],
    "ll+acescg": ["ENABLE_LL", "CS_GAME_GAMMA=1.6", "ENABLE_ACESCG"],
}

# What the scene renderer compiles its stages with. This is a copy: when a define changes in the C++ that builds these stages, change it
# here. A diagnostic capture's stages.csv has the defines of every stage a running game really built.
SCENE = ["DCLF_ORG=1", "DCLF_BINDLESS=1", "DCLF_BINDLESS_DRAW=1", "DCLF_POINT_LIGHT_TABLE_LIGHTS=128"]
SCENE_SHIFTS = ["-fvk-b-shift", "0", "0", "-fvk-t-shift", "200", "0", "-fvk-s-shift", "400", "0", "-fvk-u-shift", "500", "0"]
# The engine draws that are render graph passes of their own (EngineDrawProgram.cpp).
PASS = ["CS_ORG_BINDLESS=1"]
PASS_SHADERS = {"Sky.hlsl", "BloodSplatter.hlsl"}
SCENE_SHADERS = {"Lighting.hlsl", "Effect.hlsl", "Water.hlsl", "RunGrass.hlsl", "DistantTree.hlsl", "Utility.hlsl", "Particle.hlsl"}
# Plain indirect draws read their rows themselves. Every draw of the first set is one; the second set is also built for pushed draws.
# The game rewrites the second set's source for it (PulledSource.cpp, which tools/pulled-source runs here). The third set's compiles
# only after that.
PULLED = [*SCENE, "DCLF_PULLED=1"]
PULLED_SHADERS = {"RunGrass.hlsl", "DistantTree.hlsl"}
BOTH_FORMS_SHADERS = {"Lighting.hlsl", "Effect.hlsl", "Water.hlsl", "Particle.hlsl"}
REWRITE_ONLY_SHADERS = {"Lighting.hlsl", "Effect.hlsl"}

SUFFIX_STAGES = [(".cs.hlsl", "cs"), ("CS.hlsl", "cs"), (".ps.hlsl", "ps"), ("PS.hlsl", "ps"), (".vs.hlsl", "vs"), ("VS.hlsl", "vs")]

CS_ENTRY_RE = re.compile(r"\[numthreads[^\]]*\]\s*(?:\[[^\]]*\]\s*)*void\s+(\w+)\s*\(")
PS_ENTRY_RE = re.compile(r"^\s*[\w:]+\s+(\w+)\s*\([^)]*\)\s*:\s*SV_TARGET", re.I | re.M)


class Build(NamedTuple):
    shader: str
    stage: str
    entry: str
    defines: tuple
    hlsl_version: str
    shifts: bool
    name: str
    rewritten: bool = False  # from the source tools/pulled-source writes


def assemble_from_source(target):
    shutil.copytree(ROOT / "extern/ORGModuleServices/shaders", target / "ORGModuleServices", dirs_exist_ok=True)
    for folder in [ROOT / "package/Shaders", *sorted((ROOT / "features").glob("*/Shaders"))]:
        shutil.copytree(folder, target, dirs_exist_ok=True)


def utility_forms(defines):
    """Utility.hlsl's masks and local map are render graph passes, and the menu scenes draw depth and shadow maps in one too."""
    pass_form, scene_form = (PASS, False), (PULLED, True)
    if any(define.startswith("RENDER_SHADOWMASK") for define in defines):
        return [pass_form] if "RENDER_DEPTH" in defines else []
    if defines.keys() & {"RENDER_BASE_TEXTURE", "LOCALMAP_FOGOFWAR"}:
        return [pass_form]
    return [scene_form, pass_form] if defines.keys() & {"RENDER_DEPTH", "RENDER_SHADOWMAP", "RENDER_SHADOWMAP_PB"} else [scene_form]


def game_forms(shader, stage, defines):
    """The define sets the renderer adds to a variant, each with whether it is the scene renderer's."""
    if shader in PASS_SHADERS or (shader == "Particle.hlsl" and "ENVCUBE" in defines):
        return [(PASS, False)]
    if shader not in SCENE_SHADERS:
        sys.exit(f"{shader} is in {' or '.join(path.name for path in GAME_CONFIGS)}, but this tool does not know how the renderer builds it")
    if shader == "Utility.hlsl":
        return utility_forms(defines)
    if shader in PULLED_SHADERS:
        return [(PULLED, True)]
    forms = [(SCENE + ["DCLF_PULLED_VERTICES=1"] if stage == "vs" else SCENE, True)]
    if shader in BOTH_FORMS_SHADERS:
        forms.append(([*PULLED, "DCLF_PULLED_ROWS=1"], True))
    return forms


def game_builds(config):
    """The config's variants, each in the form the renderer builds its file in. The engine's shaders are HLSL 2018."""
    for shader in config["shaders"]:
        for stage_define, stage_config in shader["configs"].items():
            stage = GAME_STAGES[stage_define]
            for entry in stage_config["entries"]:
                defines = dict.fromkeys([stage_define, *stage_config.get("common_defines", []), *entry.get("defines", [])])
                for form, scene in game_forms(shader["file"], stage, defines):
                    rewritten = shader["file"] in BOTH_FORMS_SHADERS and "DCLF_PULLED_ROWS=1" in form
                    name = f"{entry['entry']} (pulled)" if rewritten else entry["entry"]
                    yield Build(shader["file"], stage, "main", (*defines, *form), "2018", scene, name, rewritten)


def stage_of(shader):
    return next((stage for suffix, stage in SUFFIX_STAGES if shader.endswith(suffix)), None)


def discover_entries(source, stage):
    if re.search(r"\bmain\s*\(", source):
        return ["main"]
    return {"cs": CS_ENTRY_RE, "ps": PS_ENTRY_RE}[stage].findall(source) if stage in ("cs", "ps") else []


def feature_builds(shader_dir, config):
    """Yields the builds of every shader below a folder, and of the ones above that the config names."""
    variants, skip = config["variants"], config["skip"]
    jobs = {}
    for path in sorted(shader_dir.rglob("*.hlsl")):
        rel = path.relative_to(shader_dir).as_posix()
        stage = stage_of(rel)
        # The render graph library's shaders are checked in its own repository. A file whose name gives no stage is an include, or listed.
        if "/" not in rel or not stage or rel in skip or rel.startswith("ORGModuleServices/"):
            continue
        entries = discover_entries(path.read_text(encoding="utf-8", errors="ignore"), stage)
        for entry in entries or ([] if rel in variants else ["main"]):
            jobs[(rel, stage, entry)] = {()}
    for shader, listed in variants.items():
        if not (shader_dir / shader).is_file():
            sys.exit(f"{shader} is in {FEATURE_CONFIG.name} but not in {shader_dir}")
        builds = {}
        for variant in listed:
            builds.setdefault((shader, variant.get("stage") or stage_of(shader) or "cs", variant.get("entry", "main")), set()).add(tuple(variant["defines"]))
        jobs.update(builds)
    for (shader, stage, entry), sets in jobs.items():
        for defines in sorted(sets):
            for name, extra in GLOBAL_VARIANTS.items():
                yield Build(shader, stage, entry, (*PASS, STAGE_DEFINES[stage], *defines, *extra), "2018" if shader in config["hlsl2018"] else "2021", False,
                            f"{stage} {entry} {name} {' '.join(defines)}".rstrip())


def unlisted_shaders(shader_dir, builds, skip):
    """Shaders below a folder that C++ names but no build compiles: their names give no stage, and the config does not list them."""
    sources = "\n".join(path.read_text(encoding="utf-8", errors="ignore") for path in (ROOT / "src").rglob("*") if path.suffix in (".cpp", ".h"))
    built = {build.shader for build in builds} | set(skip)
    found = (path.relative_to(shader_dir).as_posix() for path in shader_dir.rglob("*.hlsl"))
    # A whole name only: aces.hlsl is not named by ColorSpaces.hlsli.
    return sorted(rel for rel in found if "/" in rel and not rel.startswith("ORGModuleServices/") and rel not in built and re.search(rf"(?<!\w){re.escape(rel.rsplit('/', 1)[1])}(?!\w)", sources))


def affected_shaders(shader_dir, changed):
    """The shaders that are in changed or include one of them, or None when a path is not in the shader folder."""
    include = re.compile(r'^[ \t]*#[ \t]*include[ \t]*["<]([^">]+)[">]', re.M)
    includers = {}
    known = set()
    for path in shader_dir.rglob("*"):
        if path.suffix.lower() not in (".hlsl", ".hlsli", ".h"):
            continue
        rel = path.relative_to(shader_dir).as_posix().lower()
        known.add(rel)
        for name in include.findall(path.read_text(encoding="utf-8", errors="ignore")):
            name = name.replace("\\", "/").lower()
            # Beside the including file, or from the root.
            for target in (os.path.normpath(os.path.join(os.path.dirname(rel), name)).replace("\\", "/"), os.path.normpath(name).replace("\\", "/")):
                includers.setdefault(target, set()).add(rel)
    pending = [path.replace("\\", "/").lower() for path in changed]
    if any(path not in known for path in pending):
        return None
    affected = set()
    while pending:
        path = pending.pop()
        if path not in affected:
            affected.add(path)
            pending += includers.get(path, ())
    return affected


def rewrite_sources(tool, shader_dir, target):
    """The game's rewrite of the shaders that are built in both forms, in a folder of their own."""
    result = subprocess.run([str(tool), str(shader_dir), str(target), *sorted(BOTH_FORMS_SHADERS)], capture_output=True, text=True, errors="replace")
    if result.returncode:
        sys.exit(f"the pulled builds' source rewrite failed:\n{result.stderr or result.stdout}")


def compile_one(tools, shader_dir, build, output_format, output):
    flags = tools["spirv"] + (SCENE_SHIFTS if build.shifts else []) if output_format == "spirv" else []
    command = [str(tools["dxc"]), "-nologo", "-HV", build.hlsl_version, "-T", f"{build.stage}_6_6", "-E", build.entry, *flags, "-I", str(shader_dir)]
    for define in build.defines:
        command += ["-D", define]
    check = tools["shader_check"] if output_format == "spirv" else None
    if check:
        command.append("-Zi")  # so a finding has its line, and an annotation in the source counts
    result = subprocess.run([*command, "-Fo", str(output), str((tools["rewritten"] if build.rewritten else shader_dir) / build.shader)], capture_output=True, text=True, errors="replace")
    text = result.stdout + result.stderr
    if result.returncode == 0 and check:
        result = subprocess.run([str(check), str(output)], capture_output=True, text=True, errors="replace")
        if result.returncode:
            text = result.stdout + result.stderr
    output.unlink(missing_ok=True)
    if result.returncode == 0:
        return ""
    errors = [line for line in text.splitlines() if "error" in line.lower()] or text.splitlines() or [f"exit code {result.returncode}"]
    return "\n  ".join(errors[:5])


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("sets", nargs="*", metavar="game|features", help="What to compile (default: both)")
    parser.add_argument("--shader-dir", type=Path, default=ROOT / "build/ALL/aio/Shaders")
    parser.add_argument("--from-source", action="store_true", help="assemble package/ and features/ shaders into a temporary folder")
    parser.add_argument("--dxc", help="dxc.exe (default: the Vulkan SDK's)")
    parser.add_argument("--shader-check", help="shader-check.exe (default: build/shader-check, when built; see tools/shader-check/CMakeLists.txt)")
    parser.add_argument("--pulled-source", type=Path, default=ROOT / "build/pulled-source/pulled-source.exe",
                        help="pulled-source.exe (default: build/pulled-source, when built; see tools/pulled-source/CMakeLists.txt)")
    parser.add_argument("--format", choices=FORMATS, action="append", help="default: both")
    parser.add_argument("--filter", metavar="REGEX", help="only the builds whose '<shader>: <variant>' matches")
    parser.add_argument("--every", type=int, default=1, metavar="N", help="only every Nth build, for a quick look")
    parser.add_argument("--changed-files", metavar="@FILE", help="a list of shader files, relative to the shader folder: compiles only the shaders that "
                        "are or include one (tools/validate_changed_shaders.py)")
    parser.add_argument("--jobs", type=int, default=os.cpu_count())
    args = parser.parse_args()
    sets = args.sets or ["game", "features"]
    if set(sets) - {"game", "features"}:
        parser.error("a set is game or features")

    tools = {"dxc": dual_target.find_dxc(args.dxc), "spirv": dual_target.spirv_flags(), "shader_check": dual_target.find_shader_check(args.shader_check)}
    with tempfile.TemporaryDirectory() as temp:
        shader_dir, output_dir = args.shader_dir, Path(temp, "out")
        output_dir.mkdir()
        if args.from_source:
            shader_dir = Path(temp, "Shaders")
            assemble_from_source(shader_dir)
        elif not shader_dir.is_dir():
            sys.exit(f"{shader_dir} does not exist: build the prepare_shaders target or pass --from-source")

        builds, unlisted = [], []
        if "game" in sets:
            import yaml  # the features need no package

            for path in GAME_CONFIGS:
                builds += game_builds(yaml.load(path.read_text(encoding="utf-8"), Loader=getattr(yaml, "CSafeLoader", yaml.SafeLoader)))
        if "features" in sets:
            config = json.loads(FEATURE_CONFIG.read_text(encoding="utf-8"))
            features = list(feature_builds(shader_dir, config))
            unlisted = unlisted_shaders(shader_dir, features, config["skip"])
            builds += features
        if args.changed_files:
            changed = Path(args.changed_files.removeprefix("@")).read_text(encoding="utf-8").splitlines()
            affected = affected_shaders(shader_dir, [line for line in changed if line.strip()])
            if affected is None:
                print("a changed file is not in the shader folder: compiling everything")
            else:
                builds = [build for build in builds if build.shader.lower() in affected]
        if args.filter:
            builds = [build for build in builds if re.search(args.filter, f"{build.shader}: {build.name}")]
        builds = builds[:: args.every]
        rewrites = args.pulled_source.is_file()
        if not rewrites:
            builds = [build._replace(rewritten=False) for build in builds if not (build.rewritten and build.shader in REWRITE_ONLY_SHADERS)]
        elif any(build.rewritten for build in builds):
            tools["rewritten"] = Path(temp, "Rewritten")
            rewrite_sources(args.pulled_source, shader_dir, tools["rewritten"])
        tasks = [(build, output_format) for build in builds for output_format in args.format or FORMATS]
        with ThreadPoolExecutor(args.jobs) as pool:
            errors = list(pool.map(lambda task: compile_one(tools, shader_dir, *task[1], output_dir / str(task[0])), enumerate(tasks)))

    failed = Counter()
    for (build, output_format), error in zip(tasks, errors):
        if error:
            failed[build.shader] += 1
            print(f"FAIL {build.shader}: {build.name} [{output_format}]\n  {error}")
    for shader, count in failed.most_common():
        print(f"{shader}: {count} failed")
    for shader in unlisted:
        print(f"UNLISTED {shader}: C++ names it, but its name gives no stage. Add its entries to {FEATURE_CONFIG.name}")
    print(f"{len(tasks)} compiles of {len({build.shader for build in builds})} shaders, {failed.total()} failed")
    if not tools["shader_check"]:
        print("driver hazards: NOT CHECKED, build/shader-check/shader-check.exe is not built (tools/shader-check/CMakeLists.txt)")
    if "game" in sets and not rewrites:
        print("pulled Lighting and Effect: NOT CHECKED, build/pulled-source/pulled-source.exe is not built (tools/pulled-source/CMakeLists.txt)")
    return 1 if failed or unlisted else 0


if __name__ == "__main__":
    sys.exit(main())
