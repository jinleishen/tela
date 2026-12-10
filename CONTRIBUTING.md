# Contributing to Tela

Thank you for your interest in contributing to **Tela**!

## Read First (Humans & AI Agents)

Before writing or reviewing a single line of code, **both human contributors and AI coding agents** must read:
1. **[docs/CODING_STYLE.md](docs/CODING_STYLE.md)** — the single source of truth for C++20/CUDA architecture, structural Code Judo (`< 1,000`-line soft ceiling, zero scattered `if`s, explicit typed boundaries, canonical helper reuse, atomic plan-then-commit updates), zero-stutter naming, RAII, comments, and Windows invariants.
2. **[docs/PERF_ENGINEERING.md](docs/PERF_ENGINEERING.md)** — required for any kernel, memory, or performance change (`[tela:perf]` telemetry, `perf_lint.py`, Nsight Systems profiling).
3. **[AGENTS.md](AGENTS.md)** — repository agent rules, House personas, and canonical benchmark assets.

## Contributor License Agreement (CLA)

Because Tela is dual-licensed under the **Business Source License 1.1** ([LICENSE](LICENSE)) and paid Commercial Licenses, all external contributors must sign the [Sfumato AI (ScrapeGraphAI Inc.) Contributor License Agreement](CLA.md) before their pull request can be merged.

When you open a pull request, the CLA Assistant bot will comment automatically. To sign, simply reply on the PR with:

```text
I have read the CLA Document and I hereby sign the CLA
```

You only need to sign once; the CLA covers present and future contributions across `sfumato-ai` repositories, and signing on one PR automatically rechecks any other open PRs you have in this repository.

## Building from Source & Pre-PR Gates

Run all applicable repo-local gates before opening a PR:

```bash
# 1. Static coding-style and performance linters (must exit 0 with 0 issues)
python3 scripts/style_scan.py . --include-tests --strict
python3 scripts/perf_lint.py --strict

# 2. Configure, build Release, and run CPU unit + concurrency tests
cmake -S native -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DH3_TESTS=ON
cmake --build build --parallel
ctest --test-dir build -L cpu --output-on-failure

# 3. GPU test tiers & memory check (for CUDA / precision / pipeline changes)
ctest --test-dir build -L l0 --output-on-failure
compute-sanitizer --tool memcheck --leak-check full ./build/test_nn_primitives

# 4. Register-spill gate (mandatory for any .cu / .cuh kernel change)
python3 scripts/check_spills.py build --strict-hot

# 5. Optional: CodecOPSD codec gazer (patched LGPL-2.1+ FFmpeg 5.1 for --ref-tokens codec)
scripts/build_codec_gazer.sh "$HOME/.cache/tela/codec_gazer"
cmake -S native -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DH3_CODEC_GAZER_ROOT="$HOME/.cache/tela/codec_gazer"
H3_REQUIRE_CODEC_GAZER=1 ctest --test-dir build -L cpu --output-on-failure
```

- **`BIG_CHIEF_UNSLOP` audit:** Run [BIG_CHIEF_UNSLOP](docs/HOUSE/BIG_CHIEF_UNSLOP.md) against [docs/CODING_STYLE.md](docs/CODING_STYLE.md) on big, architectural, multi-file, or external PRs (small `< 250`-line PRs are covered by automated CI above).
- **Architectural specs and multi-file PRs:** Review with the House Code Auditors: [Simplicity](docs/HOUSE/AUDITOR_CODE_SIMPLICITY.md), [Maintainability](docs/HOUSE/AUDITOR_CODE_MAINTAINABILITY.md), [Extensibility](docs/HOUSE/AUDITOR_CODE_EXTENSIBILITY.md), and [Test Rigor](docs/HOUSE/AUDITOR_TEST_RIGOR.md).

### Windows ARM64 cross-build

