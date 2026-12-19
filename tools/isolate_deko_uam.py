"""Isolate the private UAM/Mesa symbols from the Switch OpenGL Mesa library."""

import argparse
from pathlib import Path
import subprocess
import tempfile


def private_symbol(name):
    if name.startswith(("_ZN3uam", "_ZNK3uam")):
        return False
    if name.startswith(("_ZNSt", "_ZNKSt", "_ZSt", "_Zdl", "_Zda", "_Znw", "_Zna",
                        "_ZTISt", "_ZTSSt", "_ZTVSt", "_ZN9__gnu_cxx", "_ZNK9__gnu_cxx",
                        "_ZTIN9__gnu_cxx", "_ZTSN9__gnu_cxx", "_ZTVN9__gnu_cxx")):
        return False
    return not name.startswith(("__", "_Unwind", "DW.ref.", "_GLOBAL_"))


def main():
    parser = argparse.ArgumentParser()
    for option in ("nm", "objcopy", "ranlib", "input", "output"):
        parser.add_argument(f"--{option}", required=True)
    args = parser.parse_args()
    listing = subprocess.check_output([args.nm, "-g", "--defined-only", "--format=posix", args.input],
                                      text=True, errors="strict")
    names = set()
    for line in listing.splitlines():
        fields = line.split()
        if len(fields) >= 2 and len(fields[1]) == 1 and fields[1].isalpha() and private_symbol(fields[0]):
            names.add(fields[0])
    if not names:
        raise ValueError("UAM archive has no private symbols")
    output = Path(args.output)
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", dir=output.parent,
                                     suffix=".symbols", delete=False) as mapping:
        for name in sorted(names):
            mapping.write(f"{name} deko_uam_private_{name}\n")
    try:
        subprocess.run([args.objcopy, f"--redefine-syms={mapping.name}", args.input, str(output)], check=True)
        subprocess.run([args.ranlib, str(output)], check=True)
    finally:
        Path(mapping.name).unlink(missing_ok=True)


if __name__ == "__main__":
    main()
