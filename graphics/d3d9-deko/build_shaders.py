"""Compile the D3D9 interpreter with the devkitPro UAM host compiler."""

import argparse
from pathlib import Path
import subprocess


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--uam", required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--header", type=Path)
    parser.add_argument("--jit-header", type=Path)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    sources = Path(__file__).parent / "shaders"
    common = (sources / "interpreter_common.glsl").read_text(encoding="utf-8")
    if args.jit_header:
        def raw_string(name, value):
            if ')D9JIT"' in value:
                raise ValueError("GLSL contains the JIT header delimiter")
            return f'inline constexpr char {name}[] = R"D9JIT({value})D9JIT";\n'

        parts = ["#pragma once\nnamespace d3d9_deko::jit_sources {\n", raw_string("common", common)]
        for stage in ("vsh", "fsh"):
            source = (sources / f"interpreter_{stage}.glsl").read_text(encoding="utf-8")
            parts.append(raw_string(stage, source.split("\n", 1)[1]))
        parts.append("}\n")
        args.jit_header.parent.mkdir(parents=True, exist_ok=True)
        args.jit_header.write_text("".join(parts), encoding="utf-8")
    for stage, suffix, source_suffix, depth in (("vert", "vsh", "vsh", False),
                                                ("frag", "fsh", "fsh", False),
                                                ("frag", "depth_fsh", "fsh", True),
                                                ("frag", "fast_fsh", "fsh", False),
                                                ("frag", "fixed_fsh", "fsh", False),
                                                ("vert", "fast_vsh", "fast_vsh", False),
                                                ("vert", "fixed_vsh", "fixed_vsh", False),
                                                ("vert", "blend_vsh", "fixed_vsh", False)):
        filename = (f"{source_suffix}.glsl" if source_suffix in ("fast_vsh", "fixed_vsh")
                    else f"interpreter_{source_suffix}.glsl")
        source = (sources / filename).read_text(encoding="utf-8")
        version, rest = source.split("\n", 1)
        define = "#define D9_PIXEL 1\n" if stage == "frag" else ""
        if depth:
            define += "#define D9_DEPTH 1\n"
        if suffix in ("fast_fsh", "fixed_fsh"):
            define += "#define D9_FAST 1\n"
        if suffix == "fixed_fsh":
            define += "#define D9_FIXED 1\n"
        if suffix in ("fast_vsh", "fixed_vsh", "blend_vsh"):
            define += "#define D9_FAST_VERTEX 1\n"
        if suffix == "blend_vsh":
            define += "#define D9_BLEND 1\n"
        combined = args.output / f"interpreter_{suffix}.glsl"
        extensions = "#extension GL_ARB_bindless_texture : require\n"
        combined.write_text(version + "\n" + extensions + define + common + "\n" + rest, encoding="utf-8")
        subprocess.run([args.uam, "-s", stage, "-o", str(args.output / f"interpreter_{suffix}.dksh"),
                        str(combined)], check=True)
    if args.header:
        parts = ["#pragma once\n#include <cstdint>\nnamespace d3d9_deko::shaders {\n"]
        for suffix in ("vsh", "fsh", "depth_fsh", "fast_fsh", "fixed_fsh", "fast_vsh", "fixed_vsh", "blend_vsh"):
            data = (args.output / f"interpreter_{suffix}.dksh").read_bytes()
            parts.append(f"alignas(256) inline constexpr std::uint8_t {suffix}[] = {{\n")
            parts.extend(",".join(str(x) for x in data[i:i+32]) + ",\n" for i in range(0, len(data), 32))
            parts.append("};\n")
        parts.append("}\n")
        args.header.parent.mkdir(parents=True, exist_ok=True)
        args.header.write_text("".join(parts), encoding="utf-8")


if __name__ == "__main__":
    main()
