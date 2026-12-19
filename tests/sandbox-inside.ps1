# Runs inside Windows Sandbox (started by tests\sandbox-test.ps1). Installs the runtimes the game needs, builds a
# mirror of each mapped install and runs tests\smoke-test.ps1 on the mirrors. Shuts the Sandbox down at the end.
$ErrorActionPreference = 'Stop'
$Repo = 'C:\ProperGrass'
$Run = Join-Path $Repo 'build\sandbox'
$Cache = Join-Path $Repo 'build\sandbox-cache'      # downloads kept between runs
Start-Transcript (Join-Path $Run 'inside.log') | Out-Null
$fails = 99
try {
    $req = Get-Content (Join-Path $Run 'request.json') -Raw | ConvertFrom-Json
    New-Item -ItemType Directory -Force $Cache | Out-Null

    # Runtimes a clean Windows lacks: DirectX 9 extras (d3dx9_43 and friends), Visual C++ (FusionFix, ASI loaders).
    function Get-Cached([string]$name, [string]$url) {
        $f = Join-Path $Cache $name
        if (-not (Test-Path $f)) { Write-Host "downloading $name"; Invoke-WebRequest $url -OutFile $f -UseBasicParsing }
        return $f
    }
    $dx = Join-Path $Cache 'directx'
    if (-not (Test-Path (Join-Path $dx 'DXSETUP.exe'))) {
        $pkg = Get-Cached 'directx_Jun2010_redist.exe' 'https://download.microsoft.com/download/8/4/A/84A35BF1-DAFE-4AE8-82AF-AD2AE20B6B14/directx_Jun2010_redist.exe'
        Start-Process $pkg -ArgumentList '/Q', "/T:$dx" -Wait
    }
    Start-Process (Join-Path $dx 'DXSETUP.exe') -ArgumentList '/silent' -Wait
    Start-Process (Get-Cached 'vc_redist.x86.exe' 'https://aka.ms/vs/17/release/vc_redist.x86.exe') -ArgumentList '/install', '/quiet', '/norestart' -Wait
    $sp1 = Get-Cached 'vcredist2005sp1_x86.exe' 'https://download.microsoft.com/download/8/B/4/8B42259F-5D70-43F4-AC2E-4B208FD8D66A/vcredist_x86.EXE'      # GTAIV.exe 1.0.8.0
    Start-Process $sp1 -ArgumentList '/q' -Wait
    foreach ($g in $req.Games) {      # the older Visual C++ the game packs ship with (Redistributables, _Redist)
        Get-ChildItem $g.Box -Directory | Where-Object Name -match 'redist' |
            ForEach-Object { Get-ChildItem $_.FullName -Recurse -Filter 'vcredist*.exe' } |
            ForEach-Object { Write-Host "installing $($_.FullName)"; Start-Process $_.FullName -ArgumentList '/q' -Wait }
    }

    # Saves and profiles that live in Documents (1.2.0.x); 1.0.8.0 keeps them in the game folder (Savefiles)
    $docs = 'C:\Host\RockstarDocuments'
    if (Test-Path $docs) { Copy-Item $docs (Join-Path ([Environment]::GetFolderPath('MyDocuments')) 'Rockstar Games') -Recurse -Force }

    if (Test-Path 'C:\Host\EmuSaves') { Copy-Item 'C:\Host\EmuSaves' (Join-Path $env:APPDATA 'Goldberg SocialClub Emu Saves') -Recurse -Force }
    Set-NetFirewallProfile -All -NotifyOnListen False      # no question about the game's network access over its window

    # Mirror of an install: links to the big folders (read-only, from the host), real copies of the files in the game
    # folder, of plugins\ and of small folders (configs, saves, logs are written there). DXVK, DLSS-IV and leftovers of
    # earlier test runs stay out.
    $skip = '^(d3d9\.dll|dxgi\.dll|dxvk\.conf|d3d9\.cfg|DLSS-IV.*|DLSSIV|.*\.bak|.*\.log|.*\.dxvk-cache|ProperGrass\.shots|crash file|unins.*)$'
    function Test-Small([string]$dir) {      # under 50 MB; stops counting as soon as it is not
        $sum = 0
        foreach ($f in [IO.Directory]::EnumerateFiles($dir, '*', 'AllDirectories')) { $sum += (New-Object IO.FileInfo $f).Length; if ($sum -gt 50MB) { return $false } }
        return $true
    }
    function New-Mirror([string]$src, [string]$dst) {
        New-Item -ItemType Directory -Force $dst | Out-Null
        foreach ($e in Get-ChildItem -LiteralPath $src -Force) {
            if ($e.Name -match $skip) { continue }
            $to = Join-Path $dst $e.Name
            if (-not $e.PSIsContainer) { Copy-Item -LiteralPath $e.FullName $to -Force; continue }
            if ($e.Name -eq 'plugins' -or (Test-Small $e.FullName)) { New-Mirror $e.FullName $to }
            else { New-Item -ItemType SymbolicLink -Path $to -Target $e.FullName | Out-Null }
        }
    }
    $dirs = @()
    foreach ($g in $req.Games) {
        $dst = Join-Path 'C:\Games' $g.Name
        Write-Host "mirror of $($g.Name)"
        New-Mirror $g.Box $dst
        if ($req.Overlay) { Write-Host "overlay $($req.Overlay)"; Copy-Item (Join-Path $req.Overlay '*') $dst -Recurse -Force }
        $plugins = Join-Path $dst 'plugins'; if (-not (Test-Path $plugins)) { $plugins = $dst }
        Copy-Item (Join-Path $Repo 'build\sandbox-local.asi') $plugins      # the game refuses to start in the Sandbox's remote session
        $cl = Join-Path $dst 'commandline.txt'      # the Sandbox window is not the host's 2560x1440 screen
        if (Test-Path $cl) { (Get-Content $cl) | Where-Object { $_ -notmatch '^-(width|height|refreshrate)\b' } | Set-Content $cl }
        $dirs += $dst
    }

    $psArgs = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $Repo 'tests\smoke-test.ps1'),
                '-Asi', $req.Asi, '-GameDir', ($dirs -join ';'), '-ShotsDir', (Join-Path $Repo 'tests\shots\sandbox'))
    if ($req.Route) { $psArgs += @('-Route', (Join-Path $Repo 'tests\route.txt')) }
    if ($req.UpdateBaseline) { $psArgs += '-UpdateBaseline' }
    $ErrorActionPreference = 'Continue'      # with Stop, an error line of the test ends this script
    & powershell.exe @psArgs *>&1 | Out-String -Width 400 | Tee-Object (Join-Path $Run 'result.txt')
    $fails = $LASTEXITCODE
    foreach ($d in $dirs) {      # keep the logs: the Sandbox is wiped when it closes
        Get-ChildItem $d -Recurse -Filter 'ProperGrass*.log' -ErrorAction SilentlyContinue |
            ForEach-Object { Copy-Item $_.FullName (Join-Path $Run ('{0}.{1}' -f (Split-Path $d -Leaf), $_.Name)) }
    }
}
catch { Write-Host "sandbox run failed: $_"; $_ | Out-String | Add-Content (Join-Path $Run 'result.txt') }
finally {
    Stop-Transcript | Out-Null
    "$fails" | Set-Content (Join-Path $Run 'done.txt') -Encoding ASCII
    shutdown.exe /s /t 5
}
