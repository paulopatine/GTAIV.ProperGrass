<#
.SYNOPSIS
    In-game test of GTAIV.ProperGrass: installs a build, starts the game, reads ProperGrass.log and reports.

.DESCRIPTION
    For each game folder: installs the .asi (backing up the one already there), turns on Profile=1, starts GTAIV.exe and
    watches ProperGrass.log until
      1. the version is detected and the hooks are installed (startup),
      2. a "[perf] MOD" line shows instanced plants being drawn (grass),
      3. without -Route: the game keeps running for -SoakSec more seconds with no exception inside the mod;
         with -Route: the mod, with the settings of release\ProperGrass.ini, walks the player through the route (fixed time and weather, no traffic), saves five
         views of each point and logs "[test] done". The screenshots are compared with the baseline of that install.
    Then it closes that game, puts the original .asi and INI back (unless -KeepBuild) and moves on to the next folder.

    The game must load a save by itself: turn on Skip Menu (FusionFix: Settings > Game; or SkipMenu=1 in ZolikaPatch.ini).

    Screenshots: <ShotsDir>\<install>\current\<point>_<view>.bmp, compared with ...\baseline\ (same names). A view fails
    when the image differs by more than -MaxDiff percent or the number of plants by more than -MaxInstDiff percent; ...\current\<point>_<view>.diff.png shows where it changed.
    The first run of an install (or -UpdateBaseline) stores the screenshots as its baseline.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File tests\smoke-test.ps1 -Asi build\GTAIV.ProperGrass.asi -Route tests\route.txt `
        -GameDir 'D:\SteamLibrary\steamapps\common\Grand Theft Auto IV\GTAIV;D:\Games\Grand Theft Auto IV 1080\GTAIV'
#>
param(
    [Parameter(Mandatory = $true)][string[]]$GameDir,
    [Parameter(Mandatory = $true)][string]$Asi,
    [string]$Route = '',                 # route file (see tests\route.txt); empty = plain smoke test
    [string]$ShotsDir = '',               # where the screenshots are kept; empty = tests\shots
    [double]$MaxDiff = 5.0,              # percent of average brightness difference allowed per view
    [double]$MaxInstDiff = 15.0,         # percent of difference in instanced plants allowed per view
    [switch]$UpdateBaseline,
    [int]$TimeoutSec = 240,              # from launch until instanced grass shows up
    [int]$SoakSec = 60,                  # without -Route: extra play time after that, watching for crashes
    [switch]$KeepBuild                   # leave the tested .asi installed (the INI is always restored)
)
$ErrorActionPreference = 'Stop'
$AsiName = 'GTAIV.ProperGrass.asi'
$RouteName = 'ProperGrass.route.txt'
$GameDir = @($GameDir | ForEach-Object { $_ -split ';' } | Where-Object { $_ })      # powershell -File passes a list as one string
$Asi = (Resolve-Path $Asi).Path
if ($Route) { $Route = (Resolve-Path $Route).Path }
if (-not $ShotsDir) { $ShotsDir = Join-Path $PSScriptRoot 'shots' }      # not a param default: Windows PowerShell leaves $PSScriptRoot empty there
$ReleaseIni = Join-Path $PSScriptRoot '..\release\ProperGrass.ini'

Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System; using System.Drawing; using System.Drawing.Imaging; using System.Runtime.InteropServices;
public static class ShotDiff {
    static byte[] Pixels(Bitmap b) {
        var d = b.LockBits(new Rectangle(0, 0, b.Width, b.Height), ImageLockMode.ReadOnly, PixelFormat.Format24bppRgb);
        var px = new byte[d.Stride * b.Height]; Marshal.Copy(d.Scan0, px, 0, px.Length); b.UnlockBits(d); return px;
    }
    // Average difference of brightness in percent, between blocks of 80x80 pixels: the game puts the plants in other spots every
    // time, so single pixels never match. Writes an image of the pixel differences (4x brighter) to diffPath.
    public static double Compare(string a, string b, string diffPath) {
        using (var A = new Bitmap(a)) using (var B = new Bitmap(b)) {
            if (A.Width != B.Width || A.Height != B.Height) return 100;
            byte[] pa = Pixels(A), pb = Pixels(B); int stride = pa.Length / A.Height;
            const int N = 80; int bw = (A.Width + N - 1) / N, bh = (A.Height + N - 1) / N; var blocks = new double[bw * bh];
            using (var D = new Bitmap(A.Width, A.Height, PixelFormat.Format24bppRgb)) {
                var dd = D.LockBits(new Rectangle(0, 0, D.Width, D.Height), ImageLockMode.WriteOnly, PixelFormat.Format24bppRgb);
                var po = new byte[dd.Stride * D.Height];
                for (int y = 0; y < A.Height; y++) for (int x = 0; x < A.Width; x++) {
                    int i = y * stride + 3 * x;
                    double la = 0.11 * pa[i] + 0.59 * pa[i + 1] + 0.30 * pa[i + 2], lb = 0.11 * pb[i] + 0.59 * pb[i + 1] + 0.30 * pb[i + 2];
                    double d = Math.Abs(la - lb); blocks[y / N * bw + x / N] += la - lb;
                    byte v = (byte)Math.Min(255.0, d * 4); int o = y * dd.Stride + 3 * x; po[o] = po[o + 1] = po[o + 2] = v;
                }
                Marshal.Copy(po, 0, dd.Scan0, po.Length); D.UnlockBits(dd); D.Save(diffPath, ImageFormat.Png);
            }
            double sum = 0; foreach (double b1 in blocks) sum += Math.Abs(b1);
            return sum / ((double)A.Width * A.Height) / 255.0 * 100.0;
        }
    }
}
'@

function Find-ModDir([string]$dir) {
    # the ASI loader finds plugins in plugins\ or next to the exe; keep using wherever this install has the mod
    foreach ($d in @((Join-Path $dir 'plugins'), $dir)) { if (Test-Path (Join-Path $d $AsiName)) { return $d } }
    $p = Join-Path $dir 'plugins'; New-Item -ItemType Directory -Force $p | Out-Null; return $p
}

function Get-GameProcess([string]$dir) {
    $exe = (Join-Path $dir 'GTAIV.exe').ToLower()
    @(Get-Process -Name GTAIV -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.ToLower() -eq $exe })
}

function Start-Game([string]$dir) {
    # a Steam install starts through Steam: starting the exe makes Steam ask to confirm the launcher's arguments
    if ($dir -match '\\steamapps\\common\\') { Start-Process 'steam://rungameid/12210' }
    else { Start-Process -FilePath (Join-Path $dir 'GTAIV.exe') -WorkingDirectory $dir }
}

# The Complete Edition runs under the Rockstar launcher, which stays open with an error message when the game crashes or is
# closed by this script, and then blocks the next start. Closes only a launcher opened since $since (by this test).
function Stop-Launcher([datetime]$since) {
    Get-Process -Name PlayGTAIV, Launcher, SocialClubHelper -ErrorAction SilentlyContinue |
        Where-Object { $_.Path -match '\\(Rockstar Games|GTAIV)\\' -and $_.StartTime -ge $since } | Stop-Process -Force -ErrorAction SilentlyContinue
}

# Asks the game to close, so the launcher sees a normal exit; kills it when it does not answer.
function Stop-Game([string]$dir) {
    Get-GameProcess $dir | ForEach-Object { [void]$_.CloseMainWindow() }
    for ($i = 0; $i -lt 10 -and (Get-GameProcess $dir).Count; $i++) { Start-Sleep -Seconds 1 }
    Get-GameProcess $dir | Stop-Process -Force -ErrorAction SilentlyContinue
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

# Copies the screenshots of this run and compares them with the install's baseline. Returns the views that failed.
function Compare-Shots([string]$mod, [string]$install, [string[]]$log) {
    $src = Join-Path $mod 'ProperGrass.shots'
    $cur = Join-Path $ShotsDir "$install\current"; $base = Join-Path $ShotsDir "$install\baseline"
    if (Test-Path $cur) { Remove-Item $cur -Recurse -Force }
    New-Item -ItemType Directory -Force $cur, $base | Out-Null
    Copy-Item (Join-Path $src '*.bmp') $cur -ErrorAction SilentlyContinue
    $failed = @()
    foreach ($m in ($log | Select-String -Pattern '\[test\] shot (\S+) view (\d) instances=(\d+)')) {
        $name = '{0}_{1}' -f $m.Matches[0].Groups[1].Value, $m.Matches[0].Groups[2].Value; $inst = [int]$m.Matches[0].Groups[3].Value
        $shot = Join-Path $cur "$name.bmp"; $ref = Join-Path $base "$name.bmp"; $refInst = Join-Path $base "$name.instances.txt"
        if (-not (Test-Path $shot)) { $failed += "$name (no screenshot)"; continue }
        if ($UpdateBaseline -or -not (Test-Path $ref)) { Copy-Item $shot $ref -Force; Set-Content $refInst $inst; Write-Host ("  {0,-24} instances {1,6}  stored as baseline" -f $name, $inst); continue }
        $diff = [ShotDiff]::Compare($shot, $ref, (Join-Path $cur "$name.diff.png"))
        $was = [int](Get-Content $refInst); $instDiff = 100.0 * [Math]::Abs($inst - $was) / [Math]::Max($was, 1)
        $bad = $diff -gt $MaxDiff -or $instDiff -gt $MaxInstDiff
        if ($bad) { $failed += ('{0} ({1:N1}%, instances {2} -> {3})' -f $name, $diff, $was, $inst) }
        Write-Host ("  {0,-24} instances {1,6} (baseline {2,6})  difference {3,5:N1}%  {4}" -f $name, $inst, $was, $diff, $(if ($bad) { 'FAIL' } else { 'ok' }))
    }
    return $failed
}

function Test-Game([string]$dir) {
    $r = [ordered]@{ Game = $dir; Version = '?'; Startup = 'no'; Grass = 'no'; Instances = 0; Result = 'FAIL'; Note = '' }
    if (-not (Test-Path (Join-Path $dir 'GTAIV.exe'))) { $r.Note = 'GTAIV.exe not found'; return $r }
    if ((Get-GameProcess $dir).Count) { $r.Note = 'the game is already running: close it first'; return $r }

    $mod = Find-ModDir $dir
    $asiPath = Join-Path $mod $AsiName; $iniPath = Join-Path $mod 'ProperGrass.ini'; $logPath = Join-Path $mod 'ProperGrass.log'
    $routePath = Join-Path $mod $RouteName
    $hadAsi = Test-Path $asiPath; $hadIni = Test-Path $iniPath; $hadRoute = Test-Path $routePath
    if ($hadAsi) { Copy-Item $asiPath "$asiPath.smoke-bak" -Force }
    if ($hadIni) { Copy-Item $iniPath "$iniPath.smoke-bak" -Force }
    if ($Route -or -not $hadIni) { Copy-Item $ReleaseIni $iniPath -Force }      # the route is compared with a baseline: the install's own settings must not change it
    $log = @(); $testStart = Get-Date
    try {
        Copy-Item $Asi $asiPath -Force
        Set-IniValue $iniPath 'Profile' '1'
        $points = 0
        if ($Route) {
            if ($hadRoute) { Copy-Item $routePath "$routePath.smoke-bak" -Force }      # it may hold newly recorded points
            if ($Route -ne $routePath) { Copy-Item $Route $routePath -Force }
            $points = @(Get-Content $routePath | Where-Object { $_ -match '^\s*[^#\s]' }).Count
            Set-IniValue $iniPath 'TestRoute' $RouteName; Set-IniValue $iniPath 'TestRun' '1'
            Remove-Item (Join-Path $mod 'ProperGrass.shots') -Recurse -Force -ErrorAction SilentlyContinue
        }
        Remove-Item $logPath -ErrorAction SilentlyContinue

        Start-Game $dir
        $start = Get-Date; $lastSeen = $start; $grassAt = $null; $tries = 1; $seen = $false; $steps = 0; $stepAt = $start
        while ($true) {
            Start-Sleep -Seconds 2
            $now = Get-Date; $log = Read-Shared $logPath
            if ((Get-GameProcess $dir).Count) { if (-not $seen) { $seen = $true; $start = $now }; $lastSeen = $now }

            $v = $log | Select-String -Pattern 'detected game version: (.+)$' | Select-Object -Last 1
            if ($v) { $r.Version = $v.Matches[0].Groups[1].Value }
            if ($log -match 'unsupported executable') { $r.Note = 'version not supported (see ProperGrass.log)'; break }
            if ($log -match '\[test\] disabled') { $r.Note = 'the test route could not find the script commands (see ProperGrass.log)'; break }
            if ($log -match 'hooks installed') { $r.Startup = 'ok' }
            $own = @($log | Select-String -Pattern '^\[.*\] \[exception\] .*GTAIV\.ProperGrass\.asi\+')
            if ($own.Count) { $r.Note = 'exception inside the mod: ' + $own[0].Line; break }
            foreach ($m in ($log | Select-String -Pattern '^\[.*\] \[perf\] MOD .*; (\d+) instances')) {
                $n = [int]$m.Matches[0].Groups[1].Value; if ($n -gt $r.Instances) { $r.Instances = $n }
            }
            if ($r.Instances -gt 0 -and -not $grassAt) { $r.Grass = 'ok'; $grassAt = $now }

            # the Rockstar launcher may need minutes to start the game, and the Complete Edition sometimes crashes right
            # there, before any plugin is loaded: start it again
            $gap = ($now - $lastSeen).TotalSeconds
            if ($log.Count -and $gap -gt 10) { $r.Note = 'the game closed or crashed (see ProperGrass.log and the Event Viewer)'; break }
            if (-not $log.Count -and $gap -gt $(if ($seen) { 15 } else { 240 })) {
                if ($tries -ge 5) { $r.Note = "the game did not start in $tries tries"; break }
                $tries++; Write-Host "  the game closed before the mod started: try $tries"
                Stop-Launcher $testStart; Start-Sleep -Seconds 20      # Steam refuses to start the game until it has noticed the launcher is gone
                Start-Game $dir
                $start = Get-Date; $lastSeen = $start; $seen = $false; continue
            }
            if ($Route) {
                if ($log -match '\[test\] done') {
                    if ($grassAt) { $r.Result = 'PASS' } else { $r.Note = 'the route ran without any plant (is there a save to load?)' }
                    break
                }
                $n = @($log -match '\[test\]').Count; if ($n -ne $steps) { $steps = $n; $stepAt = $now }
                if ($log -match '\[test\] at' -and ($now - $stepAt).TotalSeconds -ge 45) { $r.Note = 'the route stopped: ' + @($log -match '\[test\]')[-1]; break }
                if (($now - $start).TotalSeconds -ge $TimeoutSec + 40 * $points) { $r.Note = 'the route did not finish in time'; break }
            } else {
                if ($grassAt -and ($now - $grassAt).TotalSeconds -ge $SoakSec) { $r.Result = 'PASS'; break }
            }
            if (-not $grassAt -and ($now - $start).TotalSeconds -ge $TimeoutSec) {
                $r.Note = if ($r.Startup -eq 'ok') { 'no save loaded / no grass drawn in time (is Skip Menu on?)' } else { 'the mod did not start in time' }
                break
            }
        }
    }
    finally {
        Stop-Game $dir
        Stop-Launcher $testStart
        Start-Sleep -Seconds 3
        if (Test-Path $logPath) { Copy-Item $logPath (Join-Path $mod 'ProperGrass.smoke.log') -Force }
        if ($hadIni) { Move-Item "$iniPath.smoke-bak" $iniPath -Force } else { Remove-Item $iniPath -ErrorAction SilentlyContinue }
        if (Test-Path "$routePath.smoke-bak") { Move-Item "$routePath.smoke-bak" $routePath -Force }
        elseif ($Route -and -not $hadRoute) { Remove-Item $routePath -ErrorAction SilentlyContinue }
        if (-not $KeepBuild) {
            if ($hadAsi) { Move-Item "$asiPath.smoke-bak" $asiPath -Force } else { Remove-Item $asiPath -ErrorAction SilentlyContinue }
        } elseif ($hadAsi) { Remove-Item "$asiPath.smoke-bak" -ErrorAction SilentlyContinue }
    }
    if ($Route -and $r.Result -eq 'PASS') {
        $install = ($dir -replace '[:\\/]+', '_').Trim('_')
        $failed = @(Compare-Shots $mod $install $log)
        if ($failed.Count) { $r.Result = 'FAIL'; $r.Note = 'screenshots differ: ' + ($failed -join ', ') }
    }
    return $r
}

$results = foreach ($d in $GameDir) { Write-Host "== $d"; [pscustomobject](Test-Game $d) }
$results | Format-Table Result, Version, Startup, Grass, Instances, Note -AutoSize -Wrap
Write-Host "Logs saved as ProperGrass.smoke.log next to each plugin."
exit @($results | Where-Object { $_.Result -ne 'PASS' }).Count
