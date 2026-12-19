# One-time setup of this PC for the automated tests: turns on Windows Sandbox and schedules tests\nightly.ps1.
# Needs administrator rights (it asks) and, the first time, a restart for Windows Sandbox.
param([string]$At = '04:00')
$principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
    Start-Process powershell.exe -Verb RunAs -ArgumentList '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$PSCommandPath`"", '-At', $At
    exit
}
$ErrorActionPreference = 'Stop'
$restart = $false

$sandbox = Get-WindowsOptionalFeature -Online -FeatureName Containers-DisposableClientVM
if ($sandbox.State -ne 'Enabled') {
    Write-Host 'Turning on Windows Sandbox...'
    $restart = (Enable-WindowsOptionalFeature -Online -FeatureName Containers-DisposableClientVM -All -NoRestart).RestartNeeded
} else { Write-Host 'Windows Sandbox: already on.' }

# the game needs the desktop, so the task runs in the signed-in session, only when the PC has been idle for 10 minutes
$nightly = Join-Path $PSScriptRoot 'nightly.ps1'
$action = New-ScheduledTaskAction -Execute 'powershell.exe' -Argument "-NoProfile -ExecutionPolicy Bypass -WindowStyle Minimized -File `"$nightly`"" -WorkingDirectory (Split-Path $PSScriptRoot -Parent)
$trigger = New-ScheduledTaskTrigger -Daily -At $At
$settings = New-ScheduledTaskSettingsSet -WakeToRun -RunOnlyIfIdle -IdleDuration (New-TimeSpan -Minutes 10) -IdleWaitTimeout (New-TimeSpan -Hours 2) -ExecutionTimeLimit (New-TimeSpan -Hours 4) -DontStopOnIdleEnd
$user = [Security.Principal.WindowsIdentity]::GetCurrent().Name
$who = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive -RunLevel Limited
Register-ScheduledTask -TaskName 'Proper Grass nightly tests' -Action $action -Trigger $trigger -Settings $settings -Principal $who -Force | Out-Null
Write-Host "Scheduled 'Proper Grass nightly tests' every day at $At (only when the PC is idle; reports in build\nightly)."

if ($restart) { Write-Host 'Restart Windows to finish turning on Windows Sandbox.' }
Read-Host 'Press Enter to close'
