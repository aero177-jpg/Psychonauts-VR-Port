# Psychonauts VR mod - installer / uninstaller.
# Windows PowerShell 5.1. Run through Install.bat / Uninstall.bat.
#
# With no -NoPrompt it opens a window: the game folder (found, or chosen),
# the checks, then Install / Uninstall / Unpack on a click. -NoPrompt runs
# the same steps as text, without asking anything (tests, scripts).
#
#   -Game <path>       the game folder, or Psychonauts.exe itself; found automatically if omitted
#   -Uninstall         remove the mod instead (window: opens with Uninstall as the default button)
#   -Unpack            also prepare for HD texture packs: Astralathe's one-time unpack of the
#                      game's files (about 420 MB). In the window: the tick box.
#   -UnpackOnly        only that unpack, for an install made without it
#   -KeepSettings      keep an existing psyvr.ini. Without it an install over one resets the
#                      settings: the file is renamed (psyvr.backup-<date>.ini) and the mod
#                      writes fresh defaults at its next start. In the window: the tick box.
#   -NoPrompt          no window, never ask, never wait for Enter
#   -Force             install even though Psychonauts.exe is a different build (code unlike the Steam one)
#   -SteamRoot <path>  use this Steam folder instead of the registry (tests)
#   -Source <dir>      the folder with the files to install (default: ..\Game files)
#   -TexturePack <path> install an HD texture pack (its .zip / .7z / .rar, or its folder) into
#                      ModResource and turn it on, instead of installing the mod (needs Astralathe,
#                      so the mod installed first). With -Unpack also the one-time unpack.
#                      In the window: the texture pack box (drop, paste or choose).
#   -PackSwitch "<folder>,0|1"  turn an installed texture pack (its folder in ModResource) off (0)
#                      or on (1) in Astralathe's mod list; its files stay. In the window: the
#                      installed packs list.
#   -SkipIntro 1|0     skip (1) or play again (0) the logo video at the game's start, by renaming
#                      it (<name>.bik.psyvr-off), instead of installing. In the window: the
#                      tick box. Uninstall puts the video back.
#   -PatchTextures 1|0 patch (1) or put back (0) the broken textures of the installed texture
#                      packs (see "texture pack patch"), instead of installing. With
#                      -TexturePack: whether the new pack is patched (default 1). In the
#                      window: the "Patch broken HD textures" tick box.
#   -AutoRun         (internal) the window runs its action at once: the elevated restart
#
# Psychonauts.exe, psyvr.ini, psyvr.log and saves (profiles\) are never
# modified or deleted (a settings reset only renames psyvr.ini). DisplaySettings.ini is changed by the mod itself at its
# first VR start (it keeps the player's copy as DisplaySettings.ini.psyvr-backup);
# Uninstall puts that copy back.
#
# Astralathe (the package's Astralathe folder, official release files) is
# copied in only when the game folder has none; an Astralathe already there
# is kept as it is. Uninstall removes Astralathe only when this installer put
# it there and no other Astralathe mod is in ModResource.
param(
    [string]$Game = '',
    [switch]$Uninstall,
    [switch]$Unpack,
    [switch]$UnpackOnly,
    [switch]$KeepSettings,
    [switch]$NoPrompt,
    [switch]$Force,
    [string]$SteamRoot = '',
    [string]$Source = '',
    [string]$TexturePack = '',
    [string]$PackSwitch = '',
    [ValidateSet('', '0', '1')][string]$SkipIntro = '',
    [ValidateSet('', '0', '1')][string]$PatchTextures = '',
    [switch]$AutoRun
)

$ErrorActionPreference = 'Stop'
$AppId = '3830'
$SupportedStamp = [uint32]0x568C5772
$ManifestName = 'psyvr-install.txt'
$Protected = @('psychonauts.exe', 'psyvr.ini', 'psyvr.log')
$KnownFiles = @('d3d9.dll', 'psyvr_logic.dll', 'd3d9_dxvk.dll',
    'Play Psychonauts VR.bat', 'Play Psychonauts UNMODDED.bat')
# The VR mod's own Astralathe mod (the mod writes its Scripts\Dart_hooks.lua at start-up).
$AstraDir = 'ModResource\PsyVR'
# Files and folders Astralathe makes in the game folder while it runs; removed
# with it when this installer installed it.
$AstraMadeFiles = @('astralathe.ini', 'astralathe.log', 'astralathe_mods.txt', 'astralathe_cobwebduster_log.log')
$AstraMadeDirs = @('native_assets', 'ModData')
$UnpackMB = 420
# The logo videos the game plays at start-up (MajescoLogo only with
# Astralathe's Majesco option). A missing one is skipped by the game.
$IntroDir = 'WorkResource\Cutscenes\Prerendered'
$IntroVideos = @('DFLogo.bik', 'MajescoLogo.bik')
$IntroOff = '.psyvr-off'

$PackageRoot = Split-Path $PSScriptRoot
if (-not $Source) { $Source = Join-Path $PackageRoot 'Game files' }
$AstraSource = Join-Path $PackageRoot 'Astralathe'
# A diagnostic package (unpublished, for one player's report) carries
# psyvr-diagnostic.txt: Install then first removes every earlier copy of the
# mod, Astralathe and the files it made, resets psyvr.ini (renamed) and
# writes psyvr_diag.txt (the folder, the exe, the OpenXR runtime and layers).
$DiagBuild = Test-Path -LiteralPath (Join-Path $PackageRoot 'psyvr-diagnostic.txt') -PathType Leaf
$Version = ''
$verFile = Join-Path $PackageRoot 'VERSION.txt'
if (Test-Path -LiteralPath $verFile -PathType Leaf) { $Version = ([IO.File]::ReadAllText($verFile)).Trim() }

# ------------------------------------------------------------------- output
# Text goes to the window's log while it is open, to the console otherwise.
$script:LogBox = $null
function Say([string]$Text) {
    if ($script:LogBox) {
        $script:LogBox.AppendText($Text + "`r`n")
        [System.Windows.Forms.Application]::DoEvents()
    } else {
        Write-Host $Text
    }
}

# --------------------------------------------------------- finding the game
function Test-GameFolder([string]$Dir) {
    if (-not $Dir) { return $false }
    try { return (Test-Path -LiteralPath (Join-Path $Dir 'Psychonauts.exe') -PathType Leaf) } catch { return $false }
}

