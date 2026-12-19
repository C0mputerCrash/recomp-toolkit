"""Fetch the pinned, CMake-enabled runtime UAM sources for the optional Switch JIT."""

from pathlib import Path
import subprocess

REVISION = "136f8d12c10b740be28acc9656db4eb352244e9f"
REPOSITORY = "https://github.com/centollOS/SwitchWakerHD.git"
SUBDIR = Path("runtime/third_party/uam")


def fetch_deko_uam(build_root):
    checkout = Path(build_root).resolve() / "deko-uam-source"
    if not checkout.exists():
        checkout.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(["git", "clone", "--filter=blob:none", "--no-checkout", "--depth", "1",
                        REPOSITORY, str(checkout)], check=True)
        subprocess.run(["git", "-C", str(checkout), "sparse-checkout", "set", str(SUBDIR).replace('\\', '/')],
                       check=True)
        subprocess.run(["git", "-C", str(checkout), "fetch", "--depth", "1", "origin", REVISION],
                       check=True)
        subprocess.run(["git", "-C", str(checkout), "checkout", "--detach", REVISION], check=True)
    revision = subprocess.check_output(["git", "-C", str(checkout), "rev-parse", "HEAD"],
                                       text=True).strip()
    if revision != REVISION or not (checkout / SUBDIR / "CMakeLists.txt").is_file():
        raise ValueError(f"Invalid runtime UAM checkout: {checkout}")
    return checkout / SUBDIR
