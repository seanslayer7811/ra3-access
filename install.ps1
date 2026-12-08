# Installs RA3 Access into the Steam copy of Red Alert 3 without changing any of the game's own files.
# It adds two things to the Data folder: winmm.dll (the mod, which passes every call on to Windows' own
# winmm.dll) and a RA3Access folder holding nvdaControllerClient.dll. The game has neither, so nothing is
# replaced. Afterwards it checks that every other file in the game folder is exactly as it was.
#   -Uninstall   removes those two again.
# Versions up to 0.3 replaced the game's xinput1_3.dll and kept it as xinput1_3_orig.dll; that original is put
# back the first time this runs.
param([switch]$Uninstall, [string]$Game = "C:\Program Files (x86)\Steam\steamapps\common\Command and Conquer Red Alert 3")
$ErrorActionPreference = 'Stop'
$data = Join-Path $Game 'Data'
if (-not (Test-Path (Join-Path $data 'RA3_1.13.game'))) { throw "Red Alert 3 not found at $Game (pass -Game with its folder)." }
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$modDll = Join-Path $data 'winmm.dll'
$modDir = Join-Path $data 'RA3Access'
$mine = @($modDll, $modDir)

function Test-IsMod($path) {
    (Test-Path $path) -and ([Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($path)) -match 'RA3 Access')
}
# Size and time of every file under the game folder, except the mod's own.
function Get-Snapshot {
    $map = @{}
    Get-ChildItem $Game -Recurse -File -Force | Where-Object { $f = $_.FullName; -not ($mine | Where-Object { $f -eq $_ -or $f.StartsWith($_ + '\') }) } |
        ForEach-Object { $map[$_.FullName] = "$($_.Length)|$($_.LastWriteTimeUtc.Ticks)" }
    $map
}
function Test-Running { [bool](Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($Game, [StringComparison]::OrdinalIgnoreCase) }) }
if (Test-Running) { throw "Red Alert 3 is running. Close it first, then run this again." }

# ---- put back what versions 0.1 to 0.3 changed ----
$xinput = Join-Path $data 'xinput1_3.dll'
$xinputOrig = Join-Path $data 'xinput1_3_orig.dll'
if (Test-IsMod $xinput) {
    if (-not (Test-Path $xinputOrig)) { throw "xinput1_3.dll is an old RA3 Access build and the game's original is missing. In Steam, use Properties > Installed Files > Verify integrity, then run this again." }
    Copy-Item $xinputOrig $xinput -Force
    Remove-Item $xinputOrig
    "Restored the game's own xinput1_3.dll (it was replaced by RA3 Access 0.3 and earlier)."
} elseif (Test-Path $xinputOrig) {
    # The original is already back in place; only the copy is left over.
    if ((Get-FileHash $xinputOrig).Hash -eq (Get-FileHash $xinput).Hash) { Remove-Item $xinputOrig; "Removed the leftover xinput1_3_orig.dll." }
}
$xinputOld = Join-Path $data 'xinput1_3.old'
if (Test-IsMod $xinputOld) { Remove-Item $xinputOld; "Removed the leftover xinput1_3.old." }
# 0.3 and earlier put the NVDA client straight into Data; it now lives in Data\RA3Access.
$oldNvda = Join-Path $data 'nvdaControllerClient.dll'
$ourNvda = Join-Path $here 'nvda\nvdaControllerClient.dll'
if ((Test-Path $oldNvda) -and (Get-FileHash $oldNvda).Hash -eq (Get-FileHash $ourNvda).Hash) { Remove-Item $oldNvda; "Moved nvdaControllerClient.dll into the RA3Access folder." }

if ($Uninstall) {
    if (Test-Path $modDll) {
        if (-not (Test-IsMod $modDll)) { throw "$modDll is not RA3 Access; leaving it alone." }
        Remove-Item $modDll
    }
    if (Test-Path $modDir) { Remove-Item $modDir -Recurse }
    "RA3 Access removed. The game's files are untouched."
    return
}

# ---- install ----
if ((Test-Path $modDll) -and -not (Test-IsMod $modDll)) { throw "$modDll exists and isn't RA3 Access (another mod?). Not replacing it." }
$before = Get-Snapshot
Copy-Item (Join-Path $here 'build\winmm.dll') $modDll -Force
New-Item -ItemType Directory -Force $modDir | Out-Null
Copy-Item $ourNvda (Join-Path $modDir 'nvdaControllerClient.dll') -Force
Copy-Item (Join-Path $here 'nvda\license.txt') (Join-Path $modDir 'nvda-license.txt') -Force

# ---- check nothing of the game's changed ----
$after = Get-Snapshot
$changed = @($before.Keys | Where-Object { $after[$_] -ne $before[$_] }) + @($after.Keys | Where-Object { -not $before.ContainsKey($_) })
if ($changed.Count) { throw "These game files changed during install, which shouldn't happen: $($changed -join ', ')" }
"RA3 Access $((Select-String -Path (Join-Path $here 'src\ra3access.cpp') -Pattern '#define VERSION "([^"]+)"').Matches[0].Groups[1].Value) installed."
"Added: Data\winmm.dll and Data\RA3Access\. $($before.Count) game files checked, none changed."
