<#
.SYNOPSIS
    Build a self-contained "CanaryLocal" folder (and zip) to copy to another PC (#482).

.DESCRIPTION
    The folder holds everything the launcher needs, with no git checkout:
        Start Canary Local.cmd            double-click to play
        BUILD_INFO                        commit + commit date of this build (the self-update compares it)
        config.lua                        the server profile: -ProfileConfig (e.g. the LXC's), scrubbed
        data\ data-otservbr-global\ database\ schema.sql key.pem      from this checkout
        local-server\bin\canary.exe       -CanaryExe
        tools\local_launcher\             the launcher
    The map (otservbr.otbm, ~180 MB) is included when this checkout has it, else canary downloads it.

    Scrubbing: database credentials, ip, Discord webhook and cast operator password are replaced (the
    launcher writes its own local values at every start), then the file is scanned for any private IP
    or password-looking value left; the script stops if it finds one.

.EXAMPLE
    .\New-LocalPackage.ps1 -CanaryExe E:\TibiaCanary\cbw\p482-build\bin\canary.exe -ProfileConfig .work\p482b\lxc_config.lua -OutDir E:\TibiaCanary\CanaryLocal -Zip
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$CanaryExe,
    [Parameter(Mandatory)][string]$ProfileConfig,
    [Parameter(Mandatory)][string]$OutDir,
    [switch]$Zip,
    [switch]$NoMap
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2
$Repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$CanaryExe = (Resolve-Path $CanaryExe).Path
$ProfileConfig = (Resolve-Path $ProfileConfig).Path

if (Test-Path $OutDir) {
    if (Test-Path (Join-Path $OutDir 'local-server\db')) { throw "$OutDir holds a local database (local-server\db) - pick another folder; this script never deletes one" }
    Remove-Item -Recurse -Force $OutDir
}
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$OutDir = (Resolve-Path $OutDir).Path

function Copy-Tree([string]$rel, [string[]]$excludeFiles = @()) {
    $src = Join-Path $Repo $rel
    if (-not (Test-Path $src)) { Write-Host "  (no $rel in the checkout)"; return }
    $rcArgs = @($src, (Join-Path $OutDir $rel), '/E', '/NFL', '/NDL', '/NJH', '/NJS', '/NP', '/XD', '.git')
    if ($excludeFiles -and @($excludeFiles).Count -gt 0) { $rcArgs += '/XF'; $rcArgs += $excludeFiles }
    & robocopy @rcArgs | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "robocopy failed for $rel (exit $LASTEXITCODE)" }
    Write-Host "  $rel"
}

Write-Host 'Server files'
$mapEx = @(); if ($NoMap) { $mapEx = @('otservbr.otbm') }
Copy-Tree 'data'
Copy-Tree 'data-otservbr-global' -excludeFiles $mapEx
Copy-Tree 'data-canary'
Copy-Tree 'database'
foreach ($f in @('schema.sql', 'key.pem')) { Copy-Item -Force (Join-Path $Repo $f) (Join-Path $OutDir $f); Write-Host "  $f" }

Write-Host 'Launcher'
$ld = Join-Path $OutDir 'tools\local_launcher'
New-Item -ItemType Directory -Force -Path $ld | Out-Null
foreach ($f in @('Start-CanaryLocal.ps1', 'login_service.ps1', 'launcher.config.json', 'README.md', 'New-LocalPackage.ps1')) {
    Copy-Item -Force (Join-Path $PSScriptRoot $f) (Join-Path $ld $f)
}
$cmd = "@echo off`r`nREM Double-click to play. See tools\local_launcher\README.md.`r`ntitle Canary Local Launcher`r`npowershell.exe -NoProfile -ExecutionPolicy Bypass -File `"%~dp0tools\local_launcher\Start-CanaryLocal.ps1`" %*`r`n"
[IO.File]::WriteAllText((Join-Path $OutDir 'Start Canary Local.cmd'), $cmd, (New-Object Text.ASCIIEncoding))

Write-Host 'canary.exe'
$bin = Join-Path $OutDir 'local-server\bin'
New-Item -ItemType Directory -Force -Path $bin | Out-Null
Copy-Item -Force $CanaryExe (Join-Path $bin 'canary.exe')

Write-Host 'config.lua (scrubbed server profile)'
$text = Get-Content -Raw -Encoding UTF8 $ProfileConfig
$scrub = [ordered]@{
    ip = '"127.0.0.1"'; mysqlHost = '"127.0.0.1"'; mysqlUser = '"root"'; mysqlPass = '""'; mysqlDatabase = '"canary_local"'
    mysqlDatabaseBackup = 'false'; mysqlPort = '3316'; mysqlSock = '""'; discordWebhookURL = '""'; castOperatorPassword = '""'
}
foreach ($k in $scrub.Keys) {
    $rx = "(?m)^([ \t]*$([regex]::Escape($k))[ \t]*=)[^\r\n]*"
    $text = [regex]::Replace($text, $rx, [System.Text.RegularExpressions.MatchEvaluator] { param($m) "$($m.Groups[1].Value) $($scrub[$k])" })
}
$leaks = @()
foreach ($l in ($text -split "`n")) {
    $code = ($l -split '--', 2)[0]
    if ($code -match '\b(10|192\.168|172\.(1[6-9]|2\d|3[01]))\.\d+\.\d+(\.\d+)?\b') { $leaks += $l.Trim() }
    elseif ($code -match '(?i)(pass|secret|token|webhook)[A-Za-z]*\s*=\s*"[^"]+"' -and $code -notmatch '^\s*passwordType\s*=') { $leaks += $l.Trim() }
}
if ($leaks.Count) { throw "config.lua still holds private values after scrubbing (fix the scrub list):`n  $(($leaks | ForEach-Object { ($_ -replace '=.*', '= <hidden>') }) -join "`n  ")" }
[IO.File]::WriteAllText((Join-Path $OutDir 'config.lua'), $text, (New-Object Text.UTF8Encoding($false)))

Write-Host 'BUILD_INFO'
$commit = (& git -C $Repo rev-parse HEAD).Trim()
$committed = (& git -C $Repo log -1 --format=%cI).Trim()
$dirty = (& git -C $Repo status --porcelain --untracked-files=no) -ne $null
$info = "commit=$commit`r`ncommitted=$committed`r`nsource=local build$(if ($dirty) { ' (uncommitted changes)' })`r`nbuilt=$((Get-Date).ToUniversalTime().ToString('o'))`r`n"
[IO.File]::WriteAllText((Join-Path $OutDir 'BUILD_INFO'), $info, (New-Object Text.UTF8Encoding($false)))

$mb = [Math]::Round(((Get-ChildItem $OutDir -Recurse -File | Measure-Object Length -Sum).Sum / 1MB), 0)
Write-Host "Package: $OutDir ($mb MB, commit $($commit.Substring(0, 9)) from $committed)" -ForegroundColor Green
if ($Zip) {
    $z = "$OutDir.zip"
    if (Test-Path $z) { Remove-Item -Force $z }
    Compress-Archive -Path (Join-Path $OutDir '*') -DestinationPath $z -CompressionLevel Optimal
    Write-Host "Zip:     $z ($([Math]::Round((Get-Item $z).Length / 1MB, 0)) MB)" -ForegroundColor Green
}
