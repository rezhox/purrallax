#!/usr/bin/env pwsh
# Build the Windows x86_64 Purrallax C11 core DLL + D3D11/WorkerW GUI host,
# then package a portable zip and (optionally) an Inno Setup installer.
# Zero external compiler dependencies beyond MSVC + Windows SDK (+ Inno Setup 6).

param(
    [string]$Version = "0.4.0",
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

# 1) Copy C11 core header
Copy-Item "core\c\purrallax_core.h" -Destination $hdr -Force

# 2) Build C11 core DLL + import lib using MSVC (zero Blood / LLVM needed!)
$coreCmd = "cl /nologo /O2 /LD /std:c11 /W3 /utf-8 /DPURR_CORE_BUILD_DLL `"core\c\purrallax_core.c`" /Fe:`"$dll`" /link /IMPLIB:`"$lib`" /DEF:`"core\c\purrallax_core.def`""

# 3) Precompile HLSL shaders (eliminates d3dcompiler_47.dll at runtime).
$fxcCmd = "fxc /nologo /O3 /T vs_4_0 /E main /Vn g_vs_bc /Fh windows\vs_bc.h windows\shaders\fullscreen.vs.hlsl && " +
          "fxc /nologo /O3 /T ps_4_0 /E main /Vn g_ps_rgb_bc /Fh windows\ps_rgb_bc.h windows\shaders\rgb.ps.hlsl && " +
          "fxc /nologo /O3 /T ps_4_0 /E main /Vn g_ps_nv12_bc /Fh windows\ps_nv12_bc.h windows\shaders\nv12.ps.hlsl"

# 4) Headless Win32/D3D11/MF host
$vcvars = Find-Vcvars64
$hostArgs = "/nologo /O2 /W3 /utf-8 `"windows\purrallax_win.c`" /I`"$outDir`" `"$lib`" " +
            "d3d11.lib dxgi.lib dxguid.lib mfplat.lib mfreadwrite.lib mfuuid.lib " +
            "ole32.lib shell32.lib shlwapi.lib comdlg32.lib user32.lib dwmapi.lib " +
            "wtsapi32.lib gdi32.lib advapi32.lib windowscodecs.lib " +
            "/Fe:`"$exe`" /link /SUBSYSTEM:WINDOWS"

# 5) Standalone Direct2D/DirectWrite Studio UI (exits to 0 MB when closed).
$studioArgs = "/nologo /O2 /W3 /EHsc /utf-8 `"windows\studio_main.cpp`" `"windows\studio_d2d.cpp`" `"windows\studio_preview.cpp`" " +
              "d2d1.lib dwrite.lib windowscodecs.lib urlmon.lib mfplat.lib mfreadwrite.lib mfuuid.lib " +
              "ole32.lib shell32.lib shlwapi.lib comdlg32.lib user32.lib dwmapi.lib gdi32.lib advapi32.lib " +
              "/Fe:`"$studioExe`" /link /SUBSYSTEM:WINDOWS"

if ($vcvars) {
    Write-Host "Using MSVC: $vcvars"
    cmd /c "`"$vcvars`" && $coreCmd && $fxcCmd && cl $hostArgs && cl $studioArgs"
} else {
    Write-Host "Using MSVC already initialized in this shell."
    cmd /c "$coreCmd && $fxcCmd && cl $hostArgs && cl $studioArgs"
}
if ($LASTEXITCODE -ne 0) { throw "Build failed with exit code $LASTEXITCODE" }
Remove-Item "purrallax_core.obj", "purrallax_win.obj", "studio_main.obj", "studio_d2d.obj", "studio_preview.obj" -ErrorAction SilentlyContinue
if (-not (Test-Path $exe)) { throw "Host executable $exe was not produced." }
if (-not (Test-Path $studioExe)) { throw "Studio executable $studioExe was not produced." }

# 6) Stage support files.
Copy-Item "windows\purrallax_win.c", "windows\ipc_proto.h", "windows\studio_d2d.h", "windows\studio_d2d.cpp", "windows\studio_preview.h", "windows\studio_preview.cpp", "windows\studio_main.cpp", "LICENSE", "README.md" -Destination $outDir -Force

if (-not $NoZip) {
    $zipPath = Join-Path $root "dist\purrallax-$Version-windows-x86_64.zip"
    if (Test-Path $zipPath) { Remove-Item $zipPath -Force }
    Compress-Archive -Path "$outDir\*" -DestinationPath $zipPath
    Write-Host "Packaged portable zip: $zipPath"
}

if (-not $NoInstaller) {
    $isccCmd = Get-Command "iscc.exe" -ErrorAction SilentlyContinue
    $isccPath = $null
    if ($isccCmd -and $isccCmd.Source) {
        $isccPath = $isccCmd.Source
    } elseif (Test-Path "C:\Program Files (x86)\Inno Setup 6\ISCC.exe") {
        $isccPath = "C:\Program Files (x86)\Inno Setup 6\ISCC.exe"
    }
    if ($isccPath) {
        $iss = Join-Path $root "packaging\windows\purrallax.iss"
        & $isccPath "/DAppVersion=$Version" "/DSourceDir=$outDir" "/DOutDir=$(Join-Path $root 'dist')" $iss
        if ($LASTEXITCODE -ne 0) { throw "Inno Setup failed with exit code $LASTEXITCODE" }
    } else {
        Write-Host "Skipping installer (Inno Setup 6 not installed)."
    }
}
