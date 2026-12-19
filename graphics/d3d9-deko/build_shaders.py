"""Compile the D3D9 interpreter with the devkitPro UAM host compiler."""

import argparse
from pathlib import Path
import subprocess


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--uam", required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--header", type=Path)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    sources = Path(__file__).parent / "shaders"
    common = (sources / "interpreter_common.glsl").read_text(encoding="utf-8")
    for stage, suffix, source_suffix, depth in (("vert", "vsh", "vsh", False),
                                                ("frag", "fsh", "fsh", False),
                                                ("frag", "depth_fsh", "fsh", True),
                                                ("frag", "fast_fsh", "fsh", False)):
        source = (sources / f"interpreter_{source_suffix}.glsl").read_text(encoding="utf-8")
        version, rest = source.split("\n", 1)
        define = "#define D9_PIXEL 1\n" if stage == "frag" else ""
        if depth:
            define += "#define D9_DEPTH 1\n"
        if suffix == "fast_fsh":
            define += "#define D9_FAST 1\n"
        combined = args.output / f"interpreter_{suffix}.glsl"
        extensions = "#extension GL_ARB_bindless_texture : require\n"
        combined.write_text(version + "\n" + extensions + define + common + "\n" + rest, encoding="utf-8")
        subprocess.run([args.uam, "-s", stage, "-o", str(args.output / f"interpreter_{suffix}.dksh"),
                        str(combined)], check=True)
    if args.header:
        parts = ["#pragma once\n#include <cstdint>\nnamespace d3d9_deko::shaders {\n"]
        for suffix in ("vsh", "fsh", "depth_fsh", "fast_fsh"):
            data = (args.output / f"interpreter_{suffix}.dksh").read_bytes()
            parts.append(f"alignas(256) inline constexpr std::uint8_t {suffix}[] = {{\n")
            parts.extend(",".join(str(x) for x in data[i:i+32]) + ",\n" for i in range(0, len(data), 32))
            parts.append("};\n")
        parts.append("}\n")
        args.header.parent.mkdir(parents=True, exist_ok=True)
        args.header.write_text("".join(parts), encoding="utf-8")


if __name__ == "__main__":
    main()
