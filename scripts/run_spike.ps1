# Runs the Phase 0 spike against the running Creo session.
# Usage:  .\scripts\run_spike.ps1 [PART_NAME]
param([string]$PartName = "SPIKE_BLOCK")
$repo = Split-Path $PSScriptRoot -Parent
. (Join-Path $PSScriptRoot "set_creo_env.ps1")
$exe = Join-Path $repo "build\bridge-release\spike_extrude.exe"
if (-not (Test-Path $exe)) { throw "Not built yet - run .\scripts\build_bridge.ps1" }
& $exe $PartName
Write-Host "exit code: $LASTEXITCODE"
