"""Exercise Windows packaging with synthetic PE files and mocked build tools."""

import hashlib
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest
import zipfile


SCRIPT = Path(__file__).with_name("package_windows.ps1").resolve()


def write_pe(path, machine):
    path.parent.mkdir(parents=True, exist_ok=True)
    data = bytearray(256)
    struct.pack_into("<H", data, 0, 0x5A4D)
    struct.pack_into("<I", data, 0x3C, 0x80)
    struct.pack_into("<IH", data, 0x80, 0x4550, machine)
    path.write_bytes(data)


@unittest.skipUnless(os.name == "nt" and shutil.which("pwsh"), "requires Windows PowerShell 7")
class WindowsPackageTest(unittest.TestCase):
    def package(self, root, architecture, cuda_machine=None, exe_machine=None, missing_import=False):
        machine = 0xAA64 if architecture == "arm64" else 0x8664
        for name in ("tela.exe", "h3.dll", "tela.dll", "tela_w4a4.dll"):
            write_pe(root / "install" / "bin" / name, exe_machine or machine)
        (root / "install" / "lib").mkdir()
        (root / "install" / "lib" / "tela_w4a4.lib").write_bytes(b"import library")
        for name in ("assets", "presets", "include"):
            (root / "install" / name).mkdir()
            (root / "install" / name / "fixture.txt").write_text(name)
        write_pe(root / "build" / "test_core_oom_report.exe", machine)
        for name in ("cudart64_13.dll", "cublasLt64_13.dll"):
            write_pe(root / "cuda" / name, cuda_machine or machine)
        write_pe(root / "crt" / "vcruntime140.dll", machine)
        write_pe(root / "crt" / "vcruntime140_1.dll", 0x8664)
        env = dict(os.environ, PACKAGE_FIXTURE=str(root),
                   PACKAGE_SCRIPT=str(SCRIPT), PACKAGE_ARCH=architecture,
                   PACKAGE_IMPORT="missing.dll" if missing_import else "vcruntime140.dll")
        command = r"""
function global:cmake {
    Copy-Item "$env:PACKAGE_FIXTURE\install" "$env:PACKAGE_FIXTURE\stage" -Recurse
    $global:LASTEXITCODE = 0
}
function global:dumpbin {
    "    $env:PACKAGE_IMPORT"
    "    KERNEL32.dll"
    $global:LASTEXITCODE = 0
}
$r = $env:PACKAGE_FIXTURE
& $env:PACKAGE_SCRIPT -BuildDir "$r\build" -StageDir "$r\stage" -DistDir "$r\dist" `
    -Architecture $env:PACKAGE_ARCH -CudaTag cu134 -CudaDllDir "$r\cuda" -CrtDir "$r\crt"
"""
        return subprocess.run(["pwsh", "-NoProfile", "-Command", command], env=env,
                              capture_output=True, text=True, timeout=30)

    def test_native_archives_and_checksums(self):
        for arch in ("x64", "arm64"):
            with self.subTest(architecture=arch), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                result = self.package(root, arch)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                archive_path, = (root / "dist").glob("*.zip")
                with zipfile.ZipFile(archive_path) as archive:
                    files = {name.replace("\\", "/"): name for name in archive.namelist()}
                    self.assertIn("bin/tela.exe", files)
                    self.assertIn("assets/fixture.txt", files)
                    self.assertNotIn("bin/tela_w4a4.dll", files)
                    self.assertEqual("bin/vcruntime140_1.dll" in files, arch == "x64")
                    for line in archive.read(files["SHA256SUMS.txt"]).decode("ascii").splitlines():
                        expected, relative = line.split("  ", 1)
                        self.assertEqual(hashlib.sha256(archive.read(files[relative])).hexdigest(), expected)

    def test_rejects_mixed_cuda_architecture(self):
        with tempfile.TemporaryDirectory() as tmp:
            result = self.package(Path(tmp), "arm64", cuda_machine=0x8664)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("Wrong CUDA DLL architecture", result.stderr)

    def test_rejects_arm64ec_executable(self):
        with tempfile.TemporaryDirectory() as tmp:
            result = self.package(Path(tmp), "arm64", exe_machine=0xA641)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("Wrong payload architecture", result.stderr)

    def test_rejects_unbundled_import(self):
        with tempfile.TemporaryDirectory() as tmp:
            result = self.package(Path(tmp), "arm64", missing_import=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("Unbundled dependency missing.dll", result.stderr)

    def test_refuses_stale_stage(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "stage").mkdir()
            marker = root / "stage" / "keep.txt"
            marker.write_text("untouched")
            result = self.package(root, "x64")
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("Use a fresh staging directory", result.stderr)
            self.assertEqual(marker.read_text(), "untouched")


if __name__ == "__main__":
    unittest.main()
