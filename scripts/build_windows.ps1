#!/usr/bin/env pwsh
# Build the Windows x86_64 Purrallax core DLL + D3D11/WorkerW GUI host,
# then package a portable zip and (optionally) an Inno Setup installer.
#
# Prerequisites on Windows:
#   - Blood 0.0.27 (https://github.com/anomalyco/blood/releases)
#   - LLVM/Clang 16+ (Blood invokes clang.exe to lower Blood IR)
#   - Visual Studio Build Tools with MSVC x64 + Windows SDK
#   - Inno Setup 6 (only for the .exe installer)
#
# Quick install via winget:
#   winget install --id Gyan.LLVM --source winget
#   winget install --id Microsoft.VisualStudio.2022.BuildTools --source winget --override "--wait --passive --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"
#   winget install --id JRsoftware.InnoSetup --source winget

param(
    [string]$Version = "0.2.0",
    [switch]$NoInstaller,
    [switch]$NoZip
)

$ErrorActionPreference = "Stop"
$root = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
Set-Location $root

$outDir = Join-Path $root "dist\windows-x86_64"
New-Item -ItemType Directory -Force -Path $outDir | Out-Null
$dll = Join-Path $outDir "purrallax_core.dll"
$lib = Join-Path $outDir "purrallax_core.lib"
$hdr = Join-Path $outDir "purrallax_core.h"
$exe = Join-Path $outDir "purrallax-win.exe"
$studioExe = Join-Path $outDir "purrallax-studio.exe"

function Assert-Command([string]$name, [string]$hint) {
    $cmd = Get-Command $name -ErrorAction SilentlyContinue
    if (-not $cmd) { throw "Missing '$name'. $hint" }
    return $cmd.Source
}

function Find-Vcvars64 {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $vsDir = & $vswhere -latest -products * `
            -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
            -property installationPath 2>$null | Select-Object -First 1
        if ($vsDir) {
            $vcvars = Join-Path $vsDir "VC\Auxiliary\Build\vcvars64.bat"
            if (Test-Path $vcvars) { return $vcvars }
        }
    }
    foreach ($base in @(${env:ProgramFiles(x86)}, $env:ProgramFiles)) {
        if (-not $base) { continue }
        $found = Get-ChildItem -Path (Join-Path $base "Microsoft Visual Studio") `
            -Filter vcvars64.bat -Recurse -ErrorAction SilentlyContinue |
            Sort-Object FullName -Descending | Select-Object -First 1
        if ($found) { return $found.FullName }
    }
    return $null
}

$blood = Assert-Command "blood" "Install Blood 0.0.27 and add its directory to PATH."
$clang = Get-Command "clang.exe" -ErrorAction SilentlyContinue
if (-not $clang) {
    # Blood looks for clang.exe on PATH; GitHub runners may have LLVM under Program Files.
    foreach ($candidate in @("C:\Program Files\LLVM\bin\clang.exe",
                             "${env:ProgramFiles}\LLVM\bin\clang.exe")) {
        if ($candidate -and (Test-Path $candidate)) {
            $env:Path = (Split-Path $candidate) + ";$env:Path"
            $clang = Get-Command "clang.exe" -ErrorAction SilentlyContinue
            break
        }
    }
}
if (-not $clang) {
    throw "Missing clang.exe. Blood 0.0.27 requires LLVM/Clang 16+ on PATH (winget install Gyan.LLVM)."
}
Write-Host "Using Blood: $blood"
Write-Host "Using Clang: $($clang.Source)"

