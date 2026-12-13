import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from build_switch_probe import commands, gl_commands, probe_heap_mib
from build_switch_abi_probe import abi_layout, abi_locations, compile_commands


class SwitchProbeBuildTests(unittest.TestCase):
    def test_isolated_native_toolchain_command_paths(self):
        with tempfile.TemporaryDirectory(prefix="sdk with spaces ") as tmp:
            sdk = Path(tmp)
            devkit = sdk / "devkitA64"
            suffix = ".exe" if os.name == "nt" else ""
            for path in (devkit / "bin" / ("aarch64-none-elf-gcc" + suffix),
                         sdk / "tools/bin" / ("elf2nro" + suffix),
                         sdk / "tools/bin" / ("nacptool" + suffix),
                         sdk / "libnx/switch.specs", sdk / "libnx/include/switch.h",
                         sdk / "libnx/lib/libnx.a"):
                path.parent.mkdir(parents=True, exist_ok=True)
                path.touch()
            work = sdk / "isolated output"
            compile_step, nacp, pack = commands(sdk, devkit, work)
            self.assertEqual(compile_step[0], str(devkit / "bin" / ("aarch64-none-elf-gcc" + suffix)))
            self.assertIn(f"-specs={sdk / 'libnx/switch.specs'}", compile_step)
            self.assertIn("-D__SWITCH__", compile_step)
            self.assertIn("-DRECOMP_PROBE_HEAP_MIB=0", compile_step)
            limited, _, _ = commands(sdk, devkit, work, probe_heap_mib("128"))
            self.assertIn("-DRECOMP_PROBE_HEAP_MIB=128", limited)
            self.assertEqual(probe_heap_mib("0"), 0)
            for invalid in ("", "32", "129", "-1", "2048"):
                with self.assertRaisesRegex(ValueError, "must be 0 or 128"):
                    probe_heap_mib(invalid)
            self.assertIn("-lnx", compile_step)
            self.assertTrue(any(Path(arg).name == "switch_arena.c" for arg in compile_step))
            self.assertEqual(pack[1], str(work / "recomp-switch-probe.elf"))
            self.assertEqual(pack[2], str(work / "recomp-switch-probe.nro"))
            self.assertEqual(pack[3], f"--nacp={nacp[-1]}")
            (sdk / "libnx/lib/libnx.a").unlink()
            with self.assertRaisesRegex(ValueError, "missing libnx file"):
                commands(sdk, devkit, work)


    def test_selected_flat_abi_layout(self):
        default = abi_layout("256")
        selected = abi_layout("1280")
        self.assertEqual(default, (0x10000000, 0x01000000, 0x0e000000))
        self.assertEqual(selected, (0x50000000, 0x11000000, 0x50000000))
        self.assertEqual(abi_locations(default), [0x01001000])
        self.assertEqual(abi_locations(selected), [0x11001000, 0x4ffff000, 0x4fffeffe])
        self.assertEqual(selected[2] - selected[1], 1008 * 1024 * 1024)
        for invalid in ("", "0", "1536", "2048", "-1"):
            with self.assertRaisesRegex(ValueError, "must be 256 or 1280"):
                abi_layout(invalid)

        with tempfile.TemporaryDirectory(prefix="sdk with spaces ") as tmp:
            sdk = Path(tmp)
            devkit = sdk / "devkitA64"
            suffix = ".exe" if os.name == "nt" else ""
            for path in (devkit / "bin" / ("aarch64-none-elf-gcc" + suffix),
                         devkit / "bin" / ("aarch64-none-elf-g++" + suffix),
                         sdk / "tools/bin" / ("elf2nro" + suffix),
                         sdk / "tools/bin" / ("nacptool" + suffix),
                         sdk / "libnx/switch.specs", sdk / "libnx/include/switch.h",
                         sdk / "libnx/lib/libnx.a"):
                path.parent.mkdir(parents=True, exist_ok=True)
                path.touch()
            work = sdk / "isolated output"
            for layout in (default, selected):
                steps, _ = compile_commands(sdk, devkit, work, work / "gen",
                                            [work / "gen/chunk_0.c"], 2, layout)
                compile_steps = [step for step in steps if "-c" in step]
                self.assertTrue(any(Path(step[step.index("-c") + 1]).name == "os_switch.cpp"
                                    for step in compile_steps))
                for step in compile_steps:
                    for name, value in zip(("GUEST_SIZE", "GUEST_HEAP_BASE", "GUEST_HEAP_END"),
                                           layout):
                        self.assertIn(f"-D{name}=0x{value:08x}u", step)
                    self.assertIn("-DRECOMP_ARENA_ADDRESS=0", step)

    def test_graphics_uses_separate_cmake_toolchain(self):
        with tempfile.TemporaryDirectory(prefix="sdk with spaces ") as tmp:
            sdk = Path(tmp)
            work = sdk / "graphics output"
            with self.assertRaisesRegex(ValueError, "missing devkitPro toolchain"):
                gl_commands(sdk, work, "cmake", 2)
            toolchain = sdk / "cmake/Switch.cmake"
            toolchain.parent.mkdir()
            toolchain.touch()
            with self.assertRaisesRegex(ValueError, "switch-sdl2"):
                gl_commands(sdk, work, "cmake", 2)
            lib = sdk / "portlibs/switch/lib/libSDL2.a"
            lib.parent.mkdir(parents=True)
            lib.touch()
            configure, build = gl_commands(sdk, work, "cmake", 2)
            self.assertIn(f"-DCMAKE_TOOLCHAIN_FILE={toolchain.as_posix()}", configure)
            self.assertIn(work.as_posix(), configure)
            self.assertEqual(build, ["cmake", "--build", work.as_posix(), "--parallel", "2",
                                     "--target", "switch_gl_probe_nro"])

    @unittest.skipUnless(os.name == "nt", "MSYS2 path translation is Windows-only")
    def test_msys_cmake_uses_posix_paths(self):
        with tempfile.TemporaryDirectory(prefix="msys sdk with spaces ") as tmp:
            root = Path(tmp)
            cmake_bin = root / "msys2/usr/bin"
            cmake_bin.mkdir(parents=True)
            cmake = cmake_bin / "cmake.exe"
            cmake.touch()
            (cmake_bin / "cygpath.exe").touch()
            sdk = root / "devkitPro"
            toolchain = sdk / "cmake/Switch.cmake"
            toolchain.parent.mkdir(parents=True)
            toolchain.touch()
            sdl = sdk / "portlibs/switch/lib/libSDL2.a"
            sdl.parent.mkdir(parents=True)
            sdl.touch()
            work = root / "build output"
            converted = ["/repo/platform/switch_gl_probe", "/repo/build output",
                         "/opt/devkitpro/cmake/Switch.cmake", "/opt/devkitpro"]
            with patch("build_switch_probe.subprocess.check_output",
                       side_effect=[value + "\n" for value in converted]) as cygpath:
                configure, build = gl_commands(sdk, work, str(cmake), 2)

            self.assertEqual(cygpath.call_count, 4)
            self.assertEqual(configure[0], "cmake")
            self.assertEqual(configure[2], converted[0])
            self.assertEqual(configure[4], converted[1])
            self.assertIn(f"-DCMAKE_TOOLCHAIN_FILE={converted[2]}", configure)
            self.assertIn(f"-DDEVKITPRO={converted[3]}", configure)
            self.assertEqual(build, ["cmake", "--build", converted[1], "--parallel", "2",
                                     "--target", "switch_gl_probe_nro"])


if __name__ == "__main__":
    unittest.main()
