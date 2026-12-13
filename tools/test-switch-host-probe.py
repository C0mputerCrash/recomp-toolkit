from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from build_switch_host_probe import SOURCES, host_commands
from build_switch_probe import ROOT, gl_commands


class SwitchHostProbeBuildTests(unittest.TestCase):
    def test_isolated_target_uses_existing_cmake_command(self):
        with tempfile.TemporaryDirectory(prefix="sdk with spaces ") as tmp:
            sdk = Path(tmp)
            work = sdk / "host output"
            for name in ("cmake/Switch.cmake", "portlibs/switch/lib/libSDL2.a"):
                path = sdk / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.touch()
            ordinary = gl_commands(sdk, work, "cmake", 2)
            combined = host_commands(sdk, work, "cmake", 2)
            self.assertEqual(combined[0], ordinary[0])
            self.assertEqual(combined[1][:-1], ordinary[1][:-1])
            self.assertEqual(combined[1][-1], "switch_host_probe_nro")
            self.assertEqual(ordinary[1][-1], "switch_gl_probe_nro")
            self.assertTrue(all((ROOT / path).is_file() for path in SOURCES))
            (sdk / "portlibs/switch/lib/libSDL2.a").unlink()
            with self.assertRaisesRegex(ValueError, "switch-sdl2"):
                host_commands(sdk, work, "cmake", 2)

    def test_unexpected_target_rejected(self):
        with patch("build_switch_host_probe.gl_commands", return_value=[
            ["cmake", "-S", "source"], ["cmake", "--target", "other"]
        ]):
            with self.assertRaisesRegex(ValueError, "unexpected graphics probe target"):
                host_commands(Path("."), Path("."), "cmake", 1)


if __name__ == "__main__":
    unittest.main()
