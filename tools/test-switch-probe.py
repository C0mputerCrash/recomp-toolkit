import os
from pathlib import Path
import tempfile
import unittest

from build_switch_probe import commands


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
            self.assertIn("-lnx", compile_step)
            self.assertTrue(any(arg.endswith("platform/switch_arena.c") or
                                arg.endswith("platform\\switch_arena.c") for arg in compile_step))
            self.assertEqual(pack[1], str(work / "recomp-switch-probe.elf"))
            self.assertEqual(pack[2], str(work / "recomp-switch-probe.nro"))
            self.assertEqual(pack[3], f"--nacp={nacp[-1]}")
            (sdk / "libnx/lib/libnx.a").unlink()
            with self.assertRaisesRegex(ValueError, "missing libnx file"):
                commands(sdk, devkit, work)


if __name__ == "__main__":
    unittest.main()
