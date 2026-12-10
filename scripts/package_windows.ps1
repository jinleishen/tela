param(
    [Parameter(Mandatory)][string]$BuildDir,
    [Parameter(Mandatory)][string]$StageDir,
    [Parameter(Mandatory)][string]$DistDir,
    [Parameter(Mandatory)][ValidateSet("x64", "arm64")][string]$Architecture,
    [Parameter(Mandatory)][ValidateSet("cu128", "cu134")][string]$CudaTag,
    [Parameter(Mandatory)][string]$CudaDllDir,
    [Parameter(Mandatory)][string]$CrtDir
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest

function Get-PeMachine([string]$Path) {
    $stream = [IO.File]::OpenRead((Resolve-Path -LiteralPath $Path).Path)
    $reader = [IO.BinaryReader]::new($stream)
    try {
        if ($reader.ReadUInt16() -ne 0x5a4d) { throw "Not a PE file: $Path" }
        $stream.Position = 0x3c
        $stream.Position = $reader.ReadUInt32()
        if ($reader.ReadUInt32() -ne 0x4550) { throw "Invalid PE signature: $Path" }
        return $reader.ReadUInt16()
    } finally {
        $reader.Dispose()
    }
}

$repo = Split-Path -Parent $PSScriptRoot
$machine = if ($Architecture -eq "arm64") { 0xaa64 } else { 0x8664 }
$cudaMajor = if ($CudaTag -eq "cu134") { "13" } else { "12" }
$osLabel = if ($Architecture -eq "arm64") { "windows-arm64" } else { "windows-x86_64" }
if ($Architecture -eq "arm64" -and $CudaTag -ne "cu134") {
    throw "Windows ARM64 requires the CUDA 13.4 cross toolkit"
}
if (Test-Path -LiteralPath $StageDir) { throw "Use a fresh staging directory: $StageDir" }
Get-Command dumpbin -ErrorAction Stop | Out-Null
cmake --install $BuildDir --prefix $StageDir
if ($LASTEXITCODE -ne 0) { throw "cmake --install failed: $LASTEXITCODE" }
$stage = (Resolve-Path -LiteralPath $StageDir).Path
$bin = Join-Path $stage "bin"
Copy-Item (Join-Path $BuildDir "test_core_oom_report.exe") $bin
foreach ($dll in @("cudart64_$cudaMajor.dll", "cublasLt64_$cudaMajor.dll")) {
    $source = Join-Path $CudaDllDir $dll
    if ((Get-PeMachine $source) -ne $machine) { throw "Wrong CUDA DLL architecture: $source" }
    Copy-Item -LiteralPath $source -Destination $bin
}
$crtFiles = @(Get-ChildItem -LiteralPath $CrtDir -Filter "*.dll")
if ($crtFiles.Count -eq 0) { throw "No MSVC runtime DLLs in $CrtDir" }
foreach ($dll in $crtFiles) {
    $crtMachine = Get-PeMachine $dll.FullName
    # Some ARM64 CRT redistributables also contain this x64-only, optional DLL.
    if ($Architecture -eq "arm64" -and $dll.Name -eq "vcruntime140_1.dll" -and $crtMachine -eq 0x8664) {
        continue
    }
    if ($crtMachine -ne $machine -and -not ($Architecture -eq "arm64" -and $crtMachine -eq 0xa64e)) {
        throw "Wrong MSVC runtime architecture: $($dll.FullName)"
    }
    Copy-Item -LiteralPath $dll.FullName -Destination $bin
}
Copy-Item (Join-Path $repo "LICENSE"), (Join-Path $repo "THIRD_PARTY_NOTICES.txt") $stage
foreach ($name in @("LICENSE", "THIRD_PARTY_NOTICES.txt")) {
    if ((Get-Item (Join-Path $stage $name)).Length -eq 0) { throw "Empty compliance file: $name" }
}

$payload = @(Get-ChildItem -LiteralPath $bin -File | Where-Object { $_.Extension -in ".exe", ".dll" })
$bundled = @{}
foreach ($file in $payload) {
    if ($file.Name -ne "tela_w4a4.dll") { $bundled[$file.Name] = $true }
}
# Only Windows components and the separately installed NVIDIA driver may be external.
$systemDlls = @(
    "kernel32.dll", "kernelbase.dll", "ntdll.dll", "ucrtbase.dll", "user32.dll",
    "advapi32.dll", "shell32.dll", "ws2_32.dll", "ole32.dll", "oleaut32.dll",
    "bcrypt.dll", "crypt32.dll", "secur32.dll", "shlwapi.dll", "version.dll",
    "setupapi.dll", "dbghelp.dll", "normaliz.dll", "winhttp.dll", "iphlpapi.dll",
    "userenv.dll", "nvcuda.dll", "nvml.dll"
)
foreach ($file in $payload) {
    $actual = Get-PeMachine $file.FullName
    $isCrt = $crtFiles.Name -contains $file.Name
    if ($actual -ne $machine -and -not ($isCrt -and $Architecture -eq "arm64" -and $actual -eq 0xa64e)) {
        throw "Wrong payload architecture: $($file.FullName)"
    }
    $imports = & dumpbin /nologo /dependents $file.FullName
    if ($LASTEXITCODE -ne 0) { throw "dumpbin failed: $($file.FullName)" }
    foreach ($line in $imports) {
        if ($line -notmatch '^\s+([\w.-]+\.dll)\s*$') { continue }
        $dependency = $Matches[1]
        if ($bundled.ContainsKey($dependency) -or $dependency -in $systemDlls -or
            $dependency -match '^(api|ext)-ms-') { continue }
        throw "Unbundled dependency $dependency imported by $($file.Name)"
    }
}

New-Item -ItemType Directory -Force -Path $DistDir | Out-Null
Copy-Item (Join-Path $bin "tela_w4a4.dll") (Join-Path $DistDir "tela_w4a4-$osLabel-$CudaTag.dll")
Remove-Item -LiteralPath (Join-Path $bin "tela_w4a4.dll")
Remove-Item -LiteralPath (Join-Path $stage "lib\tela_w4a4.lib")
$hashes = Get-ChildItem -LiteralPath $stage -Recurse -File | Sort-Object FullName | ForEach-Object {
    $relative = [IO.Path]::GetRelativePath($stage, $_.FullName).Replace("\", "/")
    "$((Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant())  $relative"
}
$hashes | Set-Content -LiteralPath (Join-Path $stage "SHA256SUMS.txt") -Encoding ascii
$archive = Join-Path $DistDir "tela-$osLabel-$CudaTag.zip"
Compress-Archive -Path "$stage\*" -DestinationPath $archive -Force
Get-FileHash -LiteralPath $archive -Algorithm SHA256