Use an x64 Windows build host with Visual Studio 2022 or newer, the Desktop C++ workload, Windows SDK, CMake 4.3.1, Ninja, and the **MSVC ARM64/ARM64EC build tools** component (`Microsoft.VisualStudio.Component.VC.Tools.ARM64`). The output below is native ARM64, not ARM64EC. CUDA 12.8 is not a Windows ARM64 build target. Older CMake toolkit discovery (including the hosted runner's 3.31) can select x64 CUDA libraries when both architectures are installed.

Install CUDA 13.4 native development components **and** its cross components. For example, from PowerShell (the installer requires elevation):

```powershell
$url = "https://developer.download.nvidia.com/compute/cuda/13.4.3/network_installers/cuda_13.4.3_windows_x86_64_network.exe"
$installer = Join-Path $env:TEMP "cuda_13.4.3_windows_x86_64_network.exe"
Invoke-WebRequest $url -OutFile $installer
$components = "-s nvcc_13.4 crt_13.4 nvvm_13.4 cudart_13.4 cublas_13.4 cublas_dev_13.4 nvml_dev_13.4 nvcc_cross_13.4 cudart_cross_13.4 cublas_cross_13.4 nvml_dev_cross_13.4"
$p = Start-Process $installer -ArgumentList $components -Verb RunAs -Wait -PassThru
if ($p.ExitCode -ne 0) { throw "CUDA installation failed: $($p.ExitCode)" }
```

Open the Visual Studio **x64_arm64 Cross Tools Command Prompt**, then start `pwsh` from that prompt to retain its environment. In the repository root, run:

```powershell
$ErrorActionPreference = "Stop"
python -m pip install cmake==4.3.1
if ($LASTEXITCODE -ne 0) { throw "CMake installation failed" }
cmake --version
if ($LASTEXITCODE -ne 0) { throw "CMake is unavailable" }
$env:CUDA_PATH = "C:\Program Files\NVIDIA GPU Computing Toolkit\CUDA\v13.4"
$env:CUDACXX = "$env:CUDA_PATH\bin\nvcc.exe"
$env:PATH = "$env:CUDA_PATH\bin;$env:PATH"
foreach ($file in @("$env:CUDA_PATH\lib\arm64\cublasLt.lib", "$env:CUDA_PATH\bin\arm64\cublasLt64_13.dll")) {
    if (-not (Test-Path $file)) { throw "Missing CUDA ARM64 cross component: $file" }
}
cmake -S native -B build-arm64 -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_SYSTEM_NAME=Windows -DCMAKE_SYSTEM_PROCESSOR=ARM64 -DCMAKE_CUDA_ARCHITECTURES=121 -DH3_TESTS=ON -DCMAKE_CXX_COMPILER=cl
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed" }
foreach ($library in @("cudart", "cublasLt", "nvml")) {
    $entry = @(Select-String -Path build-arm64\CMakeCache.txt -Pattern "^CUDA_${library}_LIBRARY:FILEPATH=")
    if ($entry.Count -ne 1 -or $entry[0].Line -notmatch '[/\\]lib[/\\]arm64[/\\]') {
        throw "CUDA $library did not resolve to lib/arm64"
    }
}
cmake --build build-arm64 --target h3-cli h3 tela_w4a4 test_core_oom_report --parallel 4
if ($LASTEXITCODE -ne 0) { throw "Build failed" }
dumpbin /headers build-arm64\tela.exe
if ($LASTEXITCODE -ne 0) { throw "PE inspection failed" }
$crt = Get-ChildItem "$env:VCToolsRedistDir\arm64\Microsoft.VC*.CRT" -Directory | Select-Object -First 1
if (-not $crt) { throw "MSVC ARM64 redistributable directory not found" }
.\scripts\package_windows.ps1 -BuildDir build-arm64 -StageDir stage-arm64 -DistDir dist-arm64 -Architecture arm64 -CudaTag cu134 -CudaDllDir "$env:CUDA_PATH\bin\arm64" -CrtDir $crt.FullName
```

Use a fresh staging directory. The packaging script checks PE machine types and imported DLL closure, bundles matching CUDA and MSVC runtimes, retains assets/presets/headers/notices, and writes per-file SHA256 checksums. It excludes the optional x64 `vcruntime140_1.dll` shipped in some ARM64 redistributable directories and fails if any payload actually imports an unbundled DLL. Outputs are `dist-arm64\tela-windows-arm64-cu134.zip` and the separate `tela_w4a4-windows-arm64-cu134.dll` (standalone DLL consumers must provide the matching runtimes).

On a **Windows ARM64** machine, extract the complete ZIP and run the following from the extracted directory. The synthetic monitoring regression does not require a GPU or model. Do not execute ARM64 binaries on the x64 build host.

```powershell
.\bin\tela.exe --help
if ($LASTEXITCODE -ne 0) { throw "Native CLI startup failed" }
.\bin\test_core_oom_report.exe
if ($LASTEXITCODE -ne 0) { throw "Monitoring regression failed" }
Get-Content .\SHA256SUMS.txt | ForEach-Object {
    $hash, $relative = $_ -split "  ", 2
    if ((Get-FileHash -LiteralPath $relative -Algorithm SHA256).Hash -ne $hash) { throw "Checksum mismatch: $relative" }
}
```

The release workflow cross-builds on `windows-2022` and runs package startup plus the monitoring regression on `windows-11-arm` without CUDA on `PATH`. Cross-built tests are not run on the x64 host; the existing x64/Linux CPU suites remain unchanged. Pull requests changing the workflow or packager run build/package checks without publishing a release. ARM64 release publication also waits for its native smoke test.

This package targets CUDA `sm_121`; a cross-build and CPU smoke test do not establish rendering compatibility for every ARM64 GPU/OS combination. Runtime rendering still requires a compatible NVIDIA driver and FFmpeg/ffprobe. Download the ARM64 archive explicitly: the installer scripts currently select x86_64 release assets.

## Required PR Shape

Every pull request must include three sections:

1. **Summary & linked issue:** State what changed, why, and link the tracking issue (`Fixes #...` or `Refs #...`).
2. **Reproducible CLI command & parameters:** Paste the exact `tela render` or `tela serve` command, including `--checkpoint`, `--quant`, `--lora`, `--size`, `--frames`, `--seed`, and GPU model.
3. **Apples-to-apples proof:** Compare Before vs After using identical seed, size, frames, quant mode, and GPU.
   - **Visual or feature PRs:** Attach Before vs After renders (image, GIF, or MP4) and a timing table with `Total`, `DiT`, `Encode`, and `Decode`.
   - **Kernel or precision PRs:** Include an L0 GPU numerical parity table (`rel_l2`, max abs error, cosine similarity, or PSNR) alongside wall-time and VRAM numbers.

Example PR body:

````markdown
## Summary
Fixes #123. Fuse final FC1 Kronecker update into SwiGLU to remove one intermediate buffer pass.

## Reproducible CLI & Parameters
GPU: RTX 4090 (24 GB)

```bash
tela render \
  --checkpoint minimax-h3-ref2va-int4.safetensors --quant dit=w4a8 --quant vae-video-dec=int8 \
  --lora adapter_lokr.safetensors:1.0:branch \
  --ref sheet.png:0.92mp --ref guide.mp4 --size 736x1024 --frames 73 --seed 1489 \
  --prompt @prompt.txt -o out.mp4
```

## Before vs After Proof
| Metric | Before (`main`) | After (PR) | Delta |
|---|---:|---:|---:|
| Total | 24.8 s | 22.1 s | -10.9% |
| DiT | 19.4 s | 16.7 s | -13.9% |
| Encode | 2.1 s | 2.1 s | 0.0% |
| Decode | 3.3 s | 3.3 s | 0.0% |

(Attach Before vs After MP4/GIF renders here, or an L0 GPU parity table for kernel PRs.)
````

## Third-Party Dependencies

Do not statically link GPL/LGPL code or vendor non-commercial code. Any new third-party dependency must be permissively licensed (MIT, BSD, or Apache-2.0) and documented in [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt).
