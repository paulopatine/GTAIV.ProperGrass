<#
.SYNOPSIS
    Runs the in-game tests inside Windows Sandbox, without touching the game installs and without copying them.

.DESCRIPTION
    The game folders are mapped read-only into a Windows Sandbox. Inside it, tests\sandbox-inside.ps1 builds a mirror of
    each install (links to the big folders, copies of the small files) without DXVK and DLSS-IV, so the game runs on
    Microsoft's Direct3D 9 through the shared GPU, and runs tests\smoke-test.ps1 on the mirrors. The Sandbox closes
    itself at the end; results are in build\sandbox\result.txt and screenshots in tests\shots\sandbox.

    Vulkan does not reach a Sandbox, so DXVK is always left out: the tests with DXVK run on the PC itself (tests\nightly.ps1).
    The Complete Edition is not supported here (it needs Steam signed in).

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File tests\sandbox-test.ps1 -Route
#>
param(
    [string]$GameDir = 'D:\Games\Grand Theft Auto IV 1080\GTAIV;D:\Games\Grand Theft Auto IV 12043',
    [string]$Asi = '',                  # empty = build\GTAIV.ProperGrass.asi
    [switch]$Route,                     # run tests\route.txt with screenshots
    [switch]$UpdateBaseline,
    [string]$Overlay = '',              # folder inside the repository copied over each mirror, e.g. another FusionFix build
    [string]$Msys = 'C:\msys64',
    [int]$TimeoutMin = 40
)
$ErrorActionPreference = 'Stop'
$Repo = Split-Path $PSScriptRoot -Parent
$Run = Join-Path $Repo 'build\sandbox'
if (-not $Asi) { $Asi = Join-Path $Repo 'build\GTAIV.ProperGrass.asi' }
$Asi = (Resolve-Path $Asi).Path
if (-not $Asi.StartsWith($Repo, [StringComparison]::OrdinalIgnoreCase)) { throw "the build must be inside the repository (it is mapped into the Sandbox): $Asi" }

if (-not (Test-Path "$env:windir\System32\WindowsSandbox.exe")) {
    Write-Host 'Windows Sandbox is not installed: run tests\setup-test-machine.cmd once (it asks for administrator rights and a restart).'
    exit 2
}
if (Get-Process -Name 'WindowsSandbox*' -ErrorAction SilentlyContinue | Where-Object { $_.Name -notmatch 'Server|Service' }) { Write-Host 'A Windows Sandbox is already open: close it first (only one can run).'; exit 2 }

if ($Overlay) {
    $Overlay = (Resolve-Path $Overlay).Path
    if (-not $Overlay.StartsWith($Repo, [StringComparison]::OrdinalIgnoreCase)) { throw "the overlay must be inside the repository (it is mapped into the Sandbox): $Overlay" }
}

$env:MSYSTEM = 'MINGW32'; $env:CHERE_INVOKING = '1'; Push-Location $Repo
& (Join-Path $Msys 'usr\bin\bash.exe') -lc 'g++ -std=c++17 -O2 -s -shared -static -o build/sandbox-local.asi tests/sandbox-local.cpp'
$built = $LASTEXITCODE; Pop-Location
if ($built -ne 0) { throw 'could not build tests\sandbox-local.cpp' }

$games = @($GameDir -split ';' | Where-Object { $_ } | ForEach-Object { (Resolve-Path $_).Path.TrimEnd('\') })
New-Item -ItemType Directory -Force $Run | Out-Null
Remove-Item (Join-Path $Run '*') -Recurse -Force -ErrorAction SilentlyContinue

# what the Sandbox sees: the repository (read/write), each game and the saves in Documents (read-only)
$maps = @(@{ Host = $Repo; Box = 'C:\ProperGrass'; ReadOnly = 'false' })
$request = @{ Route = [bool]$Route; UpdateBaseline = [bool]$UpdateBaseline; Asi = 'C:\ProperGrass' + $Asi.Substring($Repo.Length); Overlay = ''; Games = @() }
if ($Overlay) { $request.Overlay = 'C:\ProperGrass' + $Overlay.Substring($Repo.Length) }
for ($i = 0; $i -lt $games.Count; $i++) {
    $maps += @{ Host = $games[$i]; Box = "C:\Host\Game$i"; ReadOnly = 'true' }
    $request.Games += @{ Box = "C:\Host\Game$i"; Name = ($games[$i] -replace '[:\\/]+', '_').Trim('_') }
}
$rockstar = Join-Path ([Environment]::GetFolderPath('MyDocuments')) 'Rockstar Games'
if (Test-Path $rockstar) { $maps += @{ Host = $rockstar; Box = 'C:\Host\RockstarDocuments'; ReadOnly = 'true' } }
$emuSaves = Join-Path $env:APPDATA 'Goldberg SocialClub Emu Saves'      # 1.2.0.43 keeps its saves here
if (Test-Path $emuSaves) { $maps += @{ Host = $emuSaves; Box = 'C:\Host\EmuSaves'; ReadOnly = 'true' } }
$request | ConvertTo-Json -Depth 4 | Set-Content (Join-Path $Run 'request.json') -Encoding UTF8

$folders = ($maps | ForEach-Object {
    "    <MappedFolder><HostFolder>$($_.Host)</HostFolder><SandboxFolder>$($_.Box)</SandboxFolder><ReadOnly>$($_.ReadOnly)</ReadOnly></MappedFolder>"
}) -join "`r`n"
$wsb = Join-Path $Run 'run.wsb'
@"
<Configuration>
  <vGPU>Enable</vGPU>
  <Networking>Enable</Networking>
  <MemoryInMB>16384</MemoryInMB>
  <MappedFolders>
$folders
  </MappedFolders>
  <LogonCommand>
    <Command>powershell -NoProfile -ExecutionPolicy Bypass -File C:\ProperGrass\tests\sandbox-inside.ps1</Command>
  </LogonCommand>
</Configuration>
"@ | Set-Content $wsb -Encoding UTF8

Write-Host "Starting Windows Sandbox for: $($games -join ', ')"
Start-Process $wsb
$done = Join-Path $Run 'done.txt'; $deadline = (Get-Date).AddMinutes($TimeoutMin)
while (-not (Test-Path $done) -and (Get-Date) -lt $deadline) { Start-Sleep -Seconds 10 }
$result = Join-Path $Run 'result.txt'
if (Test-Path $result) { Get-Content $result }
if (-not (Test-Path $done)) {
    Write-Host "No result after $TimeoutMin minutes (see build\sandbox\inside.log); closing the Sandbox."
    Get-Process -Name 'WindowsSandbox*' -ErrorAction SilentlyContinue | Where-Object { $_.Name -notmatch 'Server|Service' } | Stop-Process -Force
    exit 3
}
exit [int](Get-Content $done)
