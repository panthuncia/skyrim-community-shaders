"""Compile dual-target shaders (Common/OrgResources.hlsli) for every target they must build for.

Each shader is built twice with DXC, as *_6_6 with CS_ORG_BINDLESS:
- SPIR-V with BasicRHI's Vulkan ABI (rhi_shader_abi.h), for Vulkan.
- DXIL, for D3D12.

It also reads the ORG push block's size from the DXIL reflection and fails above 128 bytes.
Exit code 0 when every build passes.
"""

import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_SHADERS = [
    "tests/Shaders/OrgResourcesSampleCS.hlsl",
    "tests/Shaders/OrgSharedConstantsSampleCS.hlsl",
    "features/IBL/Shaders/IBL/DiffuseIBLCS.hlsl",
    "features/Grass Collision/Shaders/GrassCollision/CollisionUpdateCS.hlsl",
    "docs/new-feature-template/New Feature/Shaders/NewFeature/SaturationCS.hlsl",
]
MAX_PUSH_BYTES = 128
# The render graph adds these to every program (RenderGraph/ProgramBuild.cpp).
STAGE_DEFINES = {"cs": "COMPUTESHADER", "ps": "PSHADER", "vs": "VSHADER"}


def find_dxc(explicit):
    if explicit:
        return Path(explicit)
    sdk = os.environ.get("VULKAN_SDK")
    candidates = [Path(sdk) / "Bin/dxc.exe"] if sdk else []
    candidates += sorted(Path("C:/VulkanSDK").glob("*/Bin/dxc.exe"), reverse=True)
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    raise RuntimeError("dxc.exe not found: pass --dxc or set VULKAN_SDK")


def spirv_flags():
    abi = (ROOT / "extern/BasicRHI/rhi_shader_abi.h").read_text()

    def constant(name):
        match = re.search(rf"\b{name}\s*=\s*(\d+)\s*;", abi)
        if not match:
            raise RuntimeError(f"Missing shader ABI constant: {name}")
        return match.group(1)

    flags = ["-spirv", "-fvk-use-dx-layout", "-fvk-use-dx-position-w", "-fspv-use-unknown-image-format", "-fspv-target-env=vulkan1.3",
             "-D", "BASICRHI_SHADER_API_VULKAN=1"]
    for option, name in [("resource", "RESOURCE"), ("sampler", "SAMPLER"), ("counter", "COUNTER")]:
        flags += [f"-fvk-bind-{option}-heap", constant(f"VULKAN_{name}_DESCRIPTOR_HEAP_BINDING"),
                  constant("VULKAN_DESCRIPTOR_HEAP_SET")]
    return flags


def stage_of(path):
    stem = path.stem.lower()
    for suffix, stage in [("cs", "cs"), ("ps", "ps"), ("vs", "vs")]:
        if stem.endswith(suffix):
            return stage
    return "cs"


def stage_library_shaders(output_dir):
    # The build stages these at Data/Shaders/ORGModuleServices, and the shaders include them by that path.
    staged = output_dir / "include"
    shutil.copytree(ROOT / "extern/ORGModuleServices/shaders", staged / "ORGModuleServices", dirs_exist_ok=True)
    return staged


def include_dirs(path, library):
    # The shader's own Shaders folder, package/Shaders, then every feature's: the merged layout of Data/Shaders.
    dirs = [library]
    for parent in path.parents:
        if parent.name == "Shaders":
            dirs.append(parent)
            break
    for d in [ROOT / "package/Shaders", *sorted(ROOT.glob("features/*/Shaders"))]:
        if d not in dirs:
            dirs.append(d)
    return [arg for d in dirs for arg in ("-I", str(d))]


def run(name, command):
    result = subprocess.run(command, capture_output=True, text=True)
    status = "ok" if result.returncode == 0 else "FAILED"
    print(f"  {name}: {status}")
    if result.returncode != 0:
        print(result.stdout + result.stderr)
    return result


def find_shader_check(explicit):
    if explicit:
        return Path(explicit)
    path = ROOT / "build/shader-check/shader-check.exe"
    return path if path.is_file() else None


