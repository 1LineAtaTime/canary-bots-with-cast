# Windows Task Scheduler, interactive logon. Do not restart an existing engine.
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
$desktop = Join-Path $env:ProgramFiles 'Docker\Docker\Docker Desktop.exe'
$wsl = Join-Path $env:WINDIR 'System32\wsl.exe'
if (-not (Get-Process -Name 'Docker Desktop', 'com.docker.backend' -ErrorAction SilentlyContinue)) {
    Start-Process -FilePath $desktop -WindowStyle Hidden
}
& $wsl -d Ubuntu --exec /usr/bin/python3 /home/daniel/.local/share/canary-autostart/start.py
exit $LASTEXITCODE
