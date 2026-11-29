# test.bat: the code fingerprint the mod checks (src/common/code_fingerprint.h)
# and the installer's copy ($CodeFingerprint in release/installer/psyvr_install.ps1)
# must list the same sites and bytes. Exit 1 if they differ.
$root = Split-Path $PSScriptRoot
$h = Get-Content -Raw (Join-Path $root 'src\common\code_fingerprint.h')
$i = Get-Content -Raw (Join-Path $root 'release\installer\psyvr_install.ps1')
$fromH = @([regex]::Matches($h, '\{\s*0x([0-9A-Fa-f]+),\s*"([0-9A-F]{32})"\s*\}') |
    ForEach-Object { '{0:X6} {1}' -f [Convert]::ToUInt32($_.Groups[1].Value, 16), $_.Groups[2].Value })
$fromI = @([regex]::Matches($i, '@\(0x([0-9A-Fa-f]+),\s*''([0-9A-F]{32})''\)') |
    ForEach-Object { '{0:X6} {1}' -f [Convert]::ToUInt32($_.Groups[1].Value, 16), $_.Groups[2].Value })
if ($fromH.Count -eq 0 -or ($fromH -join "`n") -ne ($fromI -join "`n")) {
    Write-Host "code fingerprint: the header ($($fromH.Count) sites) and the installer ($($fromI.Count) sites) differ"
    exit 1
}
Write-Host "code fingerprint: $($fromH.Count) sites, header and installer agree"
exit 0