def push_bytes(dxc, dxil):
    dump = subprocess.run([str(dxc), "-dumpbin", str(dxil)], capture_output=True, text=True).stdout
    match = re.search(r"\}\s*OrgBindings;\s*;\s*Offset:\s*\d+\s+Size:\s*(\d+)", dump)
    return int(match.group(1)) if match else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("shaders", nargs="*", help="Shader paths, repo-relative or absolute (default: DEFAULT_SHADERS: the samples, two features and the feature template)")
    parser.add_argument("--dxc", help="dxc.exe (default: the Vulkan SDK's)")
    parser.add_argument("--spirv-val", help="spirv-val.exe (default: beside dxc.exe, when present)")
    parser.add_argument("--shader-check", help="shader-check.exe (default: build/shader-check, when built; see tools/shader-check/CMakeLists.txt)")
    parser.add_argument("--entry", default="main")
    parser.add_argument("--stage", choices=["cs", "ps", "vs"],
                        help="The stage of every shader (default: from the file name, *CS/*PS/*VS, else cs)")
    parser.add_argument("-D", "--define", action="append", default=[], metavar="NAME[=VALUE]",
                        help="A define for every build of every shader (repeat for more)")
    parser.add_argument("--output-dir", type=Path, default=ROOT / "build/dual-target-shaders")
    parser.add_argument("--hlsl-version", default="2021", choices=["2018", "2021"],
                        help="DXC -HV (default 2021; 2018 for sources with FXC's semantics, as RasterProgram::Desc::languageVersion builds them)")
    args = parser.parse_args()

    dxc = find_dxc(args.dxc)
    spirv_val = Path(args.spirv_val) if args.spirv_val else dxc.with_name("spirv-val.exe")
    shader_check = find_shader_check(args.shader_check)
    args.output_dir.mkdir(parents=True, exist_ok=True)
    library = stage_library_shaders(args.output_dir)

    failed = 0
    for shader in args.shaders or DEFAULT_SHADERS:
        path = Path(shader)
        path = path if path.is_absolute() else ROOT / path
        stage = args.stage or stage_of(path)
        includes = include_dirs(path, library)
        out = args.output_dir / path.stem
        print(path.relative_to(ROOT) if path.is_relative_to(ROOT) else path)

        defines = ["-D", STAGE_DEFINES[stage] + "=1"] + [arg for d in args.define for arg in ("-D", d if "=" in d else d + "=1")]
        common = ["-E", args.entry, *defines, *includes, str(path)]
        results = [
            run("DXC SPIR-V " + stage + "_6_6", [str(dxc), "-HV", args.hlsl_version, "-T", stage + "_6_6", *spirv_flags(), "-D", "CS_ORG_BINDLESS=1", "-Fo", f"{out}.spv", *common]),
            run("DXC DXIL " + stage + "_6_6", [str(dxc), "-HV", args.hlsl_version, "-T", stage + "_6_6", "-D", "CS_ORG_BINDLESS=1", "-Fo", f"{out}.dxil", *common]),
        ]
        ok = all(r.returncode == 0 for r in results)
        if shader_check and results[0].returncode == 0:
            # With debug info, so a finding has its line and an annotation in the source counts.
            debug = run("SPIR-V with debug info", [str(dxc), "-HV", args.hlsl_version, "-T", stage + "_6_6", *spirv_flags(), "-Zi", "-D", "CS_ORG_BINDLESS=1",
                                                   "-Fo", f"{out}.debug.spv", *common])
            ok = debug.returncode == 0 and run("driver hazards", [str(shader_check), f"{out}.debug.spv"]).returncode == 0 and ok
        if ok and spirv_val.is_file():
            ok = run("spirv-val", [str(spirv_val), "--target-env", "vulkan1.3", f"{out}.spv"]).returncode == 0
        if ok:
            size = push_bytes(dxc, f"{out}.dxil")
            if not size:
                print("  push block: none (the shader does not use ORG_PUSH_BLOCK)")
            elif size > MAX_PUSH_BYTES:
                print(f"  push block: {size} bytes, over the {MAX_PUSH_BYTES}-byte limit")
            else:
                print(f"  push block: {size} bytes")
            # The default shaders all have a block, so none there means the reflection text is no longer read right.
            ok = size <= MAX_PUSH_BYTES and (size > 0 or bool(args.shaders))
        failed += 0 if ok else 1

    if not shader_check:
        print("driver hazards: NOT CHECKED, build/shader-check/shader-check.exe is not built (tools/shader-check/CMakeLists.txt)")
    print("all targets built" if not failed else f"{failed} shader(s) failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