# 1) Core library + generated C ABI header.
& $blood build purrallax_core_abi --release --target windows-x64 --emit cdylib `
    --emit-header $hdr -o $dll
if ($LASTEXITCODE -ne 0) { throw "blood build failed with exit code $LASTEXITCODE" }
if (-not (Test-Path $lib)) {
    throw "Blood did not emit $lib (import library required to link the Windows host)."
}

# 2) Precompile HLSL shaders (eliminates d3dcompiler_47.dll at runtime).
$fxcCmd = "fxc /nologo /O3 /T vs_4_0 /E main /Vn g_vs_bc /Fh windows\vs_bc.h windows\shaders\fullscreen.vs.hlsl && " +
          "fxc /nologo /O3 /T ps_4_0 /E main /Vn g_ps_rgb_bc /Fh windows\ps_rgb_bc.h windows\shaders\rgb.ps.hlsl && " +
          "fxc /nologo /O3 /T ps_4_0 /E main /Vn g_ps_nv12_bc /Fh windows\ps_nv12_bc.h windows\shaders\nv12.ps.hlsl"

# 3) Headless Win32/D3D11/MF host (no D2D, no DirectWrite, no HTTP, no d3dcompiler).
$vcvars = Find-Vcvars64
$hostArgs = "/nologo /O2 /W3 /utf-8 `"windows\purrallax_win.c`" /I`"$outDir`" `"$lib`" " +
            "d3d11.lib dxgi.lib dxguid.lib mfplat.lib mfreadwrite.lib mfuuid.lib " +
            "ole32.lib shell32.lib shlwapi.lib comdlg32.lib user32.lib dwmapi.lib " +
            "wtsapi32.lib gdi32.lib advapi32.lib windowscodecs.lib " +
            "/Fe:`"$exe`" /link /SUBSYSTEM:WINDOWS"

# 4) Standalone Direct2D/DirectWrite Studio UI (exits to 0 MB when closed).
$studioArgs = "/nologo /O2 /W3 /EHsc /utf-8 `"windows\studio_main.cpp`" `"windows\studio_d2d.cpp`" `"windows\studio_preview.cpp`" " +
              "d2d1.lib dwrite.lib windowscodecs.lib urlmon.lib mfplat.lib mfreadwrite.lib mfuuid.lib " +
              "ole32.lib shell32.lib shlwapi.lib comdlg32.lib user32.lib dwmapi.lib gdi32.lib advapi32.lib " +
              "/Fe:`"$studioExe`" /link /SUBSYSTEM:WINDOWS"

if ($vcvars) {
    Write-Host "Using MSVC: $vcvars"
    cmd /c "`"$vcvars`" && $fxcCmd && cl $hostArgs && cl $studioArgs"
} else {
    Write-Host "Using MSVC already initialized in this shell."
    cmd /c "$fxcCmd && cl $hostArgs && cl $studioArgs"
}
if ($LASTEXITCODE -ne 0) { throw "Build failed with exit code $LASTEXITCODE" }
Remove-Item "purrallax_win.obj", "studio_main.obj", "studio_d2d.obj", "studio_preview.obj" -ErrorAction SilentlyContinue
if (-not (Test-Path $exe)) { throw "Host executable $exe was not produced." }
if (-not (Test-Path $studioExe)) { throw "Studio executable $studioExe was not produced." }

# 5) Stage support files.
Copy-Item "windows\purrallax_win.c", "windows\ipc_proto.h", "windows\studio_d2d.h", "windows\studio_d2d.cpp", "windows\studio_preview.h", "windows\studio_preview.cpp", "windows\studio_main.cpp", "LICENSE", "README.md" -Destination $outDir -Force
Copy-Item "assets\icon.ico" -Destination $outDir -Force

if (-not $NoZip) {
    $zip = Join-Path $root "dist\purrallax-$Version-windows-x86_64.zip"
    Compress-Archive -Path (Join-Path $outDir "*") -DestinationPath $zip -Force
    Write-Host "Created $zip"
}

if (-not $NoInstaller) {
    $isccCandidates = @(
        "C:\Program Files (x86)\Inno Setup 6\ISCC.exe",
        (Join-Path $env:LOCALAPPDATA "Programs\Inno Setup 6\ISCC.exe")
    )
    $iscc = $isccCandidates | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
    if (-not $iscc) {
        $cmd = Get-Command "ISCC.exe" -ErrorAction SilentlyContinue
        if ($cmd) { $iscc = $cmd.Source }
    }
    if (Test-Path $iscc) {
        & $iscc "/DAppVersion=$Version" (Join-Path $root "packaging\windows\purrallax.iss")
        if ($LASTEXITCODE -ne 0) { throw "Inno Setup failed with exit code $LASTEXITCODE" }
        Write-Host "Created dist\purrallax-$Version-windows-setup.exe"
    } else {
        Write-Warning "Inno Setup 6 not found; skipping setup.exe (winget install JRsoftware.InnoSetup)."
    }
}

Write-Host "Windows build complete: $exe"
