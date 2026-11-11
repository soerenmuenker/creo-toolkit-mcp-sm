# Makes Creo start creo_bridge automatically, by adding
#   toolkit_registry_file <repo>\build\bridge-release\protk.dat
# to the config.pro in Creo's start-in folder. The Creo install itself is not touched.
#
# Usage (from the repo root):
#   .\scripts\install_bridge_autoload.ps1                 # show what would change
#   .\scripts\install_bridge_autoload.ps1 -Apply          # write it (backup: config.pro.bak-<date>)
#   .\scripts\install_bridge_autoload.ps1 -Remove -Apply  # take the line out again
#   -ConfigDir <folder>   other start-in folder (default: C:\Users\Public\Documents)
#
# Takes effect at the next Creo start. Stop/Start under Auxiliary Applications still works
# (needed to rebuild the DLL, which Creo locks while the app runs).
param(
    [string]$ConfigDir = "C:\Users\Public\Documents",
    [switch]$Apply,
    [switch]$Remove
)
$ErrorActionPreference = "Stop"
$repo = Split-Path $PSScriptRoot -Parent
$protk = Join-Path $repo "build\bridge-release\protk.dat"
$config = Join-Path $ConfigDir "config.pro"
$line = "toolkit_registry_file $protk"

if (-not $Remove -and -not (Test-Path $protk)) { throw "$protk not found - build the bridge first (scripts\build_bridge.ps1)." }

$old = if (Test-Path $config) { Get-Content $config } else { @() }
$kept = @($old | Where-Object { $_ -notmatch '^\s*toolkit_registry_file\s+.*bridge-release\\protk\.dat\s*$' })
$new = if ($Remove) { $kept } else { $kept + $line }

Write-Host "config.pro: $config"
if ($old.Count -eq $kept.Count -and $Remove) { Write-Host "Nothing to remove."; return }
if (-not $Remove -and ($old -contains $line)) { Write-Host "Already registered: $line"; return }
Write-Host ($(if ($Remove) { "Would remove the creo_bridge registry line." } else { "Would add: $line" }))
$other = $old | Where-Object { $_ -match '^\s*toolkit_registry_file\s' -and $_ -ne $line }
if ($other) { Write-Host "Note: other toolkit_registry_file lines stay as they are:"; $other | ForEach-Object { Write-Host "  $_" } }

if (-not $Apply) { Write-Host "Dry run - pass -Apply to write."; return }
if (Test-Path $config) {
    $bak = "$config.bak-$(Get-Date -Format yyyyMMdd-HHmmss)"
    Copy-Item $config $bak
    Write-Host "Backup: $bak"
}
Set-Content -Path $config -Value $new -Encoding ascii
Write-Host "Done. Restart Creo to load creo_bridge automatically."
