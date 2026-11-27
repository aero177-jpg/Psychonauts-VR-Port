# Puts the official Astralathe release files into a package folder (package.bat).
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\astralathe_package.ps1 -Dest <package>\Astralathe
# The zip is third_party\astralathe\Astralathe-2.1.1.zip (or $env:PSYVR_ASTRALATHE_ZIP);
# when it is missing it is downloaded from the project's GitLab release. Either
# way its SHA-256 must match, so the package always carries the exact files
# third_party\astralathe\SOURCE.txt names.
param([Parameter(Mandatory = $true)][string]$Dest)

$ErrorActionPreference = 'Stop'
$Sha256 = '773C008C5C5B8D4BF87345E7F641AA34BCD6497337BD98CCBD7068C0BD4637BA'
$Url = 'https://gitlab.com/-/project/34250039/uploads/6f9bb111143e042a49c23e0f79bb38df/Astralathe-master-24fbe2d7.zip'
$Repo = Split-Path $PSScriptRoot -Parent
$Zip = $env:PSYVR_ASTRALATHE_ZIP
if (-not $Zip) { $Zip = Join-Path $Repo 'third_party\astralathe\Astralathe-2.1.1.zip' }

if (-not (Test-Path -LiteralPath $Zip -PathType Leaf)) {
    Write-Host ('Downloading Astralathe 2.1.1 to ' + $Zip)
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    Invoke-WebRequest -Uri $Url -OutFile $Zip -UseBasicParsing
}
$hash = (Get-FileHash -LiteralPath $Zip -Algorithm SHA256).Hash
if ($hash -ne $Sha256) { throw ('Astralathe zip ' + $Zip + ' has SHA-256 ' + $hash + ', expected ' + $Sha256) }

if (Test-Path -LiteralPath $Dest) { Remove-Item -LiteralPath $Dest -Recurse -Force }
New-Item -ItemType Directory -Force -Path $Dest | Out-Null
Expand-Archive -LiteralPath $Zip -DestinationPath $Dest
if (-not (Test-Path -LiteralPath (Join-Path $Dest 'Astralathe.dll') -PathType Leaf)) { throw 'Astralathe.dll is not in the zip' }
Write-Host ('Astralathe 2.1.1: ' + @(Get-ChildItem -LiteralPath $Dest -Recurse -File).Count + ' files')
exit 0