# A pasted or given path (the folder, or Psychonauts.exe itself; quotes and
# spaces around it, as "Copy as path" adds, are dropped) -> @{ Dir; Error }.
function Resolve-GamePath([string]$Text) {
    $p = ([string]$Text).Trim().Trim('"').Trim()
    if (-not $p) { return @{ Dir = ''; Error = 'Paste the path to Psychonauts.exe or to its folder.' } }
    try { $p = [IO.Path]::GetFullPath([Environment]::ExpandEnvironmentVariables($p)) }
    catch { return @{ Dir = ''; Error = ('"' + $p + '" is not a valid path.') } }
    if (Test-Path -LiteralPath $p -PathType Leaf) {
        $leaf = Split-Path -Leaf $p
        if ($leaf -ine 'Psychonauts.exe') {
            return @{ Dir = ''; Error = ('"' + $leaf + '" is not Psychonauts.exe. The mod needs the game''s own Psychonauts.exe ' +
                '(a launcher or a renamed copy will not do): paste the path to that file or to its folder.') }
        }
        $p = Split-Path $p
    }
    elseif (-not (Test-Path -LiteralPath $p -PathType Container)) {
        return @{ Dir = ''; Error = ('"' + $p + '" does not exist.') }
    }
    $p = $p.TrimEnd('\')
    if (-not (Test-GameFolder $p)) { return @{ Dir = ''; Error = ('Psychonauts.exe was not found in "' + $p + '".') } }
    return @{ Dir = (Get-DiskPath $p); Error = '' }
}

function Get-SteamRootPath {
    if ($SteamRoot) { return $SteamRoot }
    $candidates = @(
        @('HKCU:\Software\Valve\Steam', 'SteamPath'),
        @('HKLM:\SOFTWARE\WOW6432Node\Valve\Steam', 'InstallPath')
    )
    foreach ($c in $candidates) {
        try {
            $v = (Get-ItemProperty -Path $c[0] -Name $c[1] -ErrorAction Stop).($c[1])
            if ($v) {
                $v = ([string]$v).Replace('/', '\')
                if (Test-Path -LiteralPath $v -PathType Container) { return $v }
            }
        } catch { }
    }
    return ''
}

function Find-SteamGames {
    $out = @()
    $steam = Get-SteamRootPath
    if (-not $steam) { return $out }
    $libs = @($steam)
    $vdf = Join-Path $steam 'steamapps\libraryfolders.vdf'
    if (Test-Path -LiteralPath $vdf -PathType Leaf) {
        $text = [IO.File]::ReadAllText($vdf)
        foreach ($m in [regex]::Matches($text, '"path"\s+"([^"]+)"')) {
            $libs += $m.Groups[1].Value.Replace('\\', '\')
        }
    }
    # A library Steam still lists on a drive that is gone (removed disk) makes
    # Join-Path throw in PowerShell 5.1, which stopped the whole search: skip it.
    foreach ($lib in $libs) {
        try {
            $acf = Join-Path $lib ('steamapps\appmanifest_' + $AppId + '.acf')
            if (-not (Test-Path -LiteralPath $acf -PathType Leaf)) { continue }
            $m = [regex]::Match([IO.File]::ReadAllText($acf), '"installdir"\s+"([^"]+)"')
            if (-not $m.Success) { continue }
            $out += Join-Path $lib ('steamapps\common\' + $m.Groups[1].Value)
        } catch { continue }
    }
    return $out
}

# GOG and other installers that register the game with Windows.
function Find-RegisteredGames {
    $out = @()
    foreach ($root in @('HKLM:\SOFTWARE\WOW6432Node\GOG.com\Games', 'HKLM:\SOFTWARE\GOG.com\Games')) {
        try {
            foreach ($k in @(Get-ChildItem -Path $root -ErrorAction Stop)) {
                $p = Get-ItemProperty -Path $k.PSPath -ErrorAction SilentlyContinue
                if ($p -and ([string]$p.gameName) -match '^Psychonauts$' -and $p.path) { $out += [string]$p.path }
            }
        } catch { }
    }
    $uninst = @('HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall',
                'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall',
                'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall')
    foreach ($root in $uninst) {
        try {
            foreach ($k in @(Get-ChildItem -Path $root -ErrorAction Stop)) {
                $p = Get-ItemProperty -Path $k.PSPath -ErrorAction SilentlyContinue
                if (-not $p) { continue }
                $name = [string]$p.DisplayName
                if ($name -match '^Psychonauts\b' -and $name -notmatch 'Psychonauts\s*2|Rhombus' -and $p.InstallLocation) {
                    $out += ([string]$p.InstallLocation).Trim('"')
                }
            }
        } catch { }
    }
    return $out
}

# The usual places on every fixed drive.
function Find-CommonGames {
    $out = @()
    $rel = @('Program Files (x86)\Steam\steamapps\common\Psychonauts', 'Program Files\Steam\steamapps\common\Psychonauts',
             'SteamLibrary\steamapps\common\Psychonauts', 'Steam\steamapps\common\Psychonauts',
             'Games\Steam\steamapps\common\Psychonauts', 'Program Files (x86)\GOG Galaxy\Games\Psychonauts',
             'GOG Games\Psychonauts', 'GOG Galaxy\Games\Psychonauts', 'Games\Psychonauts', 'Psychonauts',
             'XboxGames\Psychonauts\Content')
    foreach ($d in @([IO.DriveInfo]::GetDrives() | Where-Object { $_.DriveType -eq 'Fixed' -and $_.IsReady })) {
        foreach ($r in $rel) { $out += Join-Path $d.RootDirectory.FullName $r }
    }
    return $out
}

# The path as the disk spells it (Steam's registry value is lower case).
function Get-DiskPath([string]$Path) {
    try {
        $parent = Split-Path $Path
        if (-not $parent) { return $Path.ToUpperInvariant() }
        $leaf = Split-Path -Leaf $Path
        $match = @([IO.Directory]::GetFileSystemEntries($parent, $leaf))
        $base = Get-DiskPath $parent
        if ($match.Count -eq 1) { return Join-Path $base (Split-Path -Leaf $match[0]) }
        return Join-Path $base $leaf
    } catch { return $Path }
}

# Every game folder found: @{ Path; From }.
function Find-GameCandidates {
    $seen = @{}
    $list = @()
    $sources = @(
        @{ From = 'given'; Dirs = @($(if ($Game) { (Resolve-GamePath $Game).Dir })) },
        @{ From = 'Steam'; Dirs = @(Find-SteamGames) },
        @{ From = 'installed programs'; Dirs = @(Find-RegisteredGames) },
        @{ From = 'found on disk'; Dirs = @(Find-CommonGames) }
    )
    foreach ($s in $sources) {
        foreach ($d in $s.Dirs) {
            if (-not $d) { continue }
            $full = ''
            try { $full = [IO.Path]::GetFullPath(([string]$d).TrimEnd('\')) } catch { continue }
            $key = $full.ToLowerInvariant()
            if ($seen.ContainsKey($key) -or -not (Test-GameFolder $full)) { continue }
            $seen[$key] = $true
            $list += @{ Path = (Get-DiskPath $full); From = $s.From }
        }
    }
    return $list
}

# ------------------------------------------------------------------ checks
function Get-PeStamp([string]$Path) {
    $fs = [IO.File]::Open($Path, 'Open', 'Read', 'ReadWrite')
    try {
        $br = New-Object IO.BinaryReader($fs)
        if ($fs.Length -lt 0x40) { return $null }
        if ($br.ReadUInt16() -ne 0x5A4D) { return $null }
        $fs.Seek(0x3C, 'Begin') | Out-Null
        $pe = $br.ReadUInt32()
        if ($pe -gt ($fs.Length - 12)) { return $null }
        $fs.Seek($pe, 'Begin') | Out-Null
        if ($br.ReadUInt32() -ne 0x00004550) { return $null }
        $fs.Seek($pe + 8, 'Begin') | Out-Null
        return $br.ReadUInt32()
    } finally { $fs.Close() }
}

# Code sites that identify the build the mod's addresses come from: the first 16
# bytes of eleven functions of the Steam build (src/common/code_fingerprint.h;
# test.bat checks the two lists match). An exe with the Steam build stamp is
# known by that (the itch.io copy's is the same file); any other copy whose
# code matches here is the same compile, and every address holds.
$CodeFingerprint = @(
    @(0x405470, '558BEC0FB6450C85C0746A8B4D080FB6'),
    @(0x4C15A0, '558BEC83EC48894DB88B4DB8E8DF4702'),
    @(0x4CDF20, '558BEC51894DFC8B45FCD940308BE55D'),
    @(0x56A7C0, '558BEC83EC0C8B450850E85147140083'),
    @(0x5C0C70, '558BEC83EC188B450850E8A1E20E0083'),
    @(0x600EB0, '558BEC81ECAC030000898DC0FCFFFF8B'),
    @(0x6024A0, '558BEC83E4F081EC980600005657898C'),
    @(0x6AF5C0, '558BEC8B45088B08C701010000008B55'),
    @(0x6AF7B0, '558BEC83EC10837D0C00750E8B450850'),
    @(0x6AFBF0, '558BEC518B45088B08894DFC8B550C52'),
    @(0x6B0CA0, '558BEC83EC108B450C8945FC8B4DFC83')
)

# How many fingerprint sites hold the Steam build's bytes in the exe on disk
# (virtual address -> file offset through the section table); -1 if unreadable.
function Get-CodeMatch([string]$Path) {
    try {
        $b = [IO.File]::ReadAllBytes($Path)
        if ($b.Length -lt 0x40 -or [BitConverter]::ToUInt16($b, 0) -ne 0x5A4D) { return -1 }
        $pe = [BitConverter]::ToInt32($b, 0x3C)
        if ($pe -lt 0 -or $pe + 0xF8 -gt $b.Length -or [BitConverter]::ToUInt32($b, $pe) -ne 0x4550) { return -1 }
        $sections = [BitConverter]::ToUInt16($b, $pe + 6)
        $optSize = [BitConverter]::ToUInt16($b, $pe + 20)
        $imageBase = [BitConverter]::ToUInt32($b, $pe + 24 + 28)
        $table = $pe + 24 + $optSize
        $matched = 0
        foreach ($site in $CodeFingerprint) {
            $rva = [int64]$site[0] - $imageBase
            for ($s = 0; $s -lt $sections; $s++) {
                $h = $table + 40 * $s
                if ($h + 40 -gt $b.Length) { break }
                $va = [BitConverter]::ToUInt32($b, $h + 12); $rawSize = [BitConverter]::ToUInt32($b, $h + 16)
                $raw = [BitConverter]::ToUInt32($b, $h + 20)
                if ($rva -ge $va -and $rva + 16 -le $va + $rawSize) {
                    $off = [int64]$raw + ($rva - $va)
                    if ($off + 16 -gt $b.Length) { break }
                    $hex = -join ($b[$off..($off + 15)] | ForEach-Object { $_.ToString('X2') })
                    if ($hex -eq $site[1]) { $matched++ }
                    break
                }
            }
        }
        return $matched
    } catch { return -1 }
}

# Kind: 'steam' (the tested Steam build), 'same' (another copy with the same
# code), 'other' (a different build). Ok for the first two.
function Test-SupportedBuild([string]$GameDir) {
    $exe = Join-Path $GameDir 'Psychonauts.exe'
    $stamp = $null
    try { $stamp = Get-PeStamp $exe } catch { }
    $kind = 'other'
    if ($null -ne $stamp -and [uint32]$stamp -eq $SupportedStamp) { $kind = 'steam' }
    elseif ($null -ne $stamp -and (Get-CodeMatch $exe) -eq $CodeFingerprint.Count) { $kind = 'same' }
    return @{ Ok = ($kind -ne 'other'); Kind = $kind;
              Shown = $(if ($null -ne $stamp) { '0x{0:X8}' -f [uint32]$stamp } else { 'not a valid program' }) }
}

# Our d3d9.dll names psyvr.ini; another mod's (ReShade, ...) does not.
function Test-OurDll([string]$Path) {
    $bytes = [IO.File]::ReadAllBytes($Path)
    $text = [Text.Encoding]::GetEncoding(28591).GetString($bytes)
    $ascii = 'psyvr.ini'
    $wide = ($ascii.ToCharArray() | ForEach-Object { [string]$_ + [char]0 }) -join ''
    return ($text.IndexOf($ascii, [StringComparison]::Ordinal) -ge 0) -or
           ($text.IndexOf($wide, [StringComparison]::Ordinal) -ge 0)
}

function Test-Running { return [bool](Get-Process -Name 'Psychonauts' -ErrorAction SilentlyContinue) }

function Test-Writable([string]$Dir) {
    $probe = Join-Path $Dir ('.psyvr-write-test-' + [Guid]::NewGuid().ToString('N'))
    try {
        [IO.File]::WriteAllText($probe, 'x')
        Remove-Item -LiteralPath $probe -Force
        return $true
    } catch { return $false }
}

function Test-Admin {
    return ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
        [Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Test-AstraInstalled([string]$GameDir) {
    return (Test-Path -LiteralPath (Join-Path $GameDir 'Astralathe.dll') -PathType Leaf)
}

# 'unpacked' (has files), 'skipped' (empty folder: Astralathe does not ask),
# 'none' (Astralathe asks at the next start).
function Get-UnpackState([string]$GameDir) {
    $na = Join-Path $GameDir 'native_assets'
    if (-not (Test-Path -LiteralPath $na -PathType Container)) { return 'none' }
    $any = Get-ChildItem -LiteralPath $na -Force -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($any) { return 'unpacked' }
    return 'skipped'
}

function Get-FreeMB([string]$Dir) {
    try {
        $root = [IO.Path]::GetPathRoot($Dir)
        return [math]::Floor((New-Object IO.DriveInfo($root)).AvailableFreeSpace / 1MB)
    } catch { return -1 }
}

# Other Astralathe mods in ModResource (not ours): a texture pack, ...
function Get-OtherAstraMods([string]$GameDir) {
    $mr = Join-Path $GameDir 'ModResource'
    if (-not (Test-Path -LiteralPath $mr -PathType Container)) { return @() }
    return @(Get-ChildItem -LiteralPath $mr -Directory -Force | Where-Object { $_.Name -ne 'PsyVR' } | ForEach-Object Name)
}

# The checks shown before anything is done: @{ Level ('ok','warn','error','info'); Text }.
function Get-Checks([string]$GameDir, [bool]$WantUnpack, [bool]$ResetSettings) {
    $c = @()
    $b = Test-SupportedBuild $GameDir
    if ($b.Kind -eq 'steam') { $c += @{ Level = 'ok'; Text = 'Psychonauts, the build the mod is tested on (Steam''s).' } }
    elseif ($b.Kind -eq 'same') {
        $c += @{ Level = 'ok'; Text = ('Psychonauts, a copy with the same code as the Steam build: supported.') }
    }
    else {
        $c += @{ Level = 'warn'; Text = ('Psychonauts.exe is a different build from the Steam one the mod is made for (build stamp ' +
            $b.Shown + ', and its code differs). VR may run with features missing, or not at all; psyvr.log lists what was skipped.') }
    }
    if (Test-Running) { $c += @{ Level = 'error'; Text = 'The game is running. Close it first.' } }
    if (-not (Test-Writable $GameDir)) {
        $c += @{ Level = 'info'; Text = 'The game folder needs administrator rights: Windows will ask when you click.' }
    }
    $vk = Join-Path $env:WINDIR 'SysWOW64\vulkan-1.dll'
    if (Test-Path -LiteralPath $vk -PathType Leaf) { $c += @{ Level = 'ok'; Text = 'Vulkan (32-bit) is present.' } }
    else { $c += @{ Level = 'warn'; Text = '32-bit Vulkan (SysWOW64\vulkan-1.dll) was not found. Update your graphics driver.' } }
    $active = ''
    try {
        $active = [string](Get-ItemProperty -Path 'HKLM:\SOFTWARE\WOW6432Node\Khronos\OpenXR\1' -Name 'ActiveRuntime' -ErrorAction Stop).ActiveRuntime
    } catch { }
    $vdJson = Join-Path $env:ProgramW6432 'Virtual Desktop Streamer\OpenXR\virtualdesktop-openxr-32.json'
    if ($active -match 'virtualdesktop') {
        $c += @{ Level = 'ok'; Text = 'The 32-bit OpenXR runtime is Virtual Desktop (the tested one).' }
    } elseif ($active) {
        $c += @{ Level = 'warn'; Text = ('The 32-bit OpenXR runtime is ' + (Split-Path -Leaf $active) +
            '. Only Virtual Desktop has been tested so far.') }
    } elseif (Test-Path -LiteralPath $vdJson -PathType Leaf) {
        $c += @{ Level = 'ok'; Text = 'Virtual Desktop Streamer is installed (its 32-bit OpenXR runtime is found by the mod).' }
    } else {
        $c += @{ Level = 'warn'; Text = 'No 32-bit OpenXR runtime found. Install the Virtual Desktop Streamer app on this PC.' }
    }
    $d3d9 = Join-Path $GameDir 'd3d9.dll'
    if ((Test-Path -LiteralPath $d3d9 -PathType Leaf) -and -not (Test-OurDll $d3d9)) {
        $c += @{ Level = 'warn'; Text = 'Another d3d9.dll (another mod, e.g. ReShade) is there: it is kept aside and put back on uninstall.' }
    }
    $mf = Read-Manifest $GameDir
    if ($mf.Exists) {
        $c += @{ Level = 'info'; Text = ('The VR mod ' + $(if ($mf.Version) { $mf.Version + ' ' }) + 'is installed: Install updates it.') }
    }
    if (Test-Path -LiteralPath (Join-Path $GameDir 'psyvr.ini') -PathType Leaf) {
        if ($ResetSettings) {
            $c += @{ Level = 'info'; Text = 'Your VR settings will be reset to the defaults (untick the box below to keep them).' }
        } else {
            $c += @{ Level = 'info'; Text = 'Your VR settings are kept; any this update must change are changed at the next start.' }
        }
    }
    if (Test-AstraInstalled $GameDir) {
        $c += @{ Level = 'ok'; Text = 'Astralathe is installed: kept as it is.' }
        $bad = @(Get-AstraIniOff $GameDir)
        if ($bad.Count) { $c += @{ Level = 'info'; Text = ('astralathe.ini: ' + ($bad -join ', ') + ' will be turned on (the VR mod needs them).') } }
    } elseif (Test-Path -LiteralPath $AstraSource -PathType Container) {
        $c += @{ Level = 'ok'; Text = 'Astralathe 2.1.1 will be installed (needed: it fixes videos, screen effects and the 4:3 menus).' }
        if (Test-Path -LiteralPath (Join-Path $GameDir 'dsound.dll') -PathType Leaf) {
            $c += @{ Level = 'warn'; Text = 'Another dsound.dll is there: it is kept aside and put back on uninstall.' }
        }
    } else {
        $c += @{ Level = 'warn'; Text = 'This package has no Astralathe folder and Astralathe is not installed: videos, screen effects and menus will look wrong.' }
    }
    foreach ($p in @(Get-PackStates $GameDir)) {
        if (-not $p.On) {
            $c += @{ Level = 'info'; Text = ('Texture pack "' + $p.Name + '" is installed but turned off (tick it in the texture pack list below to turn it on).') }
        } else {
            $c += @{ Level = 'ok'; Text = ('Texture pack installed and on: ' + $p.Name + '.') }
        }
    }
    foreach ($p in @(Get-TexturePatchStates $GameDir)) {
        if ($p.Off) {
            $c += @{ Level = 'info'; Text = ('Texture pack "' + $p.Name + '": "Patch broken HD textures" is off, its broken textures are left as they are.') }
        } elseif ($p.Patched.Count) {
            $c += @{ Level = 'ok'; Text = ('Texture pack "' + $p.Name + '": ' + $p.Patched.Count + ' broken texture(s) patched (a temporary fix until the pack is updated).') }
        }
    }
    # A pack put in ModData (Astralathe's own data folder) is never loaded.
    $md = Join-Path $GameDir 'ModData'
    if (Test-Path -LiteralPath $md -PathType Container) {
        foreach ($d in @(Get-ChildItem -LiteralPath $md -Directory -Force)) {
            if (Test-Path -LiteralPath (Join-Path $d.FullName 'textures') -PathType Container) {
                $c += @{ Level = 'warn'; Text = ('Texture pack "' + $d.Name + '" is in ModData, where Astralathe does not load mods: drop that folder on the texture pack box below to move it.') }
            }
        }
    }
    if ($WantUnpack -and (Get-UnpackState $GameDir) -ne 'unpacked') {
        $free = Get-FreeMB $GameDir
        if ($free -ge 0 -and $free -lt ($UnpackMB + 100)) {
            $c += @{ Level = 'error'; Text = ('Not enough free space to unpack: ' + $free + ' MB free, about ' + $UnpackMB + ' MB needed.') }
        }
    }
    return $c
}

# ---------------------------------------------------------------- manifest
function Read-Manifest([string]$GameDir) {
    $path = Join-Path $GameDir $ManifestName
    $result = @{ Exists = $false; Files = @(); Backup = ''; Astra = $false; Version = '';
                 AstraOurs = $false; AstraFiles = @(); DsoundBackup = '' }
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { return $result }
    $result.Exists = $true
    foreach ($line in [IO.File]::ReadAllLines($path)) {
        if ($line -match '^file:\s*(.+?)\s*$') { $result.Files += $Matches[1] }
        elseif ($line -match '^backup:\s*(.+?)\s*$') { $result.Backup = $Matches[1] }
        elseif ($line -match '^version:\s*(.+?)\s*$') { $result.Version = $Matches[1] }
        elseif ($line -match '^astralathe:\s*yes\s*$') { $result.Astra = $true }
        elseif ($line -match '^astralathe-installed:\s*yes\s*$') { $result.AstraOurs = $true }
        elseif ($line -match '^astralathe-file:\s*(.+?)\s*$') { $result.AstraFiles += $Matches[1] }
        elseif ($line -match '^dsound-backup:\s*(.+?)\s*$') { $result.DsoundBackup = $Matches[1] }
    }
    return $result
}

# A file name in the game folder (or, with -Relative, a path under it) that
# a manifest may name: never outside it, never the game or the player's files.
function Test-SafeName([string]$Name, [switch]$Relative) {
    if (-not $Name) { return $false }
    if ($Relative) {
        if ([IO.Path]::IsPathRooted($Name)) { return $false }
        foreach ($part in ($Name -split '[\\/]')) { if ($part -eq '..' -or $part -eq '.' -or $part -eq '') { return $false } }
        if ($Name -match '^(profiles|workresource)[\\/]') { return $false }
        $leaf = Split-Path -Leaf $Name
    } else {
        if ($Name -ne (Split-Path -Leaf $Name)) { return $false }
        if ($Name -eq '.' -or $Name -eq '..') { return $false }
        $leaf = $Name
    }
    if ($Protected -contains $leaf.ToLowerInvariant()) { return $false }
    return $true
}

# ---------------------------------------------------------------- astralathe
# Settings the VR mod needs that are switched off in astralathe.ini (all are
# on by default, so a missing key is fine).
$AstraNeeded = @(@('Fixes', 'FixScreenEffects'), @('Fixes', 'FixWorldToScreen'), @('Widescreen', 'AutodetectWidescreen'))

function Get-AstraIniOff([string]$GameDir) {
    $ini = Join-Path $GameDir 'astralathe.ini'
    if (-not (Test-Path -LiteralPath $ini -PathType Leaf)) { return @() }
    $off = @()
    $section = ''
    foreach ($line in [IO.File]::ReadAllLines($ini)) {
        if ($line -match '^\s*\[(.+?)\]\s*$') { $section = $Matches[1]; continue }
        foreach ($n in $AstraNeeded) {
            if ($section -eq $n[0] -and $line -match ('^\s*' + $n[1] + '\s*=\s*(\S+)')) {
                if ($Matches[1] -notmatch '^(true|1)$') { $off += $n[1] }
            }
        }
    }
    return $off
}

function Set-AstraIniOn([string]$GameDir) {
    $ini = Join-Path $GameDir 'astralathe.ini'
    $off = @(Get-AstraIniOff $GameDir)
    if (-not $off.Count) { return }
    $lines = [IO.File]::ReadAllLines($ini)
    $section = ''
    for ($i = 0; $i -lt $lines.Count; $i++) {
        if ($lines[$i] -match '^\s*\[(.+?)\]\s*$') { $section = $Matches[1]; continue }
        foreach ($n in $AstraNeeded) {
            if ($section -eq $n[0] -and $lines[$i] -match ('^\s*' + $n[1] + '\s*=')) { $lines[$i] = $n[1] + '=True' }
        }
    }
    [IO.File]::WriteAllLines($ini, $lines)
    Say ('  astralathe.ini: turned on ' + ($off -join ', '))
}

# Copies the package's Astralathe into the game folder. Returns the relative
# paths copied (for the manifest) and the dsound.dll backup name.
function Install-Astralathe([string]$GameDir) {
    $result = @{ Files = @(); DsoundBackup = '' }
    $ds = Join-Path $GameDir 'dsound.dll'
    if (Test-Path -LiteralPath $ds -PathType Leaf) {
        $name = 'dsound.dll.psyvr-backup'
        if (Test-Path -LiteralPath (Join-Path $GameDir $name)) { $name = 'dsound.dll.psyvr-backup-' + (Get-Date -Format 'yyyyMMdd-HHmmss') }
        Move-Item -LiteralPath $ds -Destination (Join-Path $GameDir $name)
        $result.DsoundBackup = $name
        Say ('  Another dsound.dll was in the game folder; kept as ' + $name)
    }
    $srcRoot = (Resolve-Path -LiteralPath $AstraSource).Path.TrimEnd('\')
    foreach ($f in @(Get-ChildItem -LiteralPath $srcRoot -Recurse -File -Force)) {
        $rel = $f.FullName.Substring($srcRoot.Length + 1)
        $dst = Join-Path $GameDir $rel
        $dir = Split-Path $dst
        if (-not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
        Copy-Item -LiteralPath $f.FullName -Destination $dst -Force
        try { Unblock-File -LiteralPath $dst } catch { }
        $result.Files += $rel
    }
    Say ('  Astralathe 2.1.1 (' + $result.Files.Count + ' files)')
    return $result
}

# Astralathe's one-time unpack (Astralathe_CobwebDuster.exe, in its own
# console window: it asks "Proceed?" and the player presses 1). Without it,
# an empty native_assets folder tells Astralathe not to ask at game start.
function Invoke-Unpack([string]$GameDir) {
    $exe = Join-Path $GameDir 'Astralathe_CobwebDuster.exe'
    if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { Say '  Astralathe_CobwebDuster.exe not found: cannot unpack.'; return $false }
    $na = Join-Path $GameDir 'native_assets'
    if ((Get-UnpackState $GameDir) -eq 'skipped') { Remove-Item -LiteralPath $na -Force }
    Say ('Unpacking the game''s files for texture packs (about ' + $UnpackMB + ' MB, about 2 minutes).')
    Say '  A window opens and asks "Proceed?": press 1 there.'
    $p = Start-Process -FilePath $exe -WorkingDirectory $GameDir -PassThru
    while (-not $p.HasExited) {
        if ($script:LogBox) { [System.Windows.Forms.Application]::DoEvents() }
        Start-Sleep -Milliseconds 200
    }
    $state = Get-UnpackState $GameDir
    if ($state -eq 'unpacked') { Say '  Unpacked.'; return $true }
    if ($state -eq 'none') { New-Item -ItemType Directory -Force -Path $na | Out-Null }
    Say '  Not unpacked (you can do it later: run the installer again).'
    return $false
}

# ------------------------------------------------------------ texture packs
# An HD texture pack is an Astralathe mod: a folder in ModResource with a
# textures folder inside, laid out like the game's own (native_assets\textures).
# Built around Shibanauts HD Mod, the one pack tested: its download (a .7z) is
# one folder, "Shibanauts HD Mod", holding textures\ and no mod.json. Astralathe
# 2.1.1 loads a folder without mod.json as a "legacy" mod (its ID is the folder
# name) and turns on any mod not yet in astralathe_mods.txt (ModFS.cpp,
# LoadAllModData / InitLoadOrder), so no mod.json is written; the folder's line
# in astralathe_mods.txt is set to 1 so a pack turned off earlier is on again.
$PackUrl = 'https://www.nexusmods.com/psychonauts/mods/21'
$PackStaging = 'psyvr-texturepack-tmp'
$PackExts = @('.zip', '.7z', '.rar')

function Format-Size([double]$Bytes) {
    if ($Bytes -ge 1GB) { return ('{0:N1} GB' -f ($Bytes / 1GB)) }
    return ('{0:N0} MB' -f [math]::Ceiling($Bytes / 1MB))
}

function Get-SevenZip {
    foreach ($k in @('HKLM:\SOFTWARE\7-Zip', 'HKCU:\SOFTWARE\7-Zip', 'HKLM:\SOFTWARE\WOW6432Node\7-Zip')) {
        try {
            $p = [string](Get-ItemProperty -Path $k -Name 'Path' -ErrorAction Stop).Path
            if ($p -and (Test-Path -LiteralPath (Join-Path $p '7z.exe') -PathType Leaf)) { return (Join-Path $p '7z.exe') }
        } catch { }
    }
    foreach ($d in @($env:ProgramW6432, $env:ProgramFiles, ${env:ProgramFiles(x86)})) {
        if ($d -and (Test-Path -LiteralPath (Join-Path $d '7-Zip\7z.exe') -PathType Leaf)) { return (Join-Path $d '7-Zip\7z.exe') }
    }
    return ''
}

# An archive's entries -> @{ Tool ('tar' or the path to 7z.exe); Entries
# (@{ Path ('/'-separated); Size; Dir }); Error }. Windows' own tar (bsdtar)
# reads zip everywhere and 7z / rar on Windows 11; 7-Zip, if installed, is the
# fallback.
function Get-ArchiveEntries([string]$Path) {
    $tar = Join-Path $env:WINDIR 'System32\tar.exe'
    if (Test-Path -LiteralPath $tar -PathType Leaf) {
        $out = @(& $tar -tvf $Path 2>$null)
        if ($LASTEXITCODE -eq 0 -and $out.Count) {
            $list = New-Object System.Collections.ArrayList
            foreach ($l in $out) {
                # mode links uid gid size month day time-or-year name
                if ($l -match '^(\S+)\s+\S+\s+\S+\s+\S+\s+(\d+)\s+\S+\s+\S+\s+\S+ (.+)$') {
                    [void]$list.Add(@{ Path = $Matches[3]; Size = [int64]$Matches[2]; Dir = ($Matches[1].StartsWith('d') -or $Matches[3].EndsWith('/')) })
                }
            }
            if ($list.Count) { return @{ Tool = 'tar'; Entries = $list; Error = '' } }
        }
    }
    $sz = Get-SevenZip
    if ($sz) {
        $out = @(& $sz l -ba -slt $Path 2>$null)
        if ($LASTEXITCODE -eq 0) {
            $list = New-Object System.Collections.ArrayList
            $cur = $null
            foreach ($l in $out) {
                if ($l -match '^Path = (.+)$') { $cur = @{ Path = $Matches[1].Replace('\', '/'); Size = [int64]0; Dir = $false }; [void]$list.Add($cur) }
                elseif ($cur -and $l -match '^Size = (\d+)$') { $cur.Size = [int64]$Matches[1] }
                elseif ($cur -and $l -match '^Folder = \+') { $cur.Dir = $true }
                elseif ($cur -and $l -match '^Attributes = D') { $cur.Dir = $true }
            }
            if ($list.Count) { return @{ Tool = $sz; Entries = $list; Error = '' } }
        }
    }
    return @{ Tool = ''; Entries = @(); Error = ('Windows could not open "' + (Split-Path -Leaf $Path) + '" (a 7z or rar needs Windows 11 or 7-Zip). ' +
        'Extract it yourself (right-click it, Extract All, or 7-Zip) and drop the extracted folder instead.') }
}

# What a dropped file or folder holds, worked out before anything is changed:
# @{ Error; Kind ('folder', 'archive'); Source; Tool; Prefix (the pack's folder
# inside, '/'-separated, '' when textures is at the top); Name (the folder it
# gets in ModResource); Textures (.dds count); Files; Bytes; ModJsonId }.
# The pack's folder is the one holding a folder named "textures" (any case)
# with .dds files in it, at the top or at most two folders down; exactly one
# such folder must exist.
function Get-PackInfo([string]$Text) {
    $p = ([string]$Text).Trim().Trim('"').Trim()
    $r = @{ Error = ''; Kind = ''; Source = ''; Tool = ''; Prefix = ''; Name = ''; Textures = 0; Files = 0; Bytes = [int64]0; ModJsonId = '' }
    if (-not $p) { $r.Error = 'Drop the texture pack (its .zip / .7z, or its extracted folder), or paste its path.'; return $r }
    try { $p = [IO.Path]::GetFullPath([Environment]::ExpandEnvironmentVariables($p)).TrimEnd('\') }
    catch { $r.Error = ('"' + $p + '" is not a valid path.'); return $r }
    $entries = New-Object System.Collections.ArrayList
    if (Test-Path -LiteralPath $p -PathType Container) {
        $r.Kind = 'folder'
        $root = New-Object IO.DirectoryInfo($p)
        foreach ($f in $root.EnumerateFiles('*', [IO.SearchOption]::AllDirectories)) {
            [void]$entries.Add(@{ Path = $f.FullName.Substring($p.Length + 1).Replace('\', '/'); Size = $f.Length; Dir = $false })
        }
    } elseif (Test-Path -LiteralPath $p -PathType Leaf) {
        $ext = [IO.Path]::GetExtension($p).ToLowerInvariant()
        if ($PackExts -notcontains $ext) {
            $r.Error = ('"' + (Split-Path -Leaf $p) + '" is not a .zip, .7z or .rar. Drop the pack''s download, or the folder it extracts to.')
            return $r
        }
        $r.Kind = 'archive'
        $a = Get-ArchiveEntries $p
        if ($a.Error) { $r.Error = $a.Error; return $r }
        $r.Tool = $a.Tool
        $entries = $a.Entries
    } else { $r.Error = ('"' + $p + '" does not exist.'); return $r }
    $r.Source = $p

    $found = @{}
    foreach ($e in $entries) {
        $segs = @(($e.Path.TrimStart('.', '/') -split '/') | Where-Object { $_ -ne '' })
        if ($segs -contains '..') { $r.Error = 'The archive has paths that point outside it; it is not installed.'; return $r }
        if (-not $e.Dir) { $r.Files++; $r.Bytes += $e.Size }
        for ($i = 0; $i -lt [Math]::Min($segs.Count - 1, 3); $i++) {
            if ($segs[$i] -ieq 'textures') {
                $pre = $(if ($i) { $segs[0..($i - 1)] -join '/' } else { '' })
                if (-not $found.ContainsKey($pre)) { $found[$pre] = 0 }
                if (-not $e.Dir -and $segs[-1] -like '*.dds') { $found[$pre]++ }
                break
            }
        }
        if (-not $e.Dir -and $segs.Count -le 3 -and $segs[-1] -ieq 'mod.json') { $r.ModJsonId = 'check' }
    }
    $packs = @($found.Keys | Where-Object { $found[$_] -gt 0 })
    $what = $(if ($r.Kind -eq 'folder') { 'This folder' } else { 'This archive' })
    if (-not $packs.Count) {
        $r.Error = ($what + ' has no texture pack in it: no "textures" folder with .dds files was found ' +
            '(at the top or up to two folders down). For Shibanauts HD Mod, drop its downloaded .7z, or the "Shibanauts HD Mod" folder it extracts to.')
        return $r
    }
    if ($packs.Count -gt 1) {
        $r.Error = ($what + ' holds more than one texture pack (' + (($packs | ForEach-Object { if ($_) { $_ } else { '(top)' } }) -join ', ') +
            '). Drop one pack''s folder at a time.')
        return $r
    }
    $r.Prefix = $packs[0]
    $r.Textures = $found[$r.Prefix]

    # Its folder name in ModResource: the pack's own folder; for a folder or an
    # archive with textures at the top, the dropped folder's name, or the
    # archive's name up to " - " (download sites add a version and date there).
    if ($r.Prefix) { $name = ($r.Prefix -split '/')[-1] }
    elseif ($r.Kind -eq 'folder') { $name = Split-Path -Leaf $p }
    else {
        $name = [IO.Path]::GetFileNameWithoutExtension($p)
        if ($name -match '^(.+?)\s+-\s') { $name = $Matches[1] }
    }
    foreach ($ch in ([IO.Path]::GetInvalidFileNameChars() + [char]',')) { $name = $name.Replace([string]$ch, ' ') }
    $name = ($name -replace '\s+', ' ').Trim().TrimEnd('.')
    if (-not $name -or $name -ieq 'PsyVR' -or $name -ieq 'textures') { $name = 'Texture pack' }
    $r.Name = $name

    if ($r.ModJsonId) {
        $r.ModJsonId = ''
        $mj = ''
        if ($r.Kind -eq 'folder') {
            $mjPath = Join-Path (Join-Path $p ($r.Prefix.Replace('/', '\'))) 'mod.json'
            if (Test-Path -LiteralPath $mjPath -PathType Leaf) { $mj = [IO.File]::ReadAllText($mjPath) }
        }
        if ($mj -match '"id"\s*:\s*"([^"]+)"') { $r.ModJsonId = $Matches[1] }
    }
    return $r
}

# Folders in ModResource (not ours) that hold a texture pack.
function Get-TexturePacks([string]$GameDir) {
    $mr = Join-Path $GameDir 'ModResource'
    if (-not (Test-Path -LiteralPath $mr -PathType Container)) { return @() }
    return @(Get-ChildItem -LiteralPath $mr -Directory -Force | Where-Object {
        $_.Name -ne 'PsyVR' -and (Test-Path -LiteralPath (Join-Path $_.FullName 'textures') -PathType Container) })
}

function Get-ModJsonId([string]$Dir) {
    $mj = Join-Path $Dir 'mod.json'
    if (-not (Test-Path -LiteralPath $mj -PathType Leaf)) { return '' }
    try { if ([IO.File]::ReadAllText($mj) -match '"id"\s*:\s*"([^"]+)"') { return $Matches[1] } } catch { }
    return ''
}

# An earlier copy of the same pack, replaced by the new one: the same folder
# name, the same mod.json id, or (Shibanauts HD Mod, installed by hand under
# other names such as ShibanautsHD) both names starting with "shibanauts".
function Get-SamePacks([string]$GameDir, $Info) {
    $norm = { param($s) ($s -replace '[^A-Za-z0-9]', '').ToLowerInvariant() }
    $newN = & $norm $Info.Name
    $out = @()
    foreach ($d in @(Get-TexturePacks $GameDir) + @(Get-Item -LiteralPath (Join-Path $GameDir ('ModResource\' + $Info.Name)) -ErrorAction SilentlyContinue)) {
        if (-not $d) { continue }
        if ($out | Where-Object { $_.FullName -eq $d.FullName }) { continue }
        $oldN = & $norm $d.Name
        $id = Get-ModJsonId $d.FullName
        if ($d.Name -ieq $Info.Name -or ($Info.ModJsonId -and $id -eq $Info.ModJsonId) -or
            ($newN.StartsWith('shibanauts') -and $oldN.StartsWith('shibanauts'))) { $out += $d }
    }
    return $out
}

function Get-DirBytes([string]$Dir) {
    $n = [int64]0
    try { foreach ($f in (New-Object IO.DirectoryInfo($Dir)).EnumerateFiles('*', [IO.SearchOption]::AllDirectories)) { $n += $f.Length } } catch { }
    return $n
}

# The plan for a pack, shown before it is done: @{ Error; Info; Replace
# (folders removed); Target; Move (the source is in the game folder: moved,
# not copied) }.
function Get-PackPlan([string]$GameDir, [string]$Text) {
    $plan = @{ Error = ''; Info = $null; Replace = @(); Target = ''; Move = $false }
    if (-not (Test-AstraInstalled $GameDir)) { $plan.Error = 'Astralathe is not installed in this game folder: install the VR mod first (it brings Astralathe).'; return $plan }
    $mr = Join-Path $GameDir 'ModResource'
    try { $given = [IO.Path]::GetFullPath(([string]$Text).Trim().Trim('"').Trim()).TrimEnd('\') } catch { $given = '' }
    if ($given -and ($given -ieq $GameDir.TrimEnd('\') -or $given -ieq $mr -or $given -ieq (Join-Path $GameDir 'ModData') -or
        ($given + '\').StartsWith(($GameDir.TrimEnd('\') + '\native_assets\'), 'OrdinalIgnoreCase') -or
        ($given + '\').StartsWith(($mr + '\PsyVR\'), 'OrdinalIgnoreCase'))) {
        $plan.Error = 'That folder is part of the game or the VR mod, not a texture pack. Drop the pack''s own folder (the one that holds "textures").'
        return $plan
    }
    $info = Get-PackInfo $Text
    $plan.Info = $info
    if ($info.Error) { $plan.Error = $info.Error; return $plan }
    $plan.Target = Join-Path $mr $info.Name
    $src = $info.Source
    $gd = $GameDir.TrimEnd('\') + '\'
    if ($info.Kind -eq 'folder') {
        $packDir = $(if ($info.Prefix) { Join-Path $src $info.Prefix.Replace('/', '\') } else { $src })
        if ($packDir -ieq $plan.Target) { return $plan }  # already in place: only turned on
        $plan.Move = ($src + '\').StartsWith($gd, 'OrdinalIgnoreCase')
    }
    # Never remove the folder being installed from.
    $plan.Replace = @(Get-SamePacks $GameDir $info | Where-Object { -not (($src + '\').StartsWith(($_.FullName + '\'), 'OrdinalIgnoreCase')) })
    if (-not $plan.Move) {
        $free = Get-FreeMB $GameDir
        $freed = [int64]0
        foreach ($d in $plan.Replace) { $freed += Get-DirBytes $d.FullName }
        $needMB = [math]::Ceiling(($info.Bytes - $freed) / 1MB) + 500
        if ($free -ge 0 -and $free -lt $needMB) {
            $plan.Error = ('Not enough free space on the game''s drive: the pack needs about ' + (Format-Size $info.Bytes) +
                ', and ' + (Format-Size ($free * 1MB)) + ' is free.')
        }
    }
    return $plan
}

function Get-PackPlanText($Plan) {
    $i = $Plan.Info
    $t = ('Texture pack: ' + $i.Name + ' (' + $i.Textures + ' textures, ' + (Format-Size $i.Bytes) + ')') + "`r`n"
    $t += ('From: ' + $i.Source) + "`r`n"
    $t += ('Into: ' + $Plan.Target)
    if ($Plan.Move) { $t += "`r`n(moved there: it is already in the game folder)" }
    foreach ($d in $Plan.Replace) { $t += "`r`n" + ('Replaces: ' + $d.FullName) }
    return $t
}

# Runs a hidden process (keeps the window responsive); every 10 seconds says
# how many files are in $CountDir so far.
function Wait-Tool([string]$Exe, [string]$ArgLine, [string]$CountDir, [int]$Total) {
    $p = Start-Process -FilePath $Exe -ArgumentList $ArgLine -WindowStyle Hidden -PassThru
    $null = $p.Handle
    $next = (Get-Date).AddSeconds(10)
    while (-not $p.HasExited) {
        if ($script:LogBox) { [System.Windows.Forms.Application]::DoEvents() }
        Start-Sleep -Milliseconds 200
        if ($CountDir -and (Get-Date) -gt $next) {
            $n = 0
            try { $n = @([IO.Directory]::EnumerateFiles($CountDir, '*', [IO.SearchOption]::AllDirectories)).Count } catch { }
            Say ('    ' + $n + ' of ' + $Total + ' files...')
            $next = (Get-Date).AddSeconds(10)
        }
    }
    $p.WaitForExit()
    return $p.ExitCode
}

# astralathe_mods.txt ("<folder>,1|0" per line, the load order): the pack's
# folder on (added at the end if missing), lines of removed folders dropped.
function Set-AstraModOn([string]$GameDir, [string]$Folder, [string[]]$Removed) {
    $f = Join-Path $GameDir 'astralathe_mods.txt'
    $lines = @()
    if (Test-Path -LiteralPath $f -PathType Leaf) { $lines = @([IO.File]::ReadAllLines($f) | Where-Object { $_ -ne '' }) }
    $out = @(); $done = $false
    foreach ($l in $lines) {
        $n = ($l -split ',', 2)[0]
        if ($n -ceq $Folder) { if (-not $done) { $out += ($Folder + ',1'); $done = $true }; continue }
        if ($Removed -ccontains $n) { continue }
        $out += $l
    }
    if (-not $done) { $out += ($Folder + ',1') }
    [IO.File]::WriteAllText($f, (($out -join "`r`n") + "`r`n"))
}

# The installed packs and whether Astralathe loads them: a folder missing
# from astralathe_mods.txt is on (Astralathe adds new mods turned on).
function Get-PackStates([string]$GameDir) {
    $f = Join-Path $GameDir 'astralathe_mods.txt'
    $lines = @()
    if (Test-Path -LiteralPath $f -PathType Leaf) { $lines = @([IO.File]::ReadAllLines($f)) }
    $out = @()
    foreach ($d in @(Get-TexturePacks $GameDir)) {
        $out += [pscustomobject]@{ Name = $d.Name; On = -not ($lines -ccontains ($d.Name + ',0')) }
    }
    return $out
}

# Turns one installed pack on or off in astralathe_mods.txt, keeping the load
# order; the pack's files are not touched. Astralathe reads the list at the
# game's start, so the game must be closed.
function Set-PackState([string]$GameDir, [string]$Folder, [bool]$On) {
    if (-not (Get-TexturePacks $GameDir | Where-Object { $_.Name -ceq $Folder })) {
        Say ('No texture pack "' + $Folder + '" in ModResource.'); return $false
    }
    $f = Join-Path $GameDir 'astralathe_mods.txt'
    $lines = @()
    if (Test-Path -LiteralPath $f -PathType Leaf) { $lines = @([IO.File]::ReadAllLines($f) | Where-Object { $_ -ne '' }) }
    $want = $Folder + $(if ($On) { ',1' } else { ',0' })
    $out = @(); $done = $false
    foreach ($l in $lines) {
        if (($l -split ',', 2)[0] -ceq $Folder) { if (-not $done) { $out += $want; $done = $true }; continue }
        $out += $l
    }
    if (-not $done) { $out += $want }
    [IO.File]::WriteAllText($f, (($out -join "`r`n") + "`r`n"))
    Say ('Texture pack "' + $Folder + '" turned ' + $(if ($On) { 'on' } else { 'off (its files are kept)' }) + ' (astralathe_mods.txt: ' + $want + ').')
    return $true
}

# Start-up logo video: 'playing', 'skipped' (renamed by this installer) or
# 'none' (no such video in this copy of the game).
function Get-IntroState([string]$GameDir) {
    $dir = Join-Path $GameDir $IntroDir
    $on = $false; $off = $false
    foreach ($v in $IntroVideos) {
        if (Test-Path -LiteralPath (Join-Path $dir $v) -PathType Leaf) { $on = $true }
        if (Test-Path -LiteralPath (Join-Path $dir ($v + $IntroOff)) -PathType Leaf) { $off = $true }
    }
    if ($on) { return 'playing' }
    if ($off) { return 'skipped' }
    return 'none'
}

# Renames the logo videos out of the way (the game then skips them) or back.
# Nothing is deleted; a name already taken is left alone.
function Set-IntroSkip([string]$GameDir, [bool]$Skip) {
    $dir = Join-Path $GameDir $IntroDir
    $n = 0
    foreach ($v in $IntroVideos) {
        $video = Join-Path $dir $v
        $parked = $video + $IntroOff
        $from = $(if ($Skip) { $video } else { $parked })
        $to = $(if ($Skip) { $parked } else { $video })
        if ((Test-Path -LiteralPath $from -PathType Leaf) -and -not (Test-Path -LiteralPath $to)) {
            Move-Item -LiteralPath $from -Destination $to
            $n++
        }
    }
    if ($n) { Say $(if ($Skip) { 'Start-up logo video skipped (renamed to .bik' + $IntroOff + ').' } else { 'Start-up logo video put back.' }) }
    return $true
}

# -PackSwitch "<folder>,0|1" (pack folder names never hold a comma).
function Split-PackSwitch([string]$Text) {
    if ($Text -match '^(.+),([01])$') { return [pscustomobject]@{ Name = $Matches[1]; On = $Matches[2] -eq '1' } }
    return $null
}

# ----------------------------------------------------- texture pack patch
# Some pack textures are uncompressed 32-bit RGB with no alpha channel
# (X8R8G8B8, the unused byte 0). The game loads them as if that byte were
# alpha, so they draw as fully see-through and the sky shows magenta: in
# Shibanauts HD Mod Final 1.1, AS_Asylum\AS_Skybox_clouds01/02 turn the
# Asylum sky purple (docs/findings.md, 2026-12-08). The patch rewrites such a
# file as A8R8G8B8 with alpha 255, the same picture ("X" means opaque), only
# for the files the game loads (all of them while native_assets is not
# unpacked). It is exact both ways: only files whose unused byte is 0
# everywhere are patched, and putting one back sets it to 0 again, so no copy
# is kept. psyvr-patched-textures.txt in the pack's folder lists what was
# patched; psyvr-patch-off.txt there means the player turned the patch off
# for that pack (Update / repair then leaves it alone). A temporary fix until
# the pack is updated; uninstall leaves the pack as it is.
$PatchList = 'psyvr-patched-textures.txt'
$PatchOffMark = 'psyvr-patch-off.txt'
$DdsSource = @'
using System;
using System.IO;
using System.Collections.Generic;
public static class PsyVrDds {
    // 1: 32-bit RGB with no alpha channel (X8R8G8B8); 2: the same layout with
    // an alpha channel (A8R8G8B8); 0: anything else.
    public static int Kind(byte[] h) {
        if (h.Length < 128 || h[0] != 0x44 || h[1] != 0x44 || h[2] != 0x53 || h[3] != 0x20) return 0;
        uint fl = BitConverter.ToUInt32(h, 80);
        if ((fl & 0x4) != 0 || (fl & 0x40) == 0 || BitConverter.ToUInt32(h, 88) != 32) return 0;
        if (BitConverter.ToUInt32(h, 92) != 0xff0000u || BitConverter.ToUInt32(h, 96) != 0xff00u ||
            BitConverter.ToUInt32(h, 100) != 0xffu) return 0;
        uint a = BitConverter.ToUInt32(h, 104);
        if ((fl & 0x1) == 0 && a == 0) return 1;
        if ((fl & 0x1) != 0 && a == 0xff000000u) return 2;
        return 0;
    }
    public static string[] FindNoAlpha(string dir) {
        List<string> list = new List<string>();
        if (!Directory.Exists(dir)) return list.ToArray();
        byte[] h = new byte[128];
        foreach (string f in Directory.EnumerateFiles(dir, "*.dds", SearchOption.AllDirectories)) {
            try {
                using (FileStream s = new FileStream(f, FileMode.Open, FileAccess.Read, FileShare.Read)) {
                    if (s.Read(h, 0, 128) == 128 && Kind(h) == 1) list.Add(f);
                }
            } catch (IOException) { } catch (UnauthorizedAccessException) { }
        }
        return list.ToArray();
    }
    // Writes src to dst as A8R8G8B8 with alpha 255 (toOpaque) or back as
    // X8R8G8B8 with the byte 0. False, and nothing written, when src is not in
    // the expected state (another format, or a pixel's fourth byte not 0 / 255).
    public static bool Convert(string src, string dst, bool toOpaque) {
        byte[] d = File.ReadAllBytes(src);
        if (Kind(d) != (toOpaque ? 1 : 2) || (d.Length - 128) % 4 != 0) return false;
        byte want = toOpaque ? (byte)0 : (byte)255;
        byte put = toOpaque ? (byte)255 : (byte)0;
        for (int i = 131; i < d.Length; i += 4) if (d[i] != want) return false;
        for (int i = 131; i < d.Length; i += 4) d[i] = put;
        uint fl = BitConverter.ToUInt32(d, 80);
        fl = toOpaque ? (fl | 1u) : (fl & ~1u);
        Array.Copy(BitConverter.GetBytes(fl), 0, d, 80, 4);
        Array.Copy(BitConverter.GetBytes(toOpaque ? 0xff000000u : 0u), 0, d, 104, 4);
        File.WriteAllBytes(dst, d);
        return true;
    }
}
'@

function Initialize-DdsTool {
    if (-not ('PsyVrDds' -as [type])) { Add-Type -TypeDefinition $DdsSource -Language CSharp }
}

# Each installed pack: @{ Name; Dir; Off (the player turned the patch off);
# Patched (paths under textures\ this installer patched) }. Only reads the two
# small files, so the window can show it at every refresh.
function Get-TexturePatchStates([string]$GameDir) {
    $out = @()
    foreach ($d in @(Get-TexturePacks $GameDir)) {
        $list = Join-Path $d.FullName $PatchList
        $patched = @()
        if (Test-Path -LiteralPath $list -PathType Leaf) { $patched = @([IO.File]::ReadAllLines($list) | Where-Object { $_ -ne '' }) }
        $out += [pscustomobject]@{
            Name = $d.Name; Dir = $d.FullName; Patched = $patched
            Off = Test-Path -LiteralPath (Join-Path $d.FullName $PatchOffMark) -PathType Leaf
        }
    }
    return $out
}

# The pack's textures still without alpha (paths under textures\), among those
# the game loads. Reads every header: a few seconds for a 10,000-file pack
# (over 10 s when the disk has not read them lately), so only when patching.
function Find-BrokenTextures([string]$GameDir, [string]$PackDir) {
    Initialize-DdsTool
    $nat = Join-Path $GameDir 'native_assets\textures'
    $hasNat = Test-Path -LiteralPath $nat -PathType Container
    $tex = Join-Path $PackDir 'textures'
    $broken = @()
    foreach ($f in [PsyVrDds]::FindNoAlpha($tex)) {
        $rel = $f.Substring($tex.Length).TrimStart('\')
        if ($hasNat -and -not (Test-Path -LiteralPath (Join-Path $nat $rel) -PathType Leaf)) { continue }
        $broken += $rel
    }
    return $broken
}

# Patches ($On) or puts back the broken textures of every installed pack, or
# of the one named. Putting back also marks the pack as turned off. -Auto
# (Update / repair): only packs the patch is not turned off for, and quiet
# when there is nothing to patch.
function Set-TexturePatch([string]$GameDir, [bool]$On, [string]$Only = '', [switch]$Auto) {
    foreach ($p in @(Get-TexturePatchStates $GameDir)) {
        if ($Only -and $p.Name -cne $Only) { continue }
        if ($Auto -and $p.Off) { continue }
        $tex = Join-Path $p.Dir 'textures'
        $list = Join-Path $p.Dir $PatchList
        $mark = Join-Path $p.Dir $PatchOffMark
        $done = New-Object System.Collections.Generic.List[string]
        foreach ($r in $p.Patched) { if (-not $done.Contains($r)) { $done.Add($r) } }
        $n = 0
        try {
            if ($On) {
                if (Test-Path -LiteralPath $mark) { Remove-Item -LiteralPath $mark -Force }
                Say ('Checking texture pack "' + $p.Name + '" for broken textures (can take a few seconds)...')
                $broken = @(Find-BrokenTextures $GameDir $p.Dir)
                foreach ($r in $broken) {
                    $f = Join-Path $tex $r
                    $tmp = $f + '.psyvr-tmp'
                    if ([PsyVrDds]::Convert($f, $tmp, $true)) {
                        Move-Item -LiteralPath $tmp -Destination $f -Force
                        if (-not $done.Contains($r)) { $done.Add($r) }
                        $n++
                    } else { Say ('  not patched (not the expected content): ' + $r) }
                }
                if ($n) { Say ('Texture pack "' + $p.Name + '": patched ' + $n + ' broken texture(s) (saved without an alpha channel, like the purple Asylum sky in Shibanauts HD Mod). A temporary fix until the pack is updated.') }
                elseif (-not $broken.Count) { Say ('  none to patch' + $(if ($done.Count) { ' (' + $done.Count + ' patched earlier).' } else { '.' })) }
            } else {
                [IO.File]::WriteAllText($mark, ("Psychonauts VR installer: ""Patch broken HD textures"" is off for this pack.`r`n" +
                    "Tick it in the installer (or delete this file and run Update / repair) to patch again.`r`n"))
                foreach ($r in @($done)) {
                    $f = Join-Path $tex $r
                    $tmp = $f + '.psyvr-tmp'
                    if ((Test-Path -LiteralPath $f -PathType Leaf) -and [PsyVrDds]::Convert($f, $tmp, $false)) {
                        Move-Item -LiteralPath $tmp -Destination $f -Force
                        $n++
                    } else { Say ('  left as it is (changed since it was patched): ' + $r) }
                    [void]$done.Remove($r)
                }
                Say ('Texture pack "' + $p.Name + '": patch off' + $(if ($n) { ', ' + $n + ' texture(s) put back as the pack has them.' } else { '.' }))
            }
        } finally {
            if ($done.Count) { [IO.File]::WriteAllLines($list, $done.ToArray()) }
            elseif (Test-Path -LiteralPath $list) { Remove-Item -LiteralPath $list -Force }
        }
    }
}

function Install-TexturePack([string]$GameDir, [string]$Text, [bool]$DoUnpack, [bool]$Patch = $true) {
    $plan = Get-PackPlan $GameDir $Text
    if ($plan.Error) { Say ('Texture pack not installed: ' + $plan.Error); return $false }
    $info = $plan.Info
    Say 'Installing a texture pack.'
    foreach ($l in ((Get-PackPlanText $plan) -split "`r`n")) { Say ('  ' + $l) }
    $mr = Join-Path $GameDir 'ModResource'
    if (-not (Test-Path -LiteralPath $mr)) { New-Item -ItemType Directory -Force -Path $mr | Out-Null }
    $packDir = ''
    if ($info.Kind -eq 'folder') { $packDir = $(if ($info.Prefix) { Join-Path $info.Source $info.Prefix.Replace('/', '\') } else { $info.Source }) }
    $inPlace = $packDir -and ($packDir -ieq $plan.Target)

    $removed = @()
    foreach ($d in $plan.Replace) {
        if ($inPlace -and $d.FullName -ieq $plan.Target) { continue }
        Say ('  removing the earlier copy: ' + $d.FullName)
        Remove-Item -LiteralPath $d.FullName -Recurse -Force
        $removed += $d.Name
    }

    if ($inPlace) {
        Say '  It is already in ModResource.'
    } elseif ($info.Kind -eq 'folder' -and $plan.Move) {
        Move-Item -LiteralPath $packDir -Destination $plan.Target
        Say '  moved.'
    } elseif ($info.Kind -eq 'folder') {
        Say ('  copying ' + $info.Files + ' files...')
        $code = Wait-Tool (Join-Path $env:WINDIR 'System32\robocopy.exe') ('"' + $packDir + '" "' + $plan.Target + '" /E /R:1 /W:1 /NFL /NDL /NJH /NJS /NP') $plan.Target $info.Files
        if ($code -ge 8) { throw ('Copying the pack failed (robocopy code ' + $code + '). ' + $plan.Target + ' may be incomplete: install the pack again.') }
    } else {
        $stage = Join-Path $GameDir $PackStaging
        if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
        New-Item -ItemType Directory -Force -Path $stage | Out-Null
        Say ('  extracting ' + $info.Files + ' files (' + (Format-Size $info.Bytes) + '; a large pack takes several minutes)...')
        try {
            if ($info.Tool -eq 'tar') {
                $code = Wait-Tool (Join-Path $env:WINDIR 'System32\tar.exe') ('-xf "' + $info.Source + '" -C "' + $stage + '"') $stage $info.Files
            } else {
                $code = Wait-Tool $info.Tool ('x -y -bd "-o' + $stage + '" "' + $info.Source + '"') $stage $info.Files
            }
            if ($code -ne 0) { throw ('Extracting the pack failed (exit code ' + $code + '); nothing was installed. Is the download complete?') }
            $from = $(if ($info.Prefix) { Join-Path $stage $info.Prefix.Replace('/', '\') } else { $stage })
            if ($info.Prefix) { Move-Item -LiteralPath $from -Destination $plan.Target }
            else { Move-Item -LiteralPath $stage -Destination $plan.Target }
        } finally {
            if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue }
        }
    }
    Set-AstraModOn $GameDir $info.Name $removed
    Say ('  turned on in Astralathe''s mod list (astralathe_mods.txt: ' + $info.Name + ',1)')
    $n = @(Get-ChildItem -LiteralPath (Join-Path $plan.Target 'textures') -Recurse -File -Filter '*.dds' -Force).Count
    Say ('  Installed: ' + $n + ' textures in ' + $plan.Target)
    try { Set-TexturePatch $GameDir $Patch $info.Name } catch { Say ('  (patching the pack''s broken textures failed: ' + $_.Exception.Message + ')') }
    if ((Get-UnpackState $GameDir) -ne 'unpacked') {
        if ($DoUnpack) { [void](Invoke-Unpack $GameDir) }
        else { Say '  The game''s files are not unpacked yet, which texture packs need: click "Unpack for texture packs".' }
    }
    Say '  At the next start astralathe.log should list the pack ("Mod ... enabled!").'
    return $true
}

# ----------------------------------------------------------------- install
function Restore-DisplaySettings([string]$GameDir) {
    $ds = Join-Path $GameDir 'DisplaySettings.ini'
    $bk = Join-Path $GameDir 'DisplaySettings.ini.psyvr-backup'
    $mk = Join-Path $GameDir 'DisplaySettings.ini.psyvr-created'
    if (Test-Path -LiteralPath $bk -PathType Leaf) {
        Move-Item -LiteralPath $bk -Destination $ds -Force
        Say '  restored: DisplaySettings.ini (your resolution settings from before the mod)'
    } elseif (Test-Path -LiteralPath $mk -PathType Leaf) {
        if (Test-Path -LiteralPath $ds -PathType Leaf) { Remove-Item -LiteralPath $ds -Force }
        Say '  removed: DisplaySettings.ini (the mod had created it; the game makes a new one)'
    }
    if (Test-Path -LiteralPath $mk -PathType Leaf) { Remove-Item -LiteralPath $mk -Force }
}

# Diagnostic package: everything of the mod's and Astralathe's goes, so the
# install that follows starts from a stock game folder (saves, Psychonauts.exe
# and other Astralathe mods stay; with other mods Astralathe stays too).
function Invoke-CleanSlate([string]$GameDir) {
    Say 'Diagnostic build: removing every earlier copy of the VR mod and Astralathe first.'
    $mf = Read-Manifest $GameDir
    foreach ($n in $KnownFiles) {
        $p = Join-Path $GameDir $n
        if (-not (Test-Path -LiteralPath $p -PathType Leaf)) { continue }
        if ($n -eq 'd3d9.dll' -and -not (Test-OurDll $p)) { Say '  kept: d3d9.dll (not this mod''s)'; continue }
        Remove-Item -LiteralPath $p -Force
        Say ('  removed: ' + $n)
    }
    $astra = Join-Path $GameDir $AstraDir
    if (Test-Path -LiteralPath $astra -PathType Container) { Remove-Item -LiteralPath $astra -Recurse -Force; Say ('  removed: ' + $AstraDir) }
    Restore-DisplaySettings $GameDir
    [void](Set-IntroSkip $GameDir $false)
    $others = @(Get-OtherAstraMods $GameDir)
    if ($others.Count) {
        Say ('  kept: Astralathe, because ModResource has other mods: ' + ($others -join ', '))
    } elseif (Test-Path -LiteralPath $AstraSource -PathType Container) {
        $srcRoot = (Resolve-Path -LiteralPath $AstraSource).Path.TrimEnd('\')
        foreach ($f in @(Get-ChildItem -LiteralPath $srcRoot -Recurse -File -Force)) {
            $p = Join-Path $GameDir $f.FullName.Substring($srcRoot.Length + 1)
            if (Test-Path -LiteralPath $p -PathType Leaf) { Remove-Item -LiteralPath $p -Force }
        }
        foreach ($n in $AstraMadeFiles) {
            $p = Join-Path $GameDir $n
            if (Test-Path -LiteralPath $p -PathType Leaf) { Remove-Item -LiteralPath $p -Force }
        }
        foreach ($n in $AstraMadeDirs) {
            $p = Join-Path $GameDir $n
            if (Test-Path -LiteralPath $p -PathType Container) { Remove-Item -LiteralPath $p -Recurse -Force }
        }
        foreach ($n in @('WidescreenResource', 'ModResource')) { Remove-EmptyDirs (Join-Path $GameDir $n) }
        Say '  removed: Astralathe and the files it made (a fresh copy is installed next)'
    }
    $manifestPath = Join-Path $GameDir $ManifestName
    if (Test-Path -LiteralPath $manifestPath) { Remove-Item -LiteralPath $manifestPath -Force }
    # The d3d9.dll and dsound.dll another mod had before ours stay remembered.
    return $mf
}

# Diagnostic package: what the player's folder and VR setup look like, for
# the report (psyvr_diag.txt beside the game).
function Write-DiagReport([string]$GameDir) {
    $out = @('Psychonauts VR diagnostic report', ('package: ' + $Version), ('date: ' + (Get-Date -Format 'yyyy-MM-dd HH:mm:ss')))
    $b = Test-SupportedBuild $GameDir
    $out += ('Psychonauts.exe: stamp ' + $b.Shown + ', ' + $b.Kind + ', code sites matching: ' + (Get-CodeMatch (Join-Path $GameDir 'Psychonauts.exe')) + ' of ' + $CodeFingerprint.Count)
    $out += ''; $out += 'Game folder (top level):'
    foreach ($i in @(Get-ChildItem -LiteralPath $GameDir -Force | Sort-Object Name)) {
        if ($i.PSIsContainer) { $out += ('  [' + $i.Name + ']') }
        else { $out += ('  {0}  {1:N0} bytes  {2:yyyy-MM-dd HH:mm}' -f $i.Name, $i.Length, $i.LastWriteTime) }
    }
    $mr = Join-Path $GameDir 'ModResource'
    if (Test-Path -LiteralPath $mr -PathType Container) {
        $out += ''; $out += 'ModResource:'
        foreach ($d in @(Get-ChildItem -LiteralPath $mr -Force)) { $out += ('  ' + $d.Name) }
    }
    foreach ($n in @('DisplaySettings.ini', 'astralathe.ini')) {
        $p = Join-Path $GameDir $n
        if (Test-Path -LiteralPath $p -PathType Leaf) { $out += ''; $out += ($n + ':'); $out += @(Get-Content -LiteralPath $p | ForEach-Object { '  ' + $_ }) }
    }
    $out += ''; $out += 'OpenXR (the game is 32-bit: the WOW6432Node entries are the ones it uses):'
    foreach ($root in @('HKLM:\SOFTWARE\Khronos\OpenXR\1', 'HKLM:\SOFTWARE\WOW6432Node\Khronos\OpenXR\1', 'HKCU:\SOFTWARE\Khronos\OpenXR\1')) {
        try { $rt = (Get-ItemProperty -LiteralPath $root -ErrorAction Stop).ActiveRuntime; if ($rt) { $out += ('  ' + $root + ' ActiveRuntime = ' + $rt) } } catch { }
        foreach ($kind in @('Implicit', 'Explicit')) {
            try {
                $k = Get-Item -LiteralPath ($root + '\ApiLayers\' + $kind) -ErrorAction Stop
                foreach ($v in $k.GetValueNames()) { $out += ('  ' + $kind + ' layer: ' + $v + ' = ' + $k.GetValue($v) + ' (0 = on)') }
            } catch { }
        }
    }
    $file = Join-Path $GameDir 'psyvr_diag.txt'
    Set-Content -LiteralPath $file -Value $out -Encoding UTF8
    Say ('Diagnostic report written: ' + $file)
}

function Invoke-Install([string]$GameDir, [bool]$DoUnpack, [bool]$ResetSettings) {
    if (-not (Test-Path -LiteralPath $Source -PathType Container)) {
        throw ('The "Game files" folder was not found at "' + $Source + '". Unzip the whole package first.')
    }
    $payload = @(Get-ChildItem -LiteralPath $Source -File)
    if ($payload.Count -eq 0) { throw ('"' + $Source + '" is empty.') }
    $cleanManifest = $null
    if ($DiagBuild) {
        $cleanManifest = Invoke-CleanSlate $GameDir
        $ResetSettings = $true
    }

    # Settings reset: the old file is renamed, never deleted; the mod writes
    # the commented defaults at its next start.
    $ini = Join-Path $GameDir 'psyvr.ini'
    if ($ResetSettings -and (Test-Path -LiteralPath $ini -PathType Leaf)) {
        $old = 'psyvr.backup-' + (Get-Date -Format 'yyyyMMdd-HHmmss') + '.ini'
        Move-Item -LiteralPath $ini -Destination (Join-Path $GameDir $old)
        Say ('VR settings reset to the defaults; your old psyvr.ini is kept as ' + $old)
    } elseif (Test-Path -LiteralPath $ini -PathType Leaf) {
        Say 'VR settings (psyvr.ini) kept.'
    }

    $oldManifest = Read-Manifest $GameDir
    if ($cleanManifest) { $oldManifest = $cleanManifest }
    $backupName = ''
    $d3d9Path = Join-Path $GameDir 'd3d9.dll'
    if ((Test-Path -LiteralPath $d3d9Path -PathType Leaf) -and -not (Test-OurDll $d3d9Path)) {
        $backupName = 'd3d9.dll.psyvr-backup'
        if (Test-Path -LiteralPath (Join-Path $GameDir $backupName)) {
            $backupName = 'd3d9.dll.psyvr-backup-' + (Get-Date -Format 'yyyyMMdd-HHmmss')
        }
        Move-Item -LiteralPath $d3d9Path -Destination (Join-Path $GameDir $backupName)
        Say ('Another d3d9.dll (another mod, e.g. ReShade) was in the game folder; kept as ' + $backupName)
    } elseif ($oldManifest.Backup -and (Test-Path -LiteralPath (Join-Path $GameDir $oldManifest.Backup) -PathType Leaf)) {
        # Reinstall: keep remembering the earlier backup so Uninstall can still restore it.
        $backupName = $oldManifest.Backup
    }

    Say 'Installing files...'
    $installed = @()
    foreach ($f in $payload) {
        if ($Protected -contains $f.Name.ToLowerInvariant()) { continue }
        $dst = Join-Path $GameDir $f.Name
        Copy-Item -LiteralPath $f.FullName -Destination $dst -Force
        try { Unblock-File -LiteralPath $dst } catch { }
        $installed += $f.Name
        Say ('  ' + $f.Name)
    }

    # Astralathe: ours from an earlier install stays ours; one the player
    # installed stays theirs; none yet: the package's copy.
    $astraOurs = $oldManifest.AstraOurs
    $astraFiles = $oldManifest.AstraFiles
    $dsoundBackup = $oldManifest.DsoundBackup
    if (-not (Test-AstraInstalled $GameDir)) {
        if (Test-Path -LiteralPath $AstraSource -PathType Container) {
            $r = Install-Astralathe $GameDir
            $astraOurs = $true
            $astraFiles = $r.Files
            if ($r.DsoundBackup) { $dsoundBackup = $r.DsoundBackup }
        } else {
            Say '  (no Astralathe in this package; not installed)'
        }
    } elseif (-not $astraOurs) {
        Say '  Astralathe: already installed, kept as it is'
    }
    if (Test-AstraInstalled $GameDir) {
        Set-AstraIniOn $GameDir
        $astraDst = Join-Path $GameDir $AstraDir
        New-Item -ItemType Directory -Force -Path $astraDst | Out-Null
        $astraSrc = Join-Path $PackageRoot 'Optional\PsyVR'
        if (Test-Path -LiteralPath $astraSrc -PathType Container) {
            Copy-Item -Path (Join-Path $astraSrc '*') -Destination $astraDst -Recurse -Force
        }
        Say ('  ' + $AstraDir + ' (the VR mod''s part for Astralathe)')
    }

    $lines = @('Psychonauts VR mod - installed files (used by Uninstall.bat)')
    if ($Version) { $lines += ('version: ' + $Version) } else { $lines += 'version: unknown' }
    $lines += ('date: ' + (Get-Date -Format 'yyyy-MM-dd HH:mm:ss'))
    if ($backupName) { $lines += ('backup: ' + $backupName) }
    if (Test-AstraInstalled $GameDir) { $lines += 'astralathe: yes' }
    if ($astraOurs) {
        $lines += 'astralathe-installed: yes'
        foreach ($f in $astraFiles) { $lines += ('astralathe-file: ' + $f) }
    }
    if ($dsoundBackup) { $lines += ('dsound-backup: ' + $dsoundBackup) }
    foreach ($n in $installed) { $lines += ('file: ' + $n) }
    Set-Content -LiteralPath (Join-Path $GameDir $ManifestName) -Value $lines -Encoding ASCII

    # Texture packs: unpack now, or tell Astralathe not to ask at game start.
    if (Test-AstraInstalled $GameDir) {
        $state = Get-UnpackState $GameDir
        if ($DoUnpack -and $state -ne 'unpacked') { [void](Invoke-Unpack $GameDir) }
        elseif ($state -eq 'none') {
            New-Item -ItemType Directory -Force -Path (Join-Path $GameDir 'native_assets') | Out-Null
            Say '  Texture-pack unpack skipped (run the installer again to do it later).'
        }
        # Installed packs the player has not turned the patch off for.
        try { Set-TexturePatch $GameDir $true -Auto } catch { Say ('  (patching texture packs failed: ' + $_.Exception.Message + ')') }
    }

    if ($DiagBuild) { try { Write-DiagReport $GameDir } catch { Say ('  (diagnostic report failed: ' + $_.Exception.Message + ')') } }

    Say ''
    Say 'Installed. How to play:'
    Say '  1. Connect your headset to this PC (tested: Quest 3 with Virtual Desktop).'
    if ($GameDir -like '*\steamapps\common\*') { Say '  2. Start Psychonauts from Steam as usual, or run' }
    else { Say '  2. Start Psychonauts.exe as you usually do, or run' }
    Say '     "Play Psychonauts VR.bat" from the game folder.'
    if (-not (Test-Path -LiteralPath (Join-Path $GameDir 'psyvr.ini') -PathType Leaf)) {
        Say 'Settings are written to psyvr.ini in the game folder on the first run.'
    }
}

# --------------------------------------------------------------- uninstall
function Remove-EmptyDirs([string]$Dir) {
    if (-not (Test-Path -LiteralPath $Dir -PathType Container)) { return }
    foreach ($d in @(Get-ChildItem -LiteralPath $Dir -Directory -Recurse -Force | Sort-Object { $_.FullName.Length } -Descending)) {
        if (-not (Get-ChildItem -LiteralPath $d.FullName -Force | Select-Object -First 1)) { Remove-Item -LiteralPath $d.FullName -Force }
    }
    if (-not (Get-ChildItem -LiteralPath $Dir -Force | Select-Object -First 1)) { Remove-Item -LiteralPath $Dir -Force }
}

function Invoke-Uninstall([string]$GameDir) {
    Say 'Removing the mod...'
    $mf = Read-Manifest $GameDir
    $backup = ''
    $names = @()
    $ours = $true
    if ($mf.Exists) {
        $names = $mf.Files
        $backup = $mf.Backup
    } else {
        Say ('No ' + $ManifestName + ' found; using the known file names.')
        $d3d9 = Join-Path $GameDir 'd3d9.dll'
        if ((Test-Path -LiteralPath $d3d9 -PathType Leaf) -and (Test-OurDll $d3d9)) {
            $names = $KnownFiles
        } else {
            $ours = $false
            Say 'd3d9.dll in the game folder is not this mod; no mod files are removed.'
        }
        if (Test-Path -LiteralPath (Join-Path $GameDir 'd3d9.dll.psyvr-backup') -PathType Leaf) {
            $backup = 'd3d9.dll.psyvr-backup'
        }
    }
    foreach ($n in $names) {
        if (-not (Test-SafeName $n)) { Say ('  skipped (not allowed): ' + $n); continue }
        $p = Join-Path $GameDir $n
        if ($n -eq 'd3d9.dll' -and (Test-Path -LiteralPath $p -PathType Leaf) -and -not (Test-OurDll $p)) {
            # Another mod replaced ours since the install; leave its d3d9.dll alone.
            Say '  kept: d3d9.dll (it is not this mod''s any more)'
            continue
        }
        if (Test-Path -LiteralPath $p -PathType Leaf) {
            Remove-Item -LiteralPath $p -Force
            Say ('  removed: ' + $n)
        }
    }
    if ($backup -and (Test-SafeName $backup)) {
        $bp = Join-Path $GameDir $backup
        $target = Join-Path $GameDir 'd3d9.dll'
        if ((Test-Path -LiteralPath $bp -PathType Leaf) -and -not (Test-Path -LiteralPath $target)) {
            Move-Item -LiteralPath $bp -Destination $target
            Say ('  restored: d3d9.dll (from ' + $backup + ')')
        }
    }
    if ($ours) {
        $astra = Join-Path $GameDir $AstraDir
        if (Test-Path -LiteralPath $astra -PathType Container) {
            Remove-Item -LiteralPath $astra -Recurse -Force
            Say ('  removed: ' + $AstraDir)
        }
        Restore-DisplaySettings $GameDir
    }
    [void](Set-IntroSkip $GameDir $false)
    # Astralathe: only the one this installer put there, and only while no
    # other Astralathe mod (a texture pack, ...) still needs it.
    if ($mf.AstraOurs) {
        $others = @(Get-OtherAstraMods $GameDir)
        if ($others.Count) {
            Say ('  kept: Astralathe (installed with the VR mod), because ModResource has other mods that need it: ' + ($others -join ', '))
        } else {
            foreach ($rel in $mf.AstraFiles) {
                if (-not (Test-SafeName $rel -Relative)) { Say ('  skipped (not allowed): ' + $rel); continue }
                $p = Join-Path $GameDir $rel
                if (Test-Path -LiteralPath $p -PathType Leaf) { Remove-Item -LiteralPath $p -Force }
            }
            foreach ($n in $AstraMadeFiles) {
                $p = Join-Path $GameDir $n
                if (Test-Path -LiteralPath $p -PathType Leaf) { Remove-Item -LiteralPath $p -Force }
            }
            foreach ($n in $AstraMadeDirs) {
                $p = Join-Path $GameDir $n
                if (Test-Path -LiteralPath $p -PathType Container) { Remove-Item -LiteralPath $p -Recurse -Force }
            }
            foreach ($n in @('WidescreenResource', 'ModResource')) { Remove-EmptyDirs (Join-Path $GameDir $n) }
            Say '  removed: Astralathe (installed with the VR mod) and the files it made'
            if ($mf.DsoundBackup -and (Test-SafeName $mf.DsoundBackup)) {
                $bp = Join-Path $GameDir $mf.DsoundBackup
                $target = Join-Path $GameDir 'dsound.dll'
                if ((Test-Path -LiteralPath $bp -PathType Leaf) -and -not (Test-Path -LiteralPath $target)) {
                    Move-Item -LiteralPath $bp -Destination $target
                    Say ('  restored: dsound.dll (from ' + $mf.DsoundBackup + ')')
                }
            }
        }
    } elseif (Test-AstraInstalled $GameDir) {
        Say '  kept: Astralathe (it was there before the VR mod)'
    }
    $manifestPath = Join-Path $GameDir $ManifestName
    if (Test-Path -LiteralPath $manifestPath) { Remove-Item -LiteralPath $manifestPath -Force }
    Say ''
    Say 'Done. psyvr.ini and psyvr.log were kept (delete them yourself if you want).'
    Say 'Psychonauts.exe and your saves were never touched.'
}

# ------------------------------------------------------------- elevation
function Restart-Elevated([string]$GameDir, [string]$Action, [bool]$WithUnpack, [bool]$ResetSettings, [string]$Pack = '', [string]$Patch = '') {
    $argList = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', ('"' + $PSCommandPath + '"'),
                 '-Game', ('"' + $GameDir + '"'))
    if ($Action -eq 'uninstall') { $argList += '-Uninstall' }
    if ($Action -eq 'unpack') { $argList += '-UnpackOnly' }
    if ($Action -eq 'texture') { $argList += @('-TexturePack', ('"' + $Pack + '"')) }
    if ($Action -eq 'packswitch') { $argList += @('-PackSwitch', ('"' + $Pack + '"')) }
    if ($Action -eq 'intro') { $argList += @('-SkipIntro', $Pack) }
    # -PatchTextures: the action 'texpatch', or how 'texture' treats the new pack.
    if ($Patch) { $argList += @('-PatchTextures', $Patch) }
    if ($WithUnpack){ $argList += '-Unpack' }
    if (-not $ResetSettings) { $argList += '-KeepSettings' }
    if ($Force) { $argList += '-Force' }
    if ($Source) { $argList += @('-Source', ('"' + $Source + '"')) }
    if ($NoPrompt) { $argList += '-NoPrompt' } else { $argList += '-AutoRun' }
    $p = Start-Process -FilePath 'powershell.exe' -ArgumentList $argList -Verb RunAs -Wait -PassThru -WindowStyle $(if ($NoPrompt) { 'Normal' } else { 'Hidden' })
    return $p.ExitCode
}

# ---------------------------------------------------------------- text mode
function Wait-Enter {
    if (-not $NoPrompt) {
        Write-Host ''
        [void](Read-Host 'Press Enter to close this window')
    }
}

function Stop-With([string]$Message) {
    Write-Host ''
    Write-Host ('ERROR: ' + $Message) -ForegroundColor Red
    Wait-Enter
    exit 1
}

function Invoke-TextMode {
    Write-Host 'Psychonauts VR mod'
    Write-Host '=================='
    $gameDir = ''
    if ($Game) {
        $given = Resolve-GamePath $Game
        if ($given.Error) { Stop-With $given.Error }
        $gameDir = $given.Dir
    } else {
        $found = @(Find-GameCandidates)
        if ($found.Count) { $gameDir = $found[0].Path }
        elseif ($NoPrompt) { Stop-With 'Could not find Psychonauts. Pass the folder that contains Psychonauts.exe with -Game.' }
        else {
            Write-Host 'Could not find Psychonauts automatically.'
            $gameDir = (Read-Host 'Paste the folder that contains Psychonauts.exe').Trim('"', ' ')
            if (-not (Test-GameFolder $gameDir)) { Stop-With ('Psychonauts.exe was not found in "' + $gameDir + '".') }
        }
    }
    $gameDir = $gameDir.TrimEnd('\')
    Write-Host ('Game folder: ' + $gameDir)
    if (Test-Running) { Stop-With 'The game (Psychonauts.exe) is running. Close it and run this again.' }
    if (-not (Test-Writable $gameDir)) {
        if ($NoPrompt -or (Test-Admin)) { Stop-With ('The game folder is not writable: ' + $gameDir) }
        Write-Host 'The game folder needs administrator rights; asking Windows for them...'
        $action = if ($Uninstall) { 'uninstall' } elseif ($TexturePack) { 'texture' } elseif ($PackSwitch) { 'packswitch' } elseif ($SkipIntro) { 'intro' } elseif ($PatchTextures) { 'texpatch' } elseif ($UnpackOnly) { 'unpack' } else { 'install' }
        try { exit (Restart-Elevated $gameDir $action $Unpack.IsPresent (-not $KeepSettings) $(if ($PackSwitch) { $PackSwitch } elseif ($SkipIntro) { $SkipIntro } else { $TexturePack }) $PatchTextures) }
        catch { Stop-With 'The game folder is not writable. Right-click Install.bat and choose "Run as administrator".' }
    }
    try {
        if ($Uninstall) { Invoke-Uninstall $gameDir }
        elseif ($TexturePack) {
            if (-not (Install-TexturePack $gameDir $TexturePack $Unpack.IsPresent ($PatchTextures -ne '0'))) { Wait-Enter; exit 1 }
        }
        elseif ($PackSwitch) {
            $sw = Split-PackSwitch $PackSwitch
            if (-not $sw) { Stop-With '-PackSwitch takes "<folder>,0" or "<folder>,1".' }
            if (-not (Set-PackState $gameDir $sw.Name $sw.On)) { Wait-Enter; exit 1 }
        }
        elseif ($SkipIntro) {
            [void](Set-IntroSkip $gameDir ($SkipIntro -eq '1'))
            Say ('Start-up logo video: ' + (Get-IntroState $gameDir))
        }
        elseif ($PatchTextures) {
            if (-not @(Get-TexturePacks $gameDir).Count) { Say 'No texture pack is installed: nothing to patch.' }
            else { Set-TexturePatch $gameDir ($PatchTextures -eq '1') }
        }
        elseif ($UnpackOnly) {
            if (-not (Test-AstraInstalled $gameDir)) { Stop-With 'Astralathe is not installed; install the mod first.' }
            [void](Invoke-Unpack $gameDir)
        } else {
            $b = Test-SupportedBuild $gameDir
            if (-not $b.Ok) {
                Write-Host ''
                Write-Host ('WARNING: this Psychonauts.exe is a different build (build stamp ' + $b.Shown + ', and its')
                Write-Host '         code differs from the Steam build). The mod skips every game patch'
                Write-Host '         whose code differs, so VR may run with features missing, or not at all.'
                $go = $Force.IsPresent
                if (-not $go) {
                    if ($NoPrompt) { Stop-With 'Untested Psychonauts.exe; nothing was installed. Use -Force to install anyway.' }
                    $go = ((Read-Host 'Install anyway? (y/N)') -match '^\s*[yY]')
                }
                if (-not $go) { Stop-With 'Cancelled; nothing was installed.' }
            }
            Invoke-Install $gameDir $Unpack.IsPresent (-not $KeepSettings)
            Write-Host ''
            Write-Host 'Checks:'
            foreach ($c in @(Get-Checks $gameDir $false $false)) {
                Write-Host ('  {0,-7} {1}' -f $c.Level.ToUpperInvariant(), $c.Text)
            }
        }
    } catch {
        Stop-With $_.Exception.Message
    }
    Wait-Enter
    exit 0
}

# ------------------------------------------------------------------ window
function Show-InstallerWindow {
    Add-Type -AssemblyName System.Windows.Forms
    Add-Type -AssemblyName System.Drawing
    [System.Windows.Forms.Application]::EnableVisualStyles()

    $okMark = [string][char]0x2714; $warnMark = [string][char]0x26A0; $errMark = [string][char]0x2716; $infoMark = [string][char]0x2139
    $font = New-Object System.Drawing.Font('Segoe UI', 9.5)
    $bold = New-Object System.Drawing.Font('Segoe UI', 9.5, [System.Drawing.FontStyle]::Bold)

    $form = New-Object System.Windows.Forms.Form
    $form.Text = 'Psychonauts VR ' + $Version
    $form.Font = $font
    $form.StartPosition = 'CenterScreen'
    $form.ClientSize = New-Object System.Drawing.Size(760, 790)
    $form.MinimumSize = New-Object System.Drawing.Size(660, 660)

    $layout = New-Object System.Windows.Forms.TableLayoutPanel
    $layout.Dock = 'Fill'
    $layout.Padding = New-Object System.Windows.Forms.Padding(12)
    $layout.ColumnCount = 1
    $layout.RowCount = 11
    # title, game label, game row, paste label, paste row, checks, texture-pack group, settings box, buttons, log label, log
    foreach ($s in @('AutoSize', 'AutoSize', 'AutoSize', 'AutoSize', 'AutoSize', 'Percent', 'AutoSize', 'AutoSize', 'AutoSize', 'AutoSize', 'Percent')) {
        if ($s -eq 'Percent') { [void]$layout.RowStyles.Add((New-Object System.Windows.Forms.RowStyle('Percent', 50))) }
        else { [void]$layout.RowStyles.Add((New-Object System.Windows.Forms.RowStyle('AutoSize'))) }
    }
    $form.Controls.Add($layout)

    $title = New-Object System.Windows.Forms.Label
    $title.Text = 'Stereoscopic VR for Psychonauts (2005). Installs the mod and Astralathe, which it needs.'
    $title.AutoSize = $true
    $title.Margin = New-Object System.Windows.Forms.Padding(0, 0, 0, 8)
    $layout.Controls.Add($title, 0, 0)

    # Game folder: the folders found, plus Browse.
    $gameLabel = New-Object System.Windows.Forms.Label
    $gameLabel.Text = 'Game folder (the one with Psychonauts.exe):'
    $gameLabel.Font = $bold
    $gameLabel.AutoSize = $true
    $layout.Controls.Add($gameLabel, 0, 1)

    $gameRow = New-Object System.Windows.Forms.TableLayoutPanel
    $gameRow.ColumnCount = 2
    $gameRow.RowCount = 1
    $gameRow.Dock = 'Fill'
    $gameRow.AutoSize = $true
    [void]$gameRow.ColumnStyles.Add((New-Object System.Windows.Forms.ColumnStyle('Percent', 100)))
    [void]$gameRow.ColumnStyles.Add((New-Object System.Windows.Forms.ColumnStyle('AutoSize')))
    $combo = New-Object System.Windows.Forms.ComboBox
    $combo.DropDownStyle = 'DropDownList'
    $combo.Dock = 'Fill'
    $browse = New-Object System.Windows.Forms.Button
    $browse.Text = 'Browse...'
    $browse.AutoSize = $true
    $gameRow.Controls.Add($combo, 0, 0)
    $gameRow.Controls.Add($browse, 1, 0)
    $layout.Controls.Add($gameRow, 0, 2)

    # Or a pasted path (e.g. File Explorer's "Copy as path" of Psychonauts.exe).
    $pasteLabel = New-Object System.Windows.Forms.Label
    $pasteLabel.Text = 'Or paste the path to Psychonauts.exe (or its folder), e.g. a GOG or other non-Steam copy:'
    $pasteLabel.AutoSize = $true
    $pasteLabel.Margin = New-Object System.Windows.Forms.Padding(3, 6, 3, 0)
    $layout.Controls.Add($pasteLabel, 0, 3)
    $pasteRow = New-Object System.Windows.Forms.TableLayoutPanel
    $pasteRow.ColumnCount = 2
    $pasteRow.RowCount = 1
    $pasteRow.Dock = 'Fill'
    $pasteRow.AutoSize = $true
    [void]$pasteRow.ColumnStyles.Add((New-Object System.Windows.Forms.ColumnStyle('Percent', 100)))
    [void]$pasteRow.ColumnStyles.Add((New-Object System.Windows.Forms.ColumnStyle('AutoSize')))
    $pasteBox = New-Object System.Windows.Forms.TextBox
    $pasteBox.Dock = 'Fill'
    $pasteUse = New-Object System.Windows.Forms.Button
    $pasteUse.Text = 'Use this path'
    $pasteUse.AutoSize = $true
    $pasteRow.Controls.Add($pasteBox, 0, 0)
    $pasteRow.Controls.Add($pasteUse, 1, 0)
    $layout.Controls.Add($pasteRow, 0, 4)

    $checks = New-Object System.Windows.Forms.ListView
    $checks.View = 'Details'
    $checks.HeaderStyle = 'None'
    $checks.FullRowSelect = $true
    $checks.Dock = 'Fill'
    $checks.MinimumSize = New-Object System.Drawing.Size(0, 120)
    [void]$checks.Columns.Add('', 28)
    [void]$checks.Columns.Add('', 640)
    $layout.Controls.Add($checks, 0, 5)

    # HD texture packs: where to get the tested one, the drop area, a path box
    # with File / Folder choosers, and the one-time unpack.
    $packGroup = New-Object System.Windows.Forms.GroupBox
    $packGroup.Text = 'HD texture packs (optional)'
    $packGroup.Dock = 'Fill'
    $packGroup.AutoSize = $true
    $packGroup.Margin = New-Object System.Windows.Forms.Padding(3, 8, 3, 4)
    $packLayout = New-Object System.Windows.Forms.TableLayoutPanel
    $packLayout.Dock = 'Fill'
    $packLayout.AutoSize = $true
    $packLayout.ColumnCount = 1
    $packLayout.RowCount = 7
    $packGroup.Controls.Add($packLayout)

    $packLink = New-Object System.Windows.Forms.LinkLabel
    $packLink.Text = 'Tested with Shibanauts HD Mod by ShibaINK: download it from Nexus Mods, then drop the .7z (or its folder) below.'
    $packLink.LinkArea = New-Object System.Windows.Forms.LinkArea(12, 17)
    $packLink.AutoSize = $true
    $packLink.Margin = New-Object System.Windows.Forms.Padding(3, 2, 3, 4)
    $packLayout.Controls.Add($packLink, 0, 0)

    $dropZone = New-Object System.Windows.Forms.Label
    $dropZone.Text = 'Drop the texture pack here: its .zip / .7z download, or the folder it extracts to'
    $dropZone.TextAlign = 'MiddleCenter'
    $dropZone.BorderStyle = 'FixedSingle'
    $dropZone.BackColor = [System.Drawing.SystemColors]::ControlLightLight
    $dropZone.ForeColor = [System.Drawing.SystemColors]::GrayText
    $dropZone.Dock = 'Fill'
    $dropZone.Height = 44
    $dropZone.AllowDrop = $true
    $dropZoneText = $dropZone.Text
    $packLayout.Controls.Add($dropZone, 0, 1)

    $packRow = New-Object System.Windows.Forms.TableLayoutPanel
    $packRow.ColumnCount = 4
    $packRow.RowCount = 1
    $packRow.Dock = 'Fill'
    $packRow.AutoSize = $true
    [void]$packRow.ColumnStyles.Add((New-Object System.Windows.Forms.ColumnStyle('Percent', 100)))
    foreach ($i in 1..3) { [void]$packRow.ColumnStyles.Add((New-Object System.Windows.Forms.ColumnStyle('AutoSize'))) }
    $packBox = New-Object System.Windows.Forms.TextBox
    $packBox.Dock = 'Fill'
    $packBox.AllowDrop = $true
    $packBox.Text = $TexturePack
    $packFile = New-Object System.Windows.Forms.Button
    $packFile.Text = 'File...'
    $packFile.AutoSize = $true
    $packFolder = New-Object System.Windows.Forms.Button
    $packFolder.Text = 'Folder...'
    $packFolder.AutoSize = $true
    $packBtn = New-Object System.Windows.Forms.Button
    $packBtn.Text = 'Install pack'
    $packBtn.AutoSize = $true
    $packRow.Controls.Add($packBox, 0, 0)
    $packRow.Controls.Add($packFile, 1, 0)
    $packRow.Controls.Add($packFolder, 2, 0)
    $packRow.Controls.Add($packBtn, 3, 0)
    $packLayout.Controls.Add($packRow, 0, 2)

    $unpackBox = New-Object System.Windows.Forms.CheckBox
    $unpackBox.Text = ('Prepare the game for texture packs (one-time unpack, about ' + $UnpackMB + ' MB, 2 minutes; with Install or Install pack)')
    $unpackBox.AutoSize = $true
    $unpackBox.Checked = $Unpack.IsPresent
    $unpackText = $unpackBox.Text
    $unpackBox.Margin = New-Object System.Windows.Forms.Padding(3, 6, 3, 2)
    $packLayout.Controls.Add($unpackBox, 0, 3)

    # The packs already installed, each on or off in Astralathe's mod list;
    # shown only when there is one.
    $packListLabel = New-Object System.Windows.Forms.Label
    $packListLabel.Text = 'Installed texture packs (untick one to turn it off; its files stay, tick it to turn it back on):'
    $packListLabel.AutoSize = $true
    $packListLabel.Margin = New-Object System.Windows.Forms.Padding(3, 8, 3, 2)
    $packListLabel.Visible = $false
    $packLayout.Controls.Add($packListLabel, 0, 4)
    $packList = New-Object System.Windows.Forms.CheckedListBox
    $packList.CheckOnClick = $true
    $packList.IntegralHeight = $false
    $packList.Dock = 'Fill'
    $packList.Visible = $false
    $packLayout.Controls.Add($packList, 0, 5)

    # On by default. With packs installed it takes effect when ticked or
    # unticked; otherwise it says how the next pack is installed.
    $patchBox = New-Object System.Windows.Forms.CheckBox
    $patchBox.Text = 'Patch broken HD textures (temporary fix until the pack''s author updates it: the purple Asylum sky)'
    $patchBox.AutoSize = $true
    $patchBox.Checked = $PatchTextures -ne '0'
    $patchBox.Margin = New-Object System.Windows.Forms.Padding(3, 6, 3, 2)
    $packLayout.Controls.Add($patchBox, 0, 6)
    $layout.Controls.Add($packGroup, 0, 6)

    # Only when a psyvr.ini is there (an update or a reinstall).
    $resetBox = New-Object System.Windows.Forms.CheckBox
    $resetBox.Text = 'Reset VR settings to the defaults (your psyvr.ini is kept as a backup)'
    $resetBox.AutoSize = $true
    $resetBox.Checked = -not $KeepSettings.IsPresent
    $resetBox.Margin = New-Object System.Windows.Forms.Padding(3, 0, 3, 4)
    $resetBox.Visible = $false
    # Takes effect when ticked or unticked (a rename in the game folder).
    $introBox = New-Object System.Windows.Forms.CheckBox
    $introBox.Text = 'Skip the logo video when the game starts'
    $introBox.AutoSize = $true
    $introBox.Margin = New-Object System.Windows.Forms.Padding(3, 0, 3, 4)
    $optRow = New-Object System.Windows.Forms.FlowLayoutPanel
    $optRow.FlowDirection = 'TopDown'
    $optRow.WrapContents = $false
    $optRow.AutoSize = $true
    $optRow.Dock = 'Fill'
    $optRow.Margin = New-Object System.Windows.Forms.Padding(0)
    $optRow.Controls.Add($resetBox)
    $optRow.Controls.Add($introBox)
    $layout.Controls.Add($optRow, 0, 7)

    $buttons = New-Object System.Windows.Forms.FlowLayoutPanel
    $buttons.AutoSize = $true
    $buttons.Dock = 'Fill'
    $installBtn = New-Object System.Windows.Forms.Button
    $installBtn.Text = 'Install'
    $installBtn.AutoSize = $true
    $installBtn.Font = $bold
    $uninstallBtn = New-Object System.Windows.Forms.Button
    $uninstallBtn.Text = 'Uninstall'
    $uninstallBtn.AutoSize = $true
    $unpackBtn = New-Object System.Windows.Forms.Button
    $unpackBtn.Text = 'Unpack for texture packs'
    $unpackBtn.AutoSize = $true
    $readmeBtn = New-Object System.Windows.Forms.Button
    $readmeBtn.Text = 'READ ME FIRST'
    $readmeBtn.AutoSize = $true
    $closeBtn = New-Object System.Windows.Forms.Button
    $closeBtn.Text = 'Close'
    $closeBtn.AutoSize = $true
    foreach ($b in @($installBtn, $uninstallBtn, $unpackBtn, $readmeBtn, $closeBtn)) { $buttons.Controls.Add($b) }
    $layout.Controls.Add($buttons, 0, 8)

    $logLabel = New-Object System.Windows.Forms.Label
    $logLabel.Text = 'What was done:'
    $logLabel.AutoSize = $true
    $logLabel.Margin = New-Object System.Windows.Forms.Padding(3, 8, 3, 0)
    $layout.Controls.Add($logLabel, 0, 9)

    $log = New-Object System.Windows.Forms.TextBox
    $log.Multiline = $true
    $log.ReadOnly = $true
    $log.ScrollBars = 'Vertical'
    $log.Dock = 'Fill'
    $log.Font = New-Object System.Drawing.Font('Consolas', 9)
    $log.MinimumSize = New-Object System.Drawing.Size(0, 100)
    $layout.Controls.Add($log, 0, 10)

    # Confirmed: the elevated restart's first action was already confirmed
    # in the window that started it.
    # Filling: the pack list is being refilled (its ItemCheck is not a click).
    $state = @{ Blocked = $true; Busy = $false; Confirmed = $AutoRun.IsPresent; Filling = $false; PackSwitch = $PackSwitch; SkipIntro = $SkipIntro; Patch = $PatchTextures }

    $currentGame = {
        if ($combo.SelectedItem) { return [string]$combo.SelectedItem }
        return ''
    }

    $refresh = {
        $checks.Items.Clear()
        $g = & $currentGame
        if (-not $g) {
            $item = New-Object System.Windows.Forms.ListViewItem($errMark)
            [void]$item.SubItems.Add('Psychonauts was not found on this PC. Click Browse and choose its folder.')
            $item.ForeColor = [System.Drawing.Color]::Firebrick
            [void]$checks.Items.Add($item)
            $installBtn.Enabled = $false; $uninstallBtn.Enabled = $false; $unpackBtn.Enabled = $false; $packBtn.Enabled = $false
            $resetBox.Visible = $false; $introBox.Visible = $false
            $packList.Visible = $false; $packListLabel.Visible = $false
            return
        }
        $resetBox.Visible = Test-Path -LiteralPath (Join-Path $g 'psyvr.ini') -PathType Leaf
        $blocked = $false
        foreach ($c in @(Get-Checks $g $unpackBox.Checked $resetBox.Checked)) {
            $mark = switch ($c.Level) { 'ok' { $okMark } 'warn' { $warnMark } 'error' { $errMark } default { $infoMark } }
            $item = New-Object System.Windows.Forms.ListViewItem($mark)
            [void]$item.SubItems.Add($c.Text)
            $item.ForeColor = switch ($c.Level) {
                'ok' { [System.Drawing.Color]::ForestGreen } 'warn' { [System.Drawing.Color]::DarkOrange }
                'error' { [System.Drawing.Color]::Firebrick } default { [System.Drawing.SystemColors]::WindowText } }
            [void]$checks.Items.Add($item)
            if ($c.Level -eq 'error') { $blocked = $true }
        }
        $installed = (Read-Manifest $g).Exists -or
            ((Test-Path -LiteralPath (Join-Path $g 'd3d9.dll') -PathType Leaf) -and (Test-OurDll (Join-Path $g 'd3d9.dll')))
        $unpackState = Get-UnpackState $g
        $state.Blocked = $blocked
        $installBtn.Text = $(if ($installed) { 'Update / repair' } else { 'Install' })
        $installBtn.Enabled = -not $blocked
        $uninstallBtn.Enabled = $installed -and -not (Test-Running)
        $unpackBtn.Visible = $installed -and (Test-AstraInstalled $g) -and $unpackState -ne 'unpacked'
        $unpackBtn.Enabled = -not (Test-Running)
        $unpackBox.Enabled = $unpackState -ne 'unpacked'
        if ($unpackState -eq 'unpacked') { $unpackBox.Checked = $false; $unpackBox.Text = 'The game''s files are already unpacked for texture packs.' }
        else { $unpackBox.Text = $unpackText }
        $astra = Test-AstraInstalled $g
        $packBtn.Enabled = $astra -and -not (Test-Running)
        $dropZone.Text = $(if ($astra) { $dropZoneText } else { 'Install the VR mod first (it brings Astralathe, which loads texture packs); then drop the pack here.' })
        $packs = @(Get-PackStates $g)
        $state.Filling = $true
        try {
            $packList.Items.Clear()
            foreach ($p in $packs) { [void]$packList.Items.Add($p.Name, [bool]$p.On) }
        } finally { $state.Filling = $false }
        $intro = Get-IntroState $g
        $introBox.Visible = $intro -ne 'none'
        $state.Filling = $true
        try { $introBox.Checked = $intro -eq 'skipped' } finally { $state.Filling = $false }
        $introBox.Enabled = -not (Test-Running)
        # Ticked unless the player turned the patch off for an installed pack.
        $patchStates = @(Get-TexturePatchStates $g)
        if ($patchStates.Count) {
            $state.Filling = $true
            try { $patchBox.Checked = -not @($patchStates | Where-Object { $_.Off }).Count } finally { $state.Filling = $false }
        }
        $patchBox.Enabled = -not (Test-Running)
        $packList.Height = [Math]::Min(4, [Math]::Max(1, $packs.Count)) * $packList.ItemHeight + 6
        $packList.Visible = $packs.Count -gt 0
        $packListLabel.Visible = $packs.Count -gt 0
        $packList.Enabled = -not (Test-Running)
        $packListLabel.Text = $(if (Test-Running) { 'Installed texture packs (close the game to turn one on or off):' }
                                else { 'Installed texture packs (untick one to turn it off; its files stay, tick it to turn it back on):' })
        $checks.Columns[1].Width = [Math]::Max(200, $checks.ClientSize.Width - 34)
    }

    $addGame = {
        param([string]$Dir)
        $Dir = $Dir.TrimEnd('\')
        foreach ($i in $combo.Items) { if ([string]$i -eq $Dir) { $combo.SelectedItem = $i; return } }
        [void]$combo.Items.Add($Dir)
        $combo.SelectedItem = $Dir
    }

    $run = {
        param([string]$Action)
        $g = & $currentGame
        if (-not $g -or $state.Busy) { return }
        if (Test-Running) {
            [void][System.Windows.Forms.MessageBox]::Show($form, 'The game (Psychonauts.exe) is running. Close it first.', 'Psychonauts VR')
            & $refresh
            return
        }
        $confirmed = $state.Confirmed
        $state.Confirmed = $false
        if ($Action -eq 'install' -and -not $confirmed -and -not (Test-SupportedBuild $g).Ok -and -not $Force) {
            $r = [System.Windows.Forms.MessageBox]::Show($form, ('This Psychonauts.exe is a different build from the Steam one the mod is made for (its code differs). ' +
                'The mod skips every game patch whose code differs, so VR may run with features missing, or not at all.' +
                "`r`n`r`nInstall anyway?"), 'Psychonauts VR', 'YesNo', 'Warning')
            if ($r -ne 'Yes') { return }
        }
        if ($Action -eq 'uninstall' -and -not $confirmed) {
            $r = [System.Windows.Forms.MessageBox]::Show($form, ('Remove the VR mod from ' + $g + '?' +
                "`r`n`r`nYour saves and settings (psyvr.ini) are kept."), 'Psychonauts VR', 'YesNo', 'Question')
            if ($r -ne 'Yes') { return }
        }
        if ($Action -eq 'texture') {
            $form.Cursor = 'WaitCursor'
            try { $plan = Get-PackPlan $g $packBox.Text } finally { $form.Cursor = 'Default' }
            if ($plan.Error) {
                Say ('Texture pack: ' + $plan.Error)
                [void][System.Windows.Forms.MessageBox]::Show($form, $plan.Error, 'Psychonauts VR', 'OK', 'Warning')
                return
            }
            $packBox.Text = $plan.Info.Source
            if (-not $confirmed) {
                $msg = (Get-PackPlanText $plan) + "`r`n`r`nIt is turned on in Astralathe's mod list."
                if ((Get-UnpackState $g) -ne 'unpacked') {
                    $msg += $(if ($unpackBox.Checked) { ' The game''s files are unpacked for it afterwards (a console asks "Proceed?": press 1).' }
                              else { ' The game''s files are not unpacked yet: tick "Prepare the game for texture packs" to do that too.' })
                }
                $r = [System.Windows.Forms.MessageBox]::Show($form, ($msg + "`r`n`r`nInstall it?"), 'Psychonauts VR', 'YesNo', 'Question')
                if ($r -ne 'Yes') { return }
            }
        }
        if (-not (Test-Writable $g)) {
            if (Test-Admin) { Say ('The game folder is not writable: ' + $g); return }
            Say 'The game folder needs administrator rights; asking Windows for them...'
            try {
                $patchArg = $(if ($Action -eq 'texpatch') { $state.Patch } elseif ($Action -eq 'texture') { $(if ($patchBox.Checked) { '1' } else { '0' }) } else { '' })
                $code = Restart-Elevated $g $Action $unpackBox.Checked $resetBox.Checked $(if ($Action -eq 'packswitch') { $state.PackSwitch } elseif ($Action -eq 'intro') { $state.SkipIntro } else { $packBox.Text }) $patchArg
                Say $(if ($code -eq 0) { 'Done (in the administrator window).' } else { 'The administrator run reported a problem (exit code ' + $code + ').' })
            } catch { Say 'Administrator rights were not given; nothing was changed.' }
            & $refresh
            return
        }
        $state.Busy = $true
        $lockable = @($installBtn, $uninstallBtn, $unpackBtn, $browse, $combo, $pasteBox, $pasteUse, $resetBox,
                      $packBox, $packFile, $packFolder, $packBtn, $unpackBox, $packList, $introBox, $patchBox)
        foreach ($b in $lockable) { $b.Enabled = $false }
        $dropZone.AllowDrop = $false
        $form.Cursor = 'WaitCursor'
        try {
            if ($Action -eq 'install') { Invoke-Install $g $unpackBox.Checked $resetBox.Checked }
            elseif ($Action -eq 'uninstall') { Invoke-Uninstall $g }
            elseif ($Action -eq 'texture') { if (Install-TexturePack $g $packBox.Text $unpackBox.Checked $patchBox.Checked) { $packBox.Text = '' } }
            elseif ($Action -eq 'texpatch') { Set-TexturePatch $g ($state.Patch -eq '1') }
            elseif ($Action -eq 'packswitch') {
                $sw = Split-PackSwitch $state.PackSwitch
                if ($sw) { [void](Set-PackState $g $sw.Name $sw.On) }
            }
            elseif ($Action -eq 'intro') { [void](Set-IntroSkip $g ($state.SkipIntro -eq '1')) }
            else { [void](Invoke-Unpack $g) }
        } catch {
            Say ('ERROR: ' + $_.Exception.Message)
        } finally {
            $form.Cursor = 'Default'
            $state.Busy = $false
            foreach ($b in @($browse, $combo, $pasteBox, $pasteUse, $resetBox, $packBox, $packFile, $packFolder, $packList, $introBox, $patchBox)) { $b.Enabled = $true }
            $dropZone.AllowDrop = $true
            Say ''
            & $refresh
        }
    }

    $usePasted = {
        $r = Resolve-GamePath $pasteBox.Text
        if ($r.Error) {
            [void][System.Windows.Forms.MessageBox]::Show($form, $r.Error, 'Psychonauts VR')
            return
        }
        Say ('Using ' + $r.Dir)
        & $addGame $r.Dir
        $pasteBox.Text = ''
    }
    $pasteUse.Add_Click({ & $usePasted })
    $pasteBox.Add_KeyDown({
        param($s, $e)
        if ($e.KeyCode -eq 'Return') { $e.SuppressKeyPress = $true; & $usePasted }
    })

    $browse.Add_Click({
        $dlg = New-Object System.Windows.Forms.FolderBrowserDialog
        $dlg.Description = 'Choose the Psychonauts folder (the one that contains Psychonauts.exe)'
        if ($dlg.ShowDialog($form) -ne [System.Windows.Forms.DialogResult]::OK) { return }
        if (-not (Test-GameFolder $dlg.SelectedPath)) {
            [void][System.Windows.Forms.MessageBox]::Show($form, ('Psychonauts.exe was not found in "' + $dlg.SelectedPath + '".'), 'Psychonauts VR')
            return
        }
        & $addGame $dlg.SelectedPath
    })
    # Texture pack: dropping (on the drop area or the path box) or choosing a
    # file / folder fills the path and asks to install at once.
    $dragEnter = {
        param($s, $e)
        if (-not $state.Busy -and $e.Data.GetDataPresent([System.Windows.Forms.DataFormats]::FileDrop)) { $e.Effect = 'Copy' }
        else { $e.Effect = 'None' }
    }
    $dragDrop = {
        param($s, $e)
        $items = @($e.Data.GetData([System.Windows.Forms.DataFormats]::FileDrop))
        if ($items.Count -ne 1) {
            [void][System.Windows.Forms.MessageBox]::Show($form, 'Drop one item: the pack''s .zip / .7z, or its folder.', 'Psychonauts VR')
            return
        }
        $packBox.Text = [string]$items[0]
        # Let the drag finish in Explorer before the question appears.
        $form.BeginInvoke([Action]{ & $run 'texture' }) | Out-Null
    }
    foreach ($ctl in @($dropZone, $packBox)) { $ctl.Add_DragEnter($dragEnter); $ctl.Add_DragDrop($dragDrop) }
    $packFile.Add_Click({
        $dlg = New-Object System.Windows.Forms.OpenFileDialog
        $dlg.Title = 'Choose the texture pack''s download'
        $dlg.Filter = 'Texture pack archives (*.zip;*.7z;*.rar)|*.zip;*.7z;*.rar|All files (*.*)|*.*'
        if ($dlg.ShowDialog($form) -ne [System.Windows.Forms.DialogResult]::OK) { return }
        $packBox.Text = $dlg.FileName
        & $run 'texture'
    })
    $packFolder.Add_Click({
        $dlg = New-Object System.Windows.Forms.FolderBrowserDialog
        $dlg.Description = 'Choose the extracted texture pack folder (for Shibanauts HD Mod: the folder that holds "textures")'
        if ($dlg.ShowDialog($form) -ne [System.Windows.Forms.DialogResult]::OK) { return }
        $packBox.Text = $dlg.SelectedPath
        & $run 'texture'
    })
    $packBtn.Add_Click({ & $run 'texture' })
    $packBox.Add_KeyDown({
        param($s, $e)
        if ($e.KeyCode -eq 'Return') { $e.SuppressKeyPress = $true; & $run 'texture' }
    })
    $packLink.Add_LinkClicked({ Start-Process $PackUrl })
    # ItemCheck comes before the box changes: the switch runs once it has,
    # and the refresh afterwards shows what the file really says.
    $packList.Add_ItemCheck({
        param($s, $e)
        if ($state.Filling -or $state.Busy) { return }
        $state.PackSwitch = [string]$packList.Items[$e.Index] + $(if ($e.NewValue -eq 'Checked') { ',1' } else { ',0' })
        $form.BeginInvoke([Action]{ & $run 'packswitch' }) | Out-Null
    })
    $introBox.Add_CheckedChanged({
        if ($state.Filling -or $state.Busy) { return }
        $state.SkipIntro = $(if ($introBox.Checked) { '1' } else { '0' })
        $form.BeginInvoke([Action]{ & $run 'intro' }) | Out-Null
    })
    $patchBox.Add_CheckedChanged({
        if ($state.Filling -or $state.Busy) { return }
        $g = & $currentGame
        if (-not $g -or -not @(Get-TexturePacks $g).Count) { return }
        $state.Patch = $(if ($patchBox.Checked) { '1' } else { '0' })
        $form.BeginInvoke([Action]{ & $run 'texpatch' }) | Out-Null
    })
    $combo.Add_SelectedIndexChanged({ & $refresh })
    $unpackBox.Add_CheckedChanged({ if (-not $state.Busy) { & $refresh } })
    $resetBox.Add_CheckedChanged({ if (-not $state.Busy) { & $refresh } })
    $installBtn.Add_Click({ & $run 'install' })
    $uninstallBtn.Add_Click({ & $run 'uninstall' })
    $unpackBtn.Add_Click({ & $run 'unpack' })
    $readmeBtn.Add_Click({
        $rm = Join-Path $PackageRoot 'READ ME FIRST.txt'
        if (Test-Path -LiteralPath $rm) { Start-Process -FilePath 'notepad.exe' -ArgumentList ('"' + $rm + '"') }
    })
    $closeBtn.Add_Click({ $form.Close() })
    $form.Add_Activated({ if (-not $state.Busy) { & $refresh } })
    $form.Add_Resize({ $checks.Columns[1].Width = [Math]::Max(200, $checks.ClientSize.Width - 34) })

    $script:LogBox = $log
    $form.Add_Shown({
        Say 'Looking for Psychonauts...'
        $found = @(Find-GameCandidates)
        foreach ($c in $found) { [void]$combo.Items.Add($c.Path) }
        if ($found.Count) {
            $combo.SelectedIndex = 0
            foreach ($c in $found) { Say ('  found (' + $c.From + '): ' + $c.Path) }
            if ($found.Count -gt 1) { Say '  More than one: pick the one you play in the list above.' }
        } else {
            Say '  Not found. Click Browse and choose the folder that contains Psychonauts.exe.'
            & $refresh
        }
        Say ''
        if ($Uninstall) { $form.AcceptButton = $uninstallBtn; $uninstallBtn.Focus() }
        else { $form.AcceptButton = $installBtn; $installBtn.Focus() }
        if ($AutoRun) {
            $action = if ($Uninstall) { 'uninstall' } elseif ($TexturePack) { 'texture' } elseif ($PackSwitch) { 'packswitch' } elseif ($SkipIntro) { 'intro' } elseif ($PatchTextures) { 'texpatch' } elseif ($UnpackOnly) { 'unpack' } else { 'install' }
            & $run $action
        }
    })
    [void]$form.ShowDialog()
    $script:LogBox = $null
}

# --------------------------------------------------------------------- main
if ($NoPrompt) { Invoke-TextMode }
try {
    Show-InstallerWindow
} catch {
    # No window possible (no desktop, Forms missing): the text mode.
    $script:LogBox = $null
    Write-Host ('(The installer window could not open: ' + $_.Exception.Message + ')')
    Invoke-TextMode
}
exit 0
