param(
  [string]$InstallDir = (Join-Path $env:LOCALAPPDATA "Programs\Colosseum"),
  [Alias("Purge")]
  [switch]$PurgeData,
  [switch]$Silent
)

$ErrorActionPreference = "Stop"
function Log([string]$msg) { if (-not $Silent) { Write-Host $msg } }
$BinDir = Join-Path $InstallDir "bin"

$curPath = [Environment]::GetEnvironmentVariable("Path", "User")
if ($curPath) {
  $parts = $curPath -split ";" | Where-Object { $_ -and $_.TrimEnd("\") -ine $BinDir.TrimEnd("\") }
  [Environment]::SetEnvironmentVariable("Path", ($parts -join ";"), "User")
  Log "Removed $BinDir from user PATH."
}

$startMenu = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs\Colosseum"
if (Test-Path $startMenu) {
  Remove-Item -Recurse -Force $startMenu
  Log "Removed Start Menu shortcuts."
}

$deskLink = Join-Path ([Environment]::GetFolderPath("Desktop")) "Colosseum Web UI.lnk"
if (Test-Path $deskLink) {
  Remove-Item -Force $deskLink
  Log "Removed Desktop shortcut."
}

$regKey = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\Colosseum"
if (Test-Path $regKey) {
  Remove-Item -Recurse -Force $regKey
  Log "Removed Uninstall registry entry."
}

if (Test-Path $InstallDir) {
  Remove-Item -Recurse -Force $InstallDir
  Log "Removed $InstallDir."
}

if ($PurgeData) {
  foreach ($d in @((Join-Path $env:LOCALAPPDATA "colosseum"), (Join-Path $env:APPDATA "colosseum"))) {
    if (Test-Path $d) {
      Remove-Item -Recurse -Force $d
      Log "Purged data directory $d."
    }
  }
}

Log "Colosseum uninstalled."
