# Nightly run on this PC (scheduled by tests\setup-test-machine.ps1): build, unit tests and the route on the Complete
# Edition (needs Steam; DXVK, DLSS-IV), then the route of the other installs in Windows Sandbox (Microsoft's Direct3D 9). Report in build\nightly\.
param(
    [string]$GameDir = 'D:\SteamLibrary\steamapps\common\Grand Theft Auto IV\GTAIV',
    [string]$SandboxGameDir = 'D:\Games\Grand Theft Auto IV 1080\GTAIV;D:\Games\Grand Theft Auto IV 12043',
    [string]$Msys = 'C:\msys64'
)
$Repo = Split-Path $PSScriptRoot -Parent
$Dir = Join-Path $Repo 'build\nightly'
New-Item -ItemType Directory -Force $Dir | Out-Null
$Report = Join-Path $Dir ((Get-Date -Format 'yyyy-MM-dd_HHmm') + '.txt')
function Say([string]$text) { $text | Tee-Object -FilePath $Report -Append }
Push-Location $Repo
try {
    Say "Proper Grass nightly $(Get-Date -Format s)"
    if (Get-Process -Name GTAIV -ErrorAction SilentlyContinue) { Say 'skipped: a game is running'; exit 0 }
    if (Get-Command git -ErrorAction SilentlyContinue) { Say "code: $(git rev-parse --abbrev-ref HEAD) $(git log -1 --oneline) $(if (git status --porcelain) { '(+ uncommitted changes)' })" }

    $exes = @("$GameDir;$SandboxGameDir" -split ';' | Where-Object { $_ } | ForEach-Object { Join-Path $_ 'GTAIV.exe' })
    $env:MSYSTEM = 'MINGW32'; $env:CHERE_INVOKING = '1'
    & (Join-Path $Msys 'usr\bin\bash.exe') -lc './build.sh && tests/run.sh "$@"' bash @exes *>&1 | Out-String -Width 400 | Tee-Object -FilePath $Report -Append
    $fails = [int]($LASTEXITCODE -ne 0)

    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\smoke-test.ps1 -Asi build\GTAIV.ProperGrass.asi -Route tests\route.txt -GameDir $GameDir *>&1 |
        Out-String -Width 400 | Tee-Object -FilePath $Report -Append
    $fails += [int]($LASTEXITCODE -ne 0)

    Say '== Windows Sandbox (without DXVK)'
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File tests\sandbox-test.ps1 -Route -GameDir $SandboxGameDir *>&1 | Out-String -Width 400 | Tee-Object -FilePath $Report -Append
    $fails += [int]($LASTEXITCODE -ne 0)

    Say "RESULT: $(if ($fails) { "$fails part(s) failed" } else { 'all passed' })"
}
finally { Pop-Location }
