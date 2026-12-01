# Builds the C/C++ creo-bridge code (bridge/) into build/bridge/.
# Usage (from the repo root, in any PowerShell window):
#   .\scripts\build_bridge.ps1            # Release build
#   .\scripts\build_bridge.ps1 -Debug     # Debug build
#   .\scripts\build_bridge.ps1 -Clean     # wipe build folder first
param(
    [switch]$Debug,
    [switch]$Clean
)
$ErrorActionPreference = "Stop"
$repo = Split-Path $PSScriptRoot -Parent

# 1. Creo paths
. (Join-Path $PSScriptRoot "set_creo_env.ps1")

# 2. Visual Studio 2022 x64 compiler environment (Build Tools or full VS)
$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) { throw "vswhere.exe not found - is Visual Studio 2022 / Build Tools installed?" }
$vsPath = & $vswhere -latest -products * -version "[17.0,18.0)" `
    -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsPath) { throw "No Visual Studio 2022 installation with the C++ x64 tools found." }

if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    # VsDevCmd calls vswhere.exe itself and expects it on PATH
    $env:PATH = (Split-Path $vswhere) + ";" + $env:PATH
    $devShell = Join-Path $vsPath "Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
    Import-Module $devShell
    Enter-VsDevShell -VsInstallPath $vsPath -SkipAutomaticLocation -DevCmdArguments "-arch=x64 -host_arch=x64" | Out-Null
}

# 3. Configure + build with CMake/Ninja (both ship with the VS C++ workload)
$buildType = if ($Debug) { "Debug" } else { "Release" }
$buildDir  = Join-Path $repo "build\bridge-$($buildType.ToLower())"
if ($Clean -and (Test-Path $buildDir)) { Remove-Item -Recurse -Force $buildDir }

# Creo locks creo_bridge.dll while the app is running - fail early with a clear hint
$dll = Join-Path $buildDir "creo_bridge.dll"
if (Test-Path $dll) {
    try { [IO.File]::Open($dll, 'Open', 'ReadWrite', 'None').Close() }
    catch { throw "creo_bridge.dll is in use by Creo. Stop 'creo_bridge' in Creo (Auxiliary Applications -> Stop), then build again." }
}

# (quoted: PowerShell does not expand $vars inside unquoted -D... arguments)
cmake -S (Join-Path $repo "bridge") -B $buildDir -G Ninja "-DCMAKE_BUILD_TYPE=$buildType"
if ($LASTEXITCODE -ne 0) { throw "CMake configure failed." }
cmake --build $buildDir
if ($LASTEXITCODE -ne 0) { throw "Build failed." }

# 4. Unlock the DLL, otherwise Creo refuses to start it ("application not unlocked")
$unlock = Join-Path $CreoInstall "Parametric\bin\protk_unlock.bat"
if (-not (Test-Path $unlock)) { throw "protk_unlock.bat not found: $unlock" }
& $unlock $dll
if ($LASTEXITCODE -ne 0) { throw "protk_unlock failed for $dll" }

Write-Host "Build OK -> $buildDir"
