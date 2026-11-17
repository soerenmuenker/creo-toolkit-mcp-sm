# Sets the environment variables the creo-bridge build and runtime need, for the current shell only.
# Dot-source it:   . .\scripts\set_creo_env.ps1
# To override the defaults on one machine, create scripts\set_creo_env.local.ps1 (git-ignored)
# and set $CreoInstall there.

$CreoInstall = "C:\Program Files\PTC\Creo 2027.2.0.0"

$localOverride = Join-Path $PSScriptRoot "set_creo_env.local.ps1"
if (Test-Path $localOverride) { . $localOverride }

$commonFiles = Join-Path $CreoInstall "Common Files"

$env:CREO_INSTALL      = $CreoInstall
$env:CREO_COMMON_FILES = $commonFiles
$env:PROTOOLKIT_ROOT   = Join-Path $commonFiles "protoolkit"
$env:OTK_ROOT          = Join-Path $commonFiles "otk"
# The async creo-bridge needs this to connect to a running Creo session.
$env:PRO_COMM_MSG_EXE  = Join-Path $commonFiles "x86e_win64\obj\pro_comm_msg.exe"

# Toolkit executables need Creo's runtime DLLs (e.g. ICU ucore68.dll / udata68.dll).
$creoLib = Join-Path $commonFiles "x86e_win64\lib"
if (($env:PATH -split ";") -notcontains $creoLib) { $env:PATH = "$creoLib;$env:PATH" }

$missing = @()
foreach ($p in @($env:PROTOOLKIT_ROOT, $env:OTK_ROOT, $env:PRO_COMM_MSG_EXE, (Join-Path $creoLib "ucore68.dll"))) {
    if (-not (Test-Path $p)) { $missing += $p }
}

if ($missing.Count -gt 0) {
    Write-Warning ("Creo paths not found:`n  " + ($missing -join "`n  "))
} else {
    Write-Host "Creo environment set for $CreoInstall"
}
