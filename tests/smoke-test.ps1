<#
.SYNOPSIS
    In-game smoke test of GTAIV.ProperGrass: installs a build, starts the game, reads ProperGrass.log and reports.

.DESCRIPTION
    For each game folder: installs the .asi (backing up the one already there), turns on Profile=1, starts GTAIV.exe and
    watches ProperGrass.log until
      1. the version is detected and the hooks are installed (startup),
      2. a "[perf] MOD" line shows instanced plants being drawn (grass),
      3. the game keeps running for -SoakSec more seconds without an exception inside the mod.
    Then it closes that game, puts the original .asi and INI back (unless -KeepBuild) and moves on to the next folder.

    Step 2 needs the game to load a save by itself: turn on Skip Menu (FusionFix: Settings > Game; or SkipMenu=1 in
    ZolikaPatch.ini). Without it the test stops at the main menu and reports "no save loaded".

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File tests\smoke-test.ps1 -Asi build\GTAIV.ProperGrass.asi `
        -GameDir 'C:\Program Files (x86)\Steam\steamapps\common\Grand Theft Auto IV\GTAIV', 'D:\Games\Grand Theft Auto IV 1080\GTAIV'
#>
param(
    [Parameter(Mandatory = $true)][string[]]$GameDir,
    [Parameter(Mandatory = $true)][string]$Asi,
    [int]$TimeoutSec = 240,      # from launch until instanced grass shows up
    [int]$SoakSec = 60,          # extra play time after that, watching for crashes
    [switch]$KeepBuild           # leave the tested .asi installed (the INI is always restored)
)
$ErrorActionPreference = 'Stop'
$AsiName = 'GTAIV.ProperGrass.asi'
$Asi = (Resolve-Path $Asi).Path
$ReleaseIni = Join-Path $PSScriptRoot '..\release\ProperGrass.ini'

function Find-ModDir([string]$dir) {
    # the ASI loader finds plugins in plugins\ or next to the exe; keep using wherever this install has the mod
    foreach ($d in @((Join-Path $dir 'plugins'), $dir)) { if (Test-Path (Join-Path $d $AsiName)) { return $d } }
    $p = Join-Path $dir 'plugins'; New-Item -ItemType Directory -Force $p | Out-Null; return $p
}

function Get-GameProcess([string]$dir) {
    $exe = (Join-Path $dir 'GTAIV.exe').ToLower()
    @(Get-Process -Name GTAIV -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.ToLower() -eq $exe })
}

function Read-Shared([string]$path) {
    # the game keeps the log open for writing: open it with shared access
    if (-not (Test-Path $path)) { return @() }
    $fs = [IO.File]::Open($path, 'Open', 'Read', 'ReadWrite')
    try { $r = New-Object IO.StreamReader($fs); return $r.ReadToEnd() -split "`r?`n" } finally { $fs.Close() }
}

function Set-IniValue([string]$path, [string]$key, [string]$value) {
    $lines = @(Get-Content $path)
    if ($lines -match "^\s*$key\s*=") { $lines = $lines -replace "^\s*$key\s*=.*", "$key=$value" }
    else { $lines += "$key=$value" }      # [Main] is the only section, so appending keeps the key inside it
    Set-Content -Path $path -Value $lines -Encoding ASCII
}

function Test-Game([string]$dir) {
    $r = [ordered]@{ Game = $dir; Version = '?'; Startup = 'no'; Grass = 'no'; Instances = 0; Result = 'FAIL'; Note = '' }
    if (-not (Test-Path (Join-Path $dir 'GTAIV.exe'))) { $r.Note = 'GTAIV.exe not found'; return $r }
    if ((Get-GameProcess $dir).Count) { $r.Note = 'the game is already running: close it first'; return $r }

    $mod = Find-ModDir $dir
    $asiPath = Join-Path $mod $AsiName; $iniPath = Join-Path $mod 'ProperGrass.ini'; $logPath = Join-Path $mod 'ProperGrass.log'
    $hadAsi = Test-Path $asiPath; $hadIni = Test-Path $iniPath
    if ($hadAsi) { Copy-Item $asiPath "$asiPath.smoke-bak" -Force }
    if ($hadIni) { Copy-Item $iniPath "$iniPath.smoke-bak" -Force } else { Copy-Item $ReleaseIni $iniPath }
    try {
        Copy-Item $Asi $asiPath -Force
        Set-IniValue $iniPath 'Profile' '1'
        Remove-Item $logPath -ErrorAction SilentlyContinue

        Start-Process -FilePath (Join-Path $dir 'GTAIV.exe') -WorkingDirectory $dir | Out-Null
        $start = Get-Date; $seen = $false; $lastSeen = $start; $grassAt = $null
        while ($true) {
            Start-Sleep -Seconds 2
            $now = Get-Date; $log = Read-Shared $logPath
            if ((Get-GameProcess $dir).Count) { $seen = $true; $lastSeen = $now }

            $v = $log | Select-String -Pattern 'detected game version: (.+)$' | Select-Object -Last 1
            if ($v) { $r.Version = $v.Matches[0].Groups[1].Value }
            if ($log -match 'unsupported executable') { $r.Note = 'version not supported (see ProperGrass.log)'; break }
            if ($log -match 'hooks installed') { $r.Startup = 'ok' }
            $own = @($log | Select-String -Pattern '^\[.*\] \[exception\] .*GTAIV\.ProperGrass\.asi\+')
            if ($own.Count) { $r.Note = 'exception inside the mod: ' + $own[0].Line; break }
            foreach ($m in ($log | Select-String -Pattern '^\[.*\] \[perf\] MOD .*; (\d+) instances')) {
                $n = [int]$m.Matches[0].Groups[1].Value; if ($n -gt $r.Instances) { $r.Instances = $n }
            }
            if ($r.Instances -gt 0 -and -not $grassAt) { $r.Grass = 'ok'; $grassAt = $now }

            # a launcher (Steam) may restart the game under another process: allow a short gap before calling it closed
            $gone = ($seen -and ($now - $lastSeen).TotalSeconds -gt 10) -or (-not $seen -and ($now - $start).TotalSeconds -gt 60)
            if ($gone) { $r.Note = 'the game closed or crashed (see ProperGrass.log and the Event Viewer)'; break }
            if ($grassAt -and ($now - $grassAt).TotalSeconds -ge $SoakSec) { $r.Result = 'PASS'; break }
            if (-not $grassAt -and ($now - $start).TotalSeconds -ge $TimeoutSec) {
                $r.Note = if ($r.Startup -eq 'ok') { 'no save loaded / no grass drawn in time (is Skip Menu on?)' } else { 'the mod did not start in time' }
                break
            }
        }
    }
    finally {
        Get-GameProcess $dir | Stop-Process -Force -ErrorAction SilentlyContinue
        Start-Sleep -Seconds 3
        if (Test-Path $logPath) { Copy-Item $logPath (Join-Path $mod 'ProperGrass.smoke.log') -Force }
        if ($hadIni) { Move-Item "$iniPath.smoke-bak" $iniPath -Force } else { Remove-Item $iniPath -ErrorAction SilentlyContinue }
        if (-not $KeepBuild) {
            if ($hadAsi) { Move-Item "$asiPath.smoke-bak" $asiPath -Force } else { Remove-Item $asiPath -ErrorAction SilentlyContinue }
        } elseif ($hadAsi) { Remove-Item "$asiPath.smoke-bak" -ErrorAction SilentlyContinue }
    }
    return $r
}

$results = foreach ($d in $GameDir) { Write-Host "== $d"; [pscustomobject](Test-Game $d) }
$results | Format-Table Result, Version, Startup, Grass, Instances, Note -AutoSize -Wrap
Write-Host "Logs saved as ProperGrass.smoke.log next to each plugin."
exit @($results | Where-Object { $_.Result -ne 'PASS' }).Count
