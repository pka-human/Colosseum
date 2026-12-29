param(
  [string]$InstallDir = (Join-Path $env:LOCALAPPDATA "Programs\Colosseum"),
  [switch]$NoPath,
  [switch]$NoShortcuts,
  [switch]$Desktop,
  [switch]$Silent
)

$ErrorActionPreference = "Stop"
function Log([string]$msg) { if (-not $Silent) { Write-Host $msg } }
$SourceDir = $PSScriptRoot
$BinSrc = Join-Path $SourceDir "bin"
if (-not (Test-Path (Join-Path $BinSrc "colo.exe"))) {
  throw "Could not find bin\colo.exe next to install.ps1"
}

Log "Installing Colosseum to $InstallDir ..."
New-Item -ItemType Directory -Force -Path $InstallDir | Out-Null
$ManifestRel = Join-Path "share\colosseum" "manifest.txt"
$OldManifestPath = Join-Path $InstallDir $ManifestRel
$OldFiles = @()
if (Test-Path -LiteralPath $OldManifestPath) {
  $OldFiles = Get-Content -LiteralPath $OldManifestPath | ForEach-Object { $_.Trim() } | Where-Object { $_ -and -not $_.StartsWith("#") }
}
Copy-Item -Recurse -Force $BinSrc (Join-Path $InstallDir "bin")
$ShareSrc = Join-Path $SourceDir "share"
if (Test-Path $ShareSrc) {
  Copy-Item -Recurse -Force $ShareSrc (Join-Path $InstallDir "share")
}
foreach ($f in @("colo.cmd", "colo-web.cmd", "uninstall.ps1", "README.md", "LICENSE")) {
  $p = Join-Path $SourceDir $f
  if (Test-Path $p) { Copy-Item -Force $p (Join-Path $InstallDir $f) }
}
$NewManifestPath = Join-Path $SourceDir $ManifestRel
if ($OldFiles.Count -gt 0 -and (Test-Path -LiteralPath $NewManifestPath)) {
  $NewSet = @{}
  Get-Content -LiteralPath $NewManifestPath | ForEach-Object {
    $l = $_.Trim()
    if ($l -and -not $l.StartsWith("#")) { $NewSet[$l.Replace('\', '/')] = $true }
  }
  foreach ($rel in $OldFiles) {
    $norm = $rel.Replace('\', '/')
    if ($NewSet.ContainsKey($norm)) { continue }
    if (-not ($norm.StartsWith("bin/") -or $norm.StartsWith("lib/") -or $norm.StartsWith("share/colosseum/web/"))) { continue }
    $full = Join-Path $InstallDir ($norm.Replace('/', '\'))
    if (Test-Path -LiteralPath $full -PathType Leaf) { Remove-Item -LiteralPath $full -Force }
  }
}

$BinDir = Join-Path $InstallDir "bin"
if (-not $NoPath) {
  $curPath = [Environment]::GetEnvironmentVariable("Path", "User")
  $parts = @()
  if ($curPath) { $parts = $curPath -split ";" | Where-Object { $_ -and $_.Trim() -ne "" } }
  $exists = $parts | Where-Object { $_.TrimEnd("\") -ieq $BinDir.TrimEnd("\") }
  if (-not $exists) {
    $newPath = ($parts + $BinDir) -join ";"
    [Environment]::SetEnvironmentVariable("Path", $newPath, "User")
    Log "Added $BinDir to user PATH."
  }
}

if (-not $NoShortcuts -or $Desktop) {
  $ws = New-Object -ComObject WScript.Shell
  $coloExe = Join-Path $BinDir "colo.exe"
  if (-not $NoShortcuts) {
    $startMenu = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs\Colosseum"
    New-Item -ItemType Directory -Force -Path $startMenu | Out-Null

    $scTui = $ws.CreateShortcut((Join-Path $startMenu "Colosseum.lnk"))
    $scTui.TargetPath = $coloExe
    $scTui.WorkingDirectory = $env:USERPROFILE
    $scTui.IconLocation = "$coloExe,0"
    $scTui.Description = "Colosseum AI Coding Agent (Terminal)"
    $scTui.Save()

    $scWeb = $ws.CreateShortcut((Join-Path $startMenu "Colosseum Web UI.lnk"))
    $scWeb.TargetPath = $coloExe
    $scWeb.Arguments = "serve --open"
    $scWeb.WorkingDirectory = $env:USERPROFILE
    $scWeb.IconLocation = "$coloExe,0"
    $scWeb.Description = "Colosseum Local Web Workspace"
    $scWeb.Save()
    Log "Created Start Menu shortcuts in $startMenu."
  }
  if ($Desktop) {
    $desk = [Environment]::GetFolderPath("Desktop")
    $scDesk = $ws.CreateShortcut((Join-Path $desk "Colosseum Web UI.lnk"))
    $scDesk.TargetPath = $coloExe
    $scDesk.Arguments = "serve --open"
    $scDesk.WorkingDirectory = $env:USERPROFILE
    $scDesk.IconLocation = "$coloExe,0"
    $scDesk.Description = "Launch Colosseum Web UI"
    $scDesk.Save()
    Log "Created Desktop shortcut."
  }
}

Log ""
Log "Colosseum installed successfully!"
Log "Open a new terminal and run:"
Log "  colo            # Terminal TUI"
Log "  colo web        # Local Web UI (http://127.0.0.1:4096)"
Log "  colo serve --api-only  # Headless Backend API"
