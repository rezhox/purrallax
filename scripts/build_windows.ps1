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
$tapDll = Join-Path $outDir "purrallax_tap.dll"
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
$tapCmd = "cl /nologo /O2 /LD /EHsc /W3 /utf-8 `"windows\purrallax_tap.cpp`" ole32.lib oleaut32.lib user32.lib runtimeobject.lib /Fe:`"$tapDll`" /link /DEF:`"windows\purrallax_tap.def`""

# 3) Precompile HLSL shaders (eliminates d3dcompiler_47.dll at runtime).
$fxcCmd = "fxc /nologo /O3 /T vs_4_0 /E main /Vn g_vs_bc /Fh windows\vs_bc.h windows\shaders\fullscreen.vs.hlsl && " +
          "fxc /nologo /O3 /T ps_4_0 /E main /Vn g_ps_rgb_bc /Fh windows\ps_rgb_bc.h windows\shaders\rgb.ps.hlsl && " +
          "fxc /nologo /O3 /T ps_4_0 /E main /Vn g_ps_nv12_bc /Fh windows\ps_nv12_bc.h windows\shaders\nv12.ps.hlsl"

# 3b) Shared pure C11 Rainmeter engine + vendored Lua 5.4.7 (1:1 shared with Linux!)
$luaSrcs = (Get-ChildItem "widgets\lua\*.c" | Sort-Object Name | ForEach-Object { "`"$($_.FullName)`"" }) -join " "
$rmLib = Join-Path $outDir "purr_rm.lib"
$rmBuildDir = Join-Path $root "dist\rm_obj"
New-Item -ItemType Directory -Force -Path $rmBuildDir | Out-Null
$rmCompileCmd = "cl /nologo /O2 /std:c11 /W2 /utf-8 /c /I`"widgets`" /Fo:`"$rmBuildDir\\`" `"widgets\rainmeter_ini.c`" `"widgets\conky_ini.c`" `"widgets\rm_lua.c`" $luaSrcs"
$rmLibCmd = "lib /nologo /OUT:`"$rmLib`" `"$rmBuildDir\*.obj`""

# 4) Headless Win32/D3D11/MF host
$vcvars = Find-Vcvars64
$hostArgs = "/nologo /O2 /W3 /utf-8 /c `"windows\purrallax_win.c`" /I`"$outDir`""
$hostWidgArgs = "/nologo /O2 /W3 /EHsc /utf-8 /DPURR_WIDGETS_HOST /I`"widgets`" /c `"ui\clay\win\purr_widgets_win.cpp`""
$hostLinkArgs = "/nologo purrallax_win.obj purr_widgets_win.obj `"$lib`" `"$rmLib`" " +
            "d3d11.lib dxgi.lib dxguid.lib mfplat.lib mfreadwrite.lib mfuuid.lib " +
            "d2d1.lib dwrite.lib windowscodecs.lib iphlpapi.lib ws2_32.lib " +
            "ole32.lib shell32.lib shlwapi.lib comdlg32.lib user32.lib dwmapi.lib " +
            "wtsapi32.lib gdi32.lib advapi32.lib " +
            "/Fe:`"$exe`" /link /SUBSYSTEM:WINDOWS"

# 5) Unified pure C11 + Clay 0.14 Studio UI (shares ui/clay/purr_clay_studio.c with Linux!
#    Rendered natively via Win32 + Direct2D + DirectWrite + WinHTTP — zero external DLLs!)
$studioCArgs = "/nologo /O2 /W3 /wd4244 /wd4305 /utf-8 /c /I`"ui\clay`" /I`"ui\clay\win`" " +
               "`"ui\clay\purr_clay_studio.c`" `"ui\clay\win\purr_sys_win.c`""
$studioCppArgs = "/nologo /O2 /W3 /EHsc /utf-8 /c /I`"ui\clay`" /I`"ui\clay\win`" `"ui\clay\win\clay_win_backend.cpp`""
$studioWidgArgs = "/nologo /O2 /W3 /EHsc /utf-8 /I`"widgets`" /c /Fo:`"purr_widgets_prev.obj`" `"ui\clay\win\purr_widgets_win.cpp`""
$studioLinkArgs = "/nologo purr_clay_studio.obj purr_sys_win.obj clay_win_backend.obj purr_widgets_prev.obj `"$rmLib`" " +
                  "d3d11.lib dxgi.lib d2d1.lib dwrite.lib windowscodecs.lib winhttp.lib bcrypt.lib iphlpapi.lib ws2_32.lib " +
                  "mfplat.lib mfreadwrite.lib mfuuid.lib ole32.lib shell32.lib shlwapi.lib " +
                  "comdlg32.lib user32.lib dwmapi.lib gdi32.lib advapi32.lib " +
                  "/Fe:`"$studioExe`" /link /SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup"

if ($vcvars) {
    Write-Host "Using MSVC: $vcvars"
    cmd /c "`"$vcvars`" && $coreCmd && $tapCmd && $fxcCmd && $rmCompileCmd && $rmLibCmd && cl $hostArgs && cl $hostWidgArgs && cl $hostLinkArgs && cl $studioCArgs && cl $studioCppArgs && cl $studioWidgArgs && cl $studioLinkArgs"
} else {
    Write-Host "Using MSVC already initialized in this shell."
    cmd /c "$coreCmd && $tapCmd && $fxcCmd && $rmCompileCmd && $rmLibCmd && cl $hostArgs && cl $hostWidgArgs && cl $hostLinkArgs && cl $studioCArgs && cl $studioCppArgs && cl $studioWidgArgs && cl $studioLinkArgs"
}
if ($LASTEXITCODE -ne 0) { throw "Build failed with exit code $LASTEXITCODE" }
Remove-Item "purrallax_core.obj", "purrallax_tap.obj", "purrallax_tap.exp", "purrallax_tap.lib", "purrallax_win.obj", "purr_widgets_win.obj", "purr_widgets_prev.obj", "purr_clay_studio.obj", "purr_sys_win.obj", "clay_win_backend.obj" -ErrorAction SilentlyContinue
Remove-Item $rmBuildDir -Recurse -Force -ErrorAction SilentlyContinue
if (-not (Test-Path $exe)) { throw "Host executable $exe was not produced." }
if (-not (Test-Path $studioExe)) { throw "Studio executable $studioExe was not produced." }

# 6) Stage support files + built-in Rainmeter-compatible widget skins.
$skinsDst = Join-Path $outDir "skins\Purrallax"
if (Test-Path "widgets\skins\Purrallax") {
    New-Item -ItemType Directory -Force -Path $skinsDst | Out-Null
    Copy-Item "widgets\skins\Purrallax\*" -Destination $skinsDst -Recurse -Force
}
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
    } elseif (Test-Path "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe") {
        $isccPath = "$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe"
    }
    if ($isccPath) {
        $iss = Join-Path $root "packaging\windows\purrallax.iss"
        & $isccPath "/DAppVersion=$Version" "/DSourceDir=$outDir" "/DOutDir=$(Join-Path $root 'dist')" $iss
        if ($LASTEXITCODE -ne 0) { throw "Inno Setup failed with exit code $LASTEXITCODE" }
    } else {
        Write-Host "Skipping installer (Inno Setup 6 not installed)."
    }
}
