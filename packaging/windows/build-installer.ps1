param(
    [Parameter(Mandatory = $true)][string]$Version,
    [string]$DistDir = "dist-win",
    [string]$OutDir = "."
)

$ErrorActionPreference = "Stop"

$parts = @($Version.Split("."))
while ($parts.Count -lt 4) { $parts += "0" }
$version4 = ($parts[0..3] -join ".")

$candidates = @(
    "${env:ProgramFiles(x86)}\NSIS\makensis.exe",
    "$env:ProgramFiles\NSIS\makensis.exe"
)
$makensis = $candidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $makensis) { throw "makensis.exe not found; install NSIS first" }

$dist = (Resolve-Path $DistDir).Path
$out = (Resolve-Path $OutDir).Path
$icon = (Resolve-Path "packaging/jocasta.ico").Path

& $makensis "/DVERSION=$Version" "/DVERSION4=$version4" `
    "/DDIST_DIR=$dist" "/DOUT_DIR=$out" "/DICON_FILE=$icon" `
    "packaging/windows/jocasta.nsi"
if ($LASTEXITCODE -ne 0) { throw "makensis failed with exit code $LASTEXITCODE" }
