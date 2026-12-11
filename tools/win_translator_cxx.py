#!/usr/bin/env python3
"""Windows C++ compiler wrapper for translator Cargo builds (libsla-sys).

libsla-sys 0.1.5 omits _WINDOWS (breaking Ghidra's filemanage.cc on MSVC) and
uses #pragma once without include guards in bridge.hh / error_handling.hh,
which fails when cxx-build copies headers into OUT_DIR without Windows symlinks.
Redirecting those build-tree copies back to the source files lets #pragma once
deduplicate them cleanly under cl.exe and clang-cl without modifying crates.
"""
import os
from pathlib import Path
import shutil
import subprocess
import sys


def redirect_cxxbridge_copies(args):
    cwd = Path(os.getcwd()).resolve()
    patched_source = None
    for i, arg in enumerate(args):
        inc = None
        if arg in ("-I", "/I") and i + 1 < len(args):
            inc = Path(args[i + 1])
        elif arg.startswith(("-I", "/I")) and len(arg) > 2:
            inc = Path(arg[2:])
        if inc is None or inc.name != "crate" or inc.parent.name != "cxxbridge" or not inc.is_dir():
            continue
        for crate_dir in inc.iterdir():
            if not crate_dir.is_dir():
                continue
            for target in crate_dir.rglob("*"):
                if not target.is_file() or target.is_symlink():
                    continue
                if target.suffix.lower() not in (".h", ".hh", ".hpp"):
                    continue
                origin = cwd / target.relative_to(crate_dir)
                if not origin.is_file():
                    continue
                if crate_dir.name == "sleigh-compiler" and target.name == "bridge.hh":
                    text = origin.read_text(encoding="utf-8")
                    fixed = text.replace(
                        "extern std::vector<std::string> *slgh_errors;",
                        "extern std::unique_ptr<std::vector<std::string>> slgh_errors;",
                    ).replace(
                        "extern std::vector<std::string> *slgh_warnings;",
                        "extern std::unique_ptr<std::vector<std::string>> slgh_warnings;",
                    )
                    if target.read_text(encoding="utf-8", errors="replace") != fixed:
                        target.write_text(fixed, encoding="utf-8")
                    cc_origin = origin.with_suffix(".cc")
                    cc_copy = target.with_suffix(".cc")
                    if cc_origin.is_file():
                        cc_text = cc_origin.read_text(encoding="utf-8")
                        if not cc_copy.is_file() or cc_copy.read_text(encoding="utf-8", errors="replace") != cc_text:
                            cc_copy.write_text(cc_text, encoding="utf-8")
                        patched_source = (cc_origin, cc_copy)
                    continue
                redirect = '#include "%s"\n' % origin.resolve().as_posix()
                if target.read_text(encoding="utf-8", errors="replace") != redirect:
                    target.write_text(redirect, encoding="utf-8")
    if patched_source is not None:
        cc_origin, cc_copy = patched_source
        new_args = []
        for arg in args:
            p = Path(arg)
            if p.suffix.lower() == ".cc" and (cwd / p).resolve() == cc_origin.resolve():
                new_args.append(str(cc_copy))
            else:
                new_args.append(arg)
        return new_args
    return args


def main():
    args = sys.argv[1:]
    compiler = os.environ.get("RECOMP_REAL_CXX") or shutil.which("cl.exe") or shutil.which("clang-cl")
    if not compiler:
        sys.exit("win_translator_cxx: neither cl.exe nor clang-cl found on PATH")
    args = redirect_cxxbridge_copies(args)
    extra = ["/D_WINDOWS", "/EHsc"]
    if "clang-cl" in Path(compiler).name.lower():
        extra.append("-Wno-c++11-narrowing")
    sys.exit(subprocess.call([compiler, *extra, *args]))


if __name__ == "__main__":
    main()
