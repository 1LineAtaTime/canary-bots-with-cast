<#
    Start-CanaryLocal.ps1 -- one-click launcher for the Canary bot server (#482).

    Double-click "Start Canary Local.cmd" (next to this file). It decides where to play:

      REMOTE  the configured server (the LXC) answers -> only the game client starts, pointed at it.
      LOCAL   it does not -> a private, local stack starts, in order, each step health-checked:
                1. MariaDB      portable ZIP (downloaded once, pinned version + sha256), own datadir,
                                loopback only, own port, random root password kept in state.json
                2. provision    first run only: schema.sql + database/bots/*.sql in the order of
                                database/bots/import.sh, then the id-range bump (idempotent: a
                                marker records success; a failed import is dropped and retried)
                3. login        tools/local_launcher/login_service.ps1, the stand-in for login.php
                                (protocol 13+ clients log in over HTTP)
                4. canary.exe   private run dir (its own config.lua generated from the repo's, with
                                the DB / ports / ip overridden; junctions to data dirs), waits for
                                "<serverName> server online!"
                5. client       OTClient with a generated init.lua (login URL, port, protocol) in an
                                overlay folder -- the installed client is never modified
              When the client closes (10 s relaunch grace) everything stops in reverse order:
              canary (Ctrl+Break = graceful save), login service, MariaDB.

    Never touches a remote database. The local config.lua is generated with mysqlHost=127.0.0.1 and
    the launcher refuses to start canary if the generated file says anything else, or names one of
    the shared databases (canary, canary_1525_port).

    USAGE
        .\Start-CanaryLocal.ps1                    auto: remote if reachable, else local
        .\Start-CanaryLocal.ps1 -Mode Local        force the local stack
        .\Start-CanaryLocal.ps1 -Mode Remote       client only, against the remote server
        .\Start-CanaryLocal.ps1 -Check             dry run: report the decision, paths, ports; start nothing
        .\Start-CanaryLocal.ps1 -NoClient          server stack only; Enter (or -RunSeconds) stops it
        .\Start-CanaryLocal.ps1 -Stop              stop a stack a previous run left behind
        .\Start-CanaryLocal.ps1 -Reprovision       drop and re-import the local database (asks first)

    Settings: launcher.config.json (defaults, committed) overlaid by launcher.local.json (yours,
    gitignored). See README.md.
#>
[CmdletBinding()]
param(
    [ValidateSet('Auto', 'Local', 'Remote')][string]$Mode = '',
    [switch]$Check,
    [switch]$NoClient,
    [int]$RunSeconds = 0,
    [switch]$Stop,
    [switch]$Reprovision,
    [switch]$HiddenClient,
    [switch]$NoPause,
    [string]$ConfigFile = ''
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2

# ----------------------------------------------------------------------------
#  Paths and settings
# ----------------------------------------------------------------------------
$LauncherDir = $PSScriptRoot
if (-not $LauncherDir) { $LauncherDir = Split-Path -Parent $MyInvocation.MyCommand.Definition }
$RepoRoot = (Resolve-Path (Join-Path $LauncherDir '..\..')).Path

function Merge-Settings($base, $over) {
    if ($null -eq $over) { return $base }
    foreach ($p in $over.PSObject.Properties) {
        $b = $base.PSObject.Properties[$p.Name]
        if ($b -and $b.Value -is [System.Management.Automation.PSCustomObject] -and $p.Value -is [System.Management.Automation.PSCustomObject]) {
            Merge-Settings $b.Value $p.Value | Out-Null
        } elseif ($b) {
            $b.Value = $p.Value
        } else {
            $base | Add-Member -NotePropertyName $p.Name -NotePropertyValue $p.Value
        }
    }
    return $base
}

$Cfg = Get-Content -Raw -Encoding UTF8 (Join-Path $LauncherDir 'launcher.config.json') | ConvertFrom-Json
$localCfgFile = $(if ($ConfigFile) { $ConfigFile } else { Join-Path $LauncherDir 'launcher.local.json' })
if (Test-Path $localCfgFile) {
    $Cfg = Merge-Settings $Cfg (Get-Content -Raw -Encoding UTF8 $localCfgFile | ConvertFrom-Json)
}
if (-not $Mode) { $Mode = $Cfg.mode }

function Resolve-RepoPath([string]$p) {
    if (-not $p) { return '' }
    $p = [Environment]::ExpandEnvironmentVariables($p)
    if ([IO.Path]::IsPathRooted($p)) { return $p }
    return (Join-Path $RepoRoot $p)
}

$L = $Cfg.local
$Root      = Resolve-RepoPath $L.root
$DbDir     = Join-Path $Root 'db'
$RunDir    = Join-Path $Root 'run'
$LogDir    = Join-Path $Root 'logs'
$ClientOverlay = Join-Path $Root 'client'
$StateFile = Join-Path $Root 'state.json'
$PidFile   = Join-Path $Root 'pids.json'
$DenyDatabases = @('canary', 'canary_1525_port')

# ----------------------------------------------------------------------------
#  Output helpers
# ----------------------------------------------------------------------------
function Write-Step([string]$t) { Write-Host "`n=== $t ===" -ForegroundColor Cyan }
function Write-Ok([string]$t)   { Write-Host "  [ok] $t" -ForegroundColor Green }
function Write-Warn([string]$t) { Write-Host "  [!!] $t" -ForegroundColor Yellow }
function Write-Bad([string]$t)  { Write-Host "  [XX] $t" -ForegroundColor Red }
function Write-Info([string]$t) { Write-Host "       $t" -ForegroundColor Gray }

function Test-Port([string]$TargetHost, [int]$Port, [int]$TimeoutMs = 800) {
    try {
        $c = New-Object System.Net.Sockets.TcpClient
        $iar = $c.BeginConnect($TargetHost, $Port, $null, $null)
        $ok = $iar.AsyncWaitHandle.WaitOne($TimeoutMs, $false)
        $connected = $ok -and $c.Connected
        $c.Close()
        return [bool]$connected
    } catch { return $false }
}

function Get-PortOwner([int]$Port) {
    try {
        $c = Get-NetTCPConnection -State Listen -LocalPort $Port -ErrorAction Stop | Select-Object -First 1
        $p = Get-Process -Id $c.OwningProcess -ErrorAction SilentlyContinue
        if ($p) { return "$($p.ProcessName) (pid $($p.Id))" }
        return "pid $($c.OwningProcess)"
    } catch { return $null }
}

function Get-State {
    if (Test-Path $StateFile) { return (Get-Content -Raw $StateFile | ConvertFrom-Json) }
    return $null
}
function Save-State($s) {
    New-Item -ItemType Directory -Force -Path $Root | Out-Null
    $s | ConvertTo-Json -Depth 5 | Set-Content -Path $StateFile -Encoding UTF8
}

function New-RandomPassword {
    $bytes = New-Object byte[] 18
    [System.Security.Cryptography.RandomNumberGenerator]::Create().GetBytes($bytes)
    return ([Convert]::ToBase64String($bytes) -replace '[^A-Za-z0-9]', 'x')
}

function Get-Sha256([string]$file) { return (Get-FileHash -Algorithm SHA256 -Path $file).Hash.ToLowerInvariant() }

# ----------------------------------------------------------------------------
#  Tracked processes (so a later run, or -Stop, can clean up after a crash)
# ----------------------------------------------------------------------------
$script:Procs = [ordered]@{}
function Save-Pids {
    New-Item -ItemType Directory -Force -Path $Root | Out-Null
    $o = [ordered]@{}
    foreach ($k in $script:Procs.Keys) { $o[$k] = $script:Procs[$k] }
    $o | ConvertTo-Json | Set-Content -Path $PidFile -Encoding UTF8
}
function Add-TrackedProc([string]$name, [int]$procId) { $script:Procs[$name] = $procId; Save-Pids }

# A process counts as ours only if its executable lives under our root, or (powershell / cmd) its
# command line names our root / launcher dir. Never kill anything else: other rigs run canary too.
function Test-OurProcess([int]$procId) {
    $w = Get-CimInstance Win32_Process -Filter "ProcessId = $procId" -ErrorAction SilentlyContinue
    if (-not $w) { return $false }
    $hay = "$($w.ExecutablePath) $($w.CommandLine)"
    return ($hay -like "*$Root*") -or ($hay -like "*$LauncherDir*")
}

# ----------------------------------------------------------------------------
#  Binaries
# ----------------------------------------------------------------------------
function Find-CanaryExe {
    $cands = @()
    if ($L.canaryExe) { $cands += (Resolve-RepoPath $L.canaryExe) }
    $cands += (Join-Path $Root 'bin\canary.exe')
    foreach ($preset in @('windows-release', 'windows-release-v143')) {
        $cands += (Join-Path $RepoRoot "build\$preset\bin\canary.exe")
        $cands += (Join-Path $RepoRoot "build\$preset\canary.exe")
    }
    foreach ($c in $cands) { if ($c -and (Test-Path $c)) { return (Resolve-Path $c).Path } }
    return $null
}

function Get-MariaDbDir {
    if ($L.mariadb.dir) { return (Resolve-RepoPath $L.mariadb.dir) }
    return (Join-Path $Root "mariadb\mariadb-$($L.mariadb.version)-winx64")
}

function Install-MariaDb {
    $dir = Get-MariaDbDir
    if (Test-Path (Join-Path $dir 'bin\mariadbd.exe')) { return $dir }
    if ($L.mariadb.dir) { throw "mariadb.dir is set but $dir\bin\mariadbd.exe does not exist" }
    $zipDir = Join-Path $Root 'mariadb'
    New-Item -ItemType Directory -Force -Path $zipDir | Out-Null
    $zip = Join-Path $zipDir ([IO.Path]::GetFileName($L.mariadb.url))
    if (-not (Test-Path $zip) -or (Get-Sha256 $zip) -ne $L.mariadb.sha256.ToLowerInvariant()) {
        Write-Info "downloading $($L.mariadb.url)"
        [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
        $old = $ProgressPreference; $ProgressPreference = 'SilentlyContinue'
        try { Invoke-WebRequest -Uri $L.mariadb.url -OutFile $zip -UseBasicParsing } finally { $ProgressPreference = $old }
    }
    $sum = Get-Sha256 $zip
    if ($sum -ne $L.mariadb.sha256.ToLowerInvariant()) {
        Remove-Item -Force $zip
        throw "MariaDB ZIP checksum mismatch (got $sum, want $($L.mariadb.sha256)) - deleted, nothing extracted"
    }
    Write-Info "extracting (sha256 verified)"
    Expand-Archive -Path $zip -DestinationPath $zipDir -Force
    if (-not (Test-Path (Join-Path $dir 'bin\mariadbd.exe'))) { throw "extracted ZIP has no $dir\bin\mariadbd.exe" }
    return $dir
}

# ----------------------------------------------------------------------------
#  MariaDB
# ----------------------------------------------------------------------------
function Invoke-MariaDb([string]$MariaDir, [string]$Pass, [string]$Sql = '', [string]$InFile = '', [string]$Db = '', [int]$TimeoutSec = 600) {
    $client = Join-Path $MariaDir 'bin\mariadb.exe'
    $out = [IO.Path]::GetTempFileName(); $err = [IO.Path]::GetTempFileName()
    $inp = $InFile
    $tmpIn = $null
    if (-not $inp) { $tmpIn = [IO.Path]::GetTempFileName(); Set-Content -Path $tmpIn -Value $Sql -Encoding UTF8; $inp = $tmpIn }
    $env:MYSQL_PWD = $Pass
    try {
        $cliArgs = @('--host=127.0.0.1', "--port=$($L.dbPort)", '--user=root', '--skip-ssl', '--default-character-set=utf8mb4', '-N', '-B')
        if ($Db) { $cliArgs += $Db }
        $p = Start-Process -FilePath $client -ArgumentList $cliArgs -NoNewWindow -PassThru -RedirectStandardInput $inp -RedirectStandardOutput $out -RedirectStandardError $err
        $null = $p.Handle
        if (-not $p.WaitForExit($TimeoutSec * 1000)) { try { $p.Kill() } catch { }; throw "mariadb client timed out after ${TimeoutSec}s" }
        $o = Get-Content -Raw $out
        $e = (Get-Content $err | Where-Object { $_ -notmatch 'Using a password' }) -join "`n"
        if ($p.ExitCode -ne 0) { throw "mariadb exit $($p.ExitCode): $e" }
        return $o
    } finally {
        Remove-Item Env:MYSQL_PWD -ErrorAction SilentlyContinue
        Remove-Item -Force $out, $err -ErrorAction SilentlyContinue
        if ($tmpIn) { Remove-Item -Force $tmpIn -ErrorAction SilentlyContinue }
    }
}

function Initialize-DataDir([string]$MariaDir, [string]$Pass) {
    if (Test-Path (Join-Path $DbDir 'mysql')) { return }
    New-Item -ItemType Directory -Force -Path (Split-Path $DbDir) | Out-Null
    Write-Info "initialising datadir $DbDir"
    $installer = Join-Path $MariaDir 'bin\mariadb-install-db.exe'
    if (-not (Test-Path $installer)) { $installer = Join-Path $MariaDir 'bin\mysql_install_db.exe' }
    $log = Join-Path $LogDir 'mariadb-install-db.log'
    $p = Start-Process -FilePath $installer -ArgumentList @("--datadir=$DbDir", "--port=$($L.dbPort)", "--password=$Pass") `
        -NoNewWindow -PassThru -RedirectStandardOutput $log -RedirectStandardError "$log.err"
    $null = $p.Handle
    $p.WaitForExit()
    if ($p.ExitCode -ne 0) { throw "mariadb-install-db failed (exit $($p.ExitCode)), see $log" }
}

function Write-MyIni {
    $ini = @"
[mysqld]
datadir=$($DbDir -replace '\\','/')
port=$($L.dbPort)
bind-address=127.0.0.1
max_allowed_packet=256M
innodb_buffer_pool_size=$($L.dbBufferPool)
innodb_flush_log_at_trx_commit=2
character-set-server=utf8mb4
log-error=$((Join-Path $LogDir 'mariadb.err.log') -replace '\\','/')
[client]
port=$($L.dbPort)
"@
    Set-Content -Path (Join-Path $DbDir 'my.ini') -Value $ini -Encoding ASCII
}

function Start-MariaDb([string]$MariaDir, [string]$Pass) {
    Write-MyIni
    $p = Start-Process -FilePath (Join-Path $MariaDir 'bin\mariadbd.exe') -ArgumentList @("--defaults-file=$(Join-Path $DbDir 'my.ini')") `
        -WorkingDirectory $DbDir -WindowStyle Hidden -PassThru
    Add-TrackedProc 'mariadbd' $p.Id
    $sw = [Diagnostics.Stopwatch]::StartNew()
    while ($sw.Elapsed.TotalSeconds -lt $L.dbTimeoutSec) {
        if ($p.HasExited) { throw "mariadbd exited (code $($p.ExitCode)) - see $(Join-Path $LogDir 'mariadb.err.log')" }
        if (Test-Port '127.0.0.1' $L.dbPort 500) {
            try { $null = Invoke-MariaDb $MariaDir $Pass -Sql 'SELECT 1;' -TimeoutSec 15; Write-Ok "MariaDB ready on 127.0.0.1:$($L.dbPort) (pid $($p.Id), $([int]$sw.Elapsed.TotalSeconds)s)"; return $p } catch { }
        }
        Start-Sleep -Milliseconds 700
    }
    throw "MariaDB did not answer within $($L.dbTimeoutSec)s"
}

function Stop-MariaDb([string]$MariaDir, [string]$Pass, $proc) {
    if (-not $proc -or $proc.HasExited) { return }
    try {
        $env:MYSQL_PWD = $Pass
        $p = Start-Process -FilePath (Join-Path $MariaDir 'bin\mariadb-admin.exe') -ArgumentList @('--host=127.0.0.1', "--port=$($L.dbPort)", '--user=root', '--skip-ssl', 'shutdown') `
            -NoNewWindow -PassThru -RedirectStandardOutput (Join-Path $LogDir 'mariadb-admin.log') -RedirectStandardError (Join-Path $LogDir 'mariadb-admin.err.log')
        $null = $p.Handle; [void]$p.WaitForExit(30000)
    } catch { Write-Warn "mariadb-admin shutdown: $($_.Exception.Message)" } finally { Remove-Item Env:MYSQL_PWD -ErrorAction SilentlyContinue }
    if (-not $proc.WaitForExit(60000)) { Write-Warn 'MariaDB did not stop in 60 s - killing it'; try { $proc.Kill() } catch { } }
    Write-Ok 'MariaDB stopped'
}

# The import list is database/bots/import.sh's FILES=( ... ) array: one source of truth, so a new
# numbered file joins the local import the day it joins the Linux one. *.before.sql / rollback
# files are not in it and are never run.
function Get-BotImportFiles {
    $sh = Get-Content (Join-Path $RepoRoot 'database\bots\import.sh')
    $in = $false; $files = @()
    foreach ($line in $sh) {
        if ($line -match '^\s*FILES=\(') { $in = $true; continue }
        if ($in -and $line -match '^\s*\)') { break }
        if ($in -and $line -match '^\s*([A-Za-z0-9_.\-]+\.sql)\s*$') { $files += $matches[1] }
    }
    if ($files.Count -lt 10) { throw "could not read the FILES list from database/bots/import.sh (got $($files.Count))" }
    return $files
}

function Initialize-Database([string]$MariaDir, $state) {
    $db = $L.database
    $pass = $state.dbPassword
    if ($state.provisioned -and -not $Reprovision) {
        $has = Invoke-MariaDb $MariaDir $pass -Sql "SELECT COUNT(*) FROM information_schema.tables WHERE table_schema='$db' AND table_name='players';"
        if ($has.Trim() -eq '1') { Write-Ok "database '$db' already provisioned ($($state.provisionedAt))"; return }
        Write-Warn "state says provisioned but '$db'.players is missing - importing again"
    }
    $files = @('..\..\schema.sql') + (Get-BotImportFiles)
    Write-Info "fresh import into '$db': schema.sql + $($files.Count - 1) bot files (a few minutes)"
    $null = Invoke-MariaDb $MariaDir $pass -Sql "DROP DATABASE IF EXISTS ``$db``; CREATE DATABASE ``$db`` CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci;"
    $state.provisioned = $false; Save-State $state
    try {
        foreach ($f in $files) {
            $path = Join-Path $RepoRoot (Join-Path 'database\bots' $f)
            $path = [IO.Path]::GetFullPath($path)
            if (-not (Test-Path $path)) { throw "missing import file $path" }
            $sw = [Diagnostics.Stopwatch]::StartNew()
            $null = Invoke-MariaDb $MariaDir $pass -InFile $path -Db $db -TimeoutSec 1200
            Write-Info ("imported {0,-45} {1,5:N1}s" -f ([IO.Path]::GetFileName($path)), $sw.Elapsed.TotalSeconds)
        }
        $null = Invoke-MariaDb $MariaDir $pass -Db $db -Sql 'ALTER TABLE `accounts` AUTO_INCREMENT = 65001; ALTER TABLE `players` AUTO_INCREMENT = 66100;'
    } catch {
        Write-Bad "import failed: $($_.Exception.Message)"
        try { $null = Invoke-MariaDb $MariaDir $pass -Sql "DROP DATABASE IF EXISTS ``$db``;" } catch { }
        throw 'database import failed - the half-imported database was dropped; fix the cause and run again'
    }
    $state.provisioned = $true
    $state.provisionedAt = (Get-Date -Format s)
    $state.provisionedFrom = (& git -C $RepoRoot rev-parse --short HEAD 2>$null)
    Save-State $state
    Write-Ok "database '$db' provisioned"
}

# ----------------------------------------------------------------------------
#  canary run dir + config
# ----------------------------------------------------------------------------
function Set-LuaKey([string]$text, [string]$key, $value) {
    if ($value -is [bool]) { $v = $(if ($value) { 'true' } else { 'false' }) }
    elseif ($value -is [string]) { $v = '"' + ($value -replace '\\', '\\' -replace '"', '\"') + '"' }
    else { $v = [string]$value }
    $rx = "(?m)^[ \t]*$([regex]::Escape($key))[ \t]*=.*$"
    $line = "$key = $v"
    if ([regex]::IsMatch($text, $rx)) { return [regex]::Replace($text, $rx, [System.Text.RegularExpressions.MatchEvaluator] { param($m) $line }) }
    return $text.TrimEnd() + "`r`n$key = $v`r`n"
}

function Get-LuaValue([string]$text, [string]$key) {
    $m = [regex]::Match($text, "(?m)^[ \t]*$([regex]::Escape($key))[ \t]*=[ \t]*(.+?)[ \t]*(--.*)?$")
    if (-not $m.Success) { return $null }
    return $m.Groups[1].Value.Trim().Trim('"')
}

function New-Junction([string]$link, [string]$target) {
    if (Test-Path $link) {
        $item = Get-Item $link -Force
        if ($item.LinkType -eq 'Junction' -and ($item.Target | Select-Object -First 1) -eq $target) { return }
        if ($item.LinkType -eq 'Junction') { cmd /c rmdir "`"$link`"" | Out-Null } else { throw "$link exists and is not a junction - move it away" }
    }
    New-Item -ItemType Junction -Path $link -Target $target | Out-Null
}

function Initialize-RunDir([string]$canaryExe, $state) {
    New-Item -ItemType Directory -Force -Path $RunDir, $LogDir | Out-Null
    foreach ($d in @('data', 'data-otservbr-global', 'data-canary')) { New-Junction (Join-Path $RunDir $d) (Join-Path $RepoRoot $d) }
    Copy-Item -Force (Join-Path $RepoRoot 'key.pem') (Join-Path $RunDir 'key.pem')
    $dst = Join-Path $RunDir 'canary.exe'
    if (-not (Test-Path $dst) -or (Get-Item $canaryExe).LastWriteTimeUtc -ne (Get-Item $dst).LastWriteTimeUtc -or (Get-Item $canaryExe).Length -ne (Get-Item $dst).Length) {
        Copy-Item -Force $canaryExe $dst
    }

    # config.lua: the repo's (all bot tunables as the project ships them), then the local overrides.
    $text = Get-Content -Raw -Encoding UTF8 (Join-Path $RepoRoot 'config.lua')
    $text = Set-LuaKey $text 'ip' '127.0.0.1'
    $text = Set-LuaKey $text 'bindOnlyGlobalAddress' $true
    $text = Set-LuaKey $text 'loginProtocolPort' ([int]$L.loginPort)
    $text = Set-LuaKey $text 'statusProtocolPort' ([int]$L.loginPort)
    $text = Set-LuaKey $text 'gameProtocolPort' ([int]$L.gamePort)
    $text = Set-LuaKey $text 'mysqlHost' '127.0.0.1'
    $text = Set-LuaKey $text 'mysqlUser' 'root'
    $text = Set-LuaKey $text 'mysqlPass' $state.dbPassword
    $text = Set-LuaKey $text 'mysqlDatabase' $L.database
    $text = Set-LuaKey $text 'mysqlPort' ([int]$L.dbPort)
    $text = Set-LuaKey $text 'mysqlSock' ''
    $text = Set-LuaKey $text 'botPlayersOnline' ([int]$L.botPlayersOnline)
    if ($L.configOverrides) {
        foreach ($p in $L.configOverrides.PSObject.Properties) { $text = Set-LuaKey $text $p.Name $p.Value }
    }
    # The guard: whatever the overrides said, this file may only point at OUR local database.
    $h = Get-LuaValue $text 'mysqlHost'; $d = Get-LuaValue $text 'mysqlDatabase'; $pt = Get-LuaValue $text 'mysqlPort'
    if ($h -notin @('127.0.0.1', 'localhost')) { throw "refusing: generated config.lua has mysqlHost=$h (must be 127.0.0.1)" }
    if ($d -in $DenyDatabases) { throw "refusing: generated config.lua names the shared database '$d'" }
    if ([int]$pt -ne [int]$L.dbPort) { throw "refusing: generated config.lua has mysqlPort=$pt, the local MariaDB is on $($L.dbPort)" }
    [IO.File]::WriteAllText((Join-Path $RunDir 'config.lua'), $text, (New-Object Text.UTF8Encoding($false)))
    return [pscustomobject]@{
        ServerName = $(if (Get-LuaValue $text 'serverName') { Get-LuaValue $text 'serverName' } else { 'Canary' })
        WorldType  = (Get-LuaValue $text 'worldType')
    }
}

function Test-MapPresent {
    $map = Join-Path $RepoRoot 'data-otservbr-global\world\otservbr.otbm'
    return (Test-Path $map)
}

# canary runs inside cmd /c in its OWN hidden console: stdout goes to a log file, and Ctrl+Break can
# be delivered to that console for a graceful shutdown (signals.cpp: SIGBREAK -> save + exit).
function Start-Canary([string]$serverName) {
    $ts = Get-Date -Format 'yyyyMMdd_HHmmss'
    $log = Join-Path $LogDir "canary_$ts.log"
    $cmdArgs = "/c `"`"$(Join-Path $RunDir 'canary.exe')`" > `"$log`" 2>&1`""
    $p = Start-Process -FilePath $env:ComSpec -ArgumentList $cmdArgs -WorkingDirectory $RunDir -WindowStyle Hidden -PassThru
    Add-TrackedProc 'canary_cmd' $p.Id
    $canary = $null
    for ($i = 0; $i -lt 50 -and -not $canary; $i++) {
        Start-Sleep -Milliseconds 200
        $c = Get-CimInstance Win32_Process -Filter "ParentProcessId = $($p.Id) AND Name = 'canary.exe'" -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($c) { $canary = Get-Process -Id $c.ProcessId -ErrorAction SilentlyContinue }
    }
    if (-not $canary) { throw "canary.exe did not start (see $log)" }
    Add-TrackedProc 'canary' $canary.Id
    Write-Info "canary pid $($canary.Id), log $log"
    $online = "$serverName server online!"
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $lastShown = ''
    while ($sw.Elapsed.TotalSeconds -lt $L.canaryTimeoutSec) {
        if ($canary.HasExited) { throw "canary exited during startup (code $($canary.ExitCode)) - last lines of ${log}:`n$((Get-Content $log -Tail 15) -join "`n")" }
        if (Test-Path $log) {
            $hit = Select-String -Path $log -SimpleMatch $online -Quiet
            if ($hit) { Write-Ok "canary online ($([int]$sw.Elapsed.TotalSeconds)s)"; return [pscustomobject]@{ Proc = $canary; Log = $log } }
            $last = Get-Content $log -Tail 1 -ErrorAction SilentlyContinue
            if ($last -and $last -ne $lastShown -and $last -match 'Loading|Loaded|Initializ|Downloading') { Write-Info ($last.Trim()); $lastShown = $last }
        }
        Start-Sleep -Seconds 2
    }
    throw "canary did not report '$online' within $($L.canaryTimeoutSec)s (log: $log)"
}

function Send-CtrlBreak([int]$procId) {
    $helper = @'
param([int]$TargetPid)
Add-Type -Namespace CanaryLocal -Name Native -MemberDefinition '
[DllImport("kernel32.dll", SetLastError=true)] public static extern bool FreeConsole();
[DllImport("kernel32.dll", SetLastError=true)] public static extern bool AttachConsole(uint dwProcessId);
[DllImport("kernel32.dll", SetLastError=true)] public static extern bool SetConsoleCtrlHandler(IntPtr h, bool add);
[DllImport("kernel32.dll", SetLastError=true)] public static extern bool GenerateConsoleCtrlEvent(uint ev, uint group);
'
[void][CanaryLocal.Native]::FreeConsole()
if (-not [CanaryLocal.Native]::AttachConsole([uint32]$TargetPid)) { exit 2 }
[void][CanaryLocal.Native]::SetConsoleCtrlHandler([IntPtr]::Zero, $true)
if (-not [CanaryLocal.Native]::GenerateConsoleCtrlEvent(1, 0)) { exit 3 }
Start-Sleep -Milliseconds 500
exit 0
'@
    $f = Join-Path $Root 'send-ctrlbreak.ps1'
    Set-Content -Path $f -Value $helper -Encoding ASCII
    $p = Start-Process powershell.exe -ArgumentList @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$f`"", '-TargetPid', $procId) -WindowStyle Hidden -PassThru -Wait
    return $p.ExitCode
}

function Stop-Canary($proc) {
    if (-not $proc -or $proc.HasExited) { Write-Ok 'canary was not running'; return }
    Write-Info 'sending Ctrl+Break (graceful shutdown: bots and players are saved)'
    $rc = Send-CtrlBreak $proc.Id
    # -1073741510 = 0xC000013A: the helper itself was ended by the Ctrl+Break it broadcast to the console
    # it attached to (SetConsoleCtrlHandler(NULL) only shields Ctrl+C). The event was sent: not an error.
    if ($rc -ne 0 -and $rc -ne -1073741510) { Write-Warn "Ctrl+Break helper exit $rc" }
    if ($proc.WaitForExit($L.shutdownGraceSec * 1000)) { Write-Ok 'canary exited cleanly' }
    else { Write-Warn "canary still running $($L.shutdownGraceSec)s after Ctrl+Break - killing it"; try { $proc.Kill() } catch { } }
}

# ----------------------------------------------------------------------------
#  Login service
# ----------------------------------------------------------------------------
function Start-LoginService([string]$MariaDir, $state, $run) {
    $pvp = 0
    switch ($run.WorldType) { 'no-pvp' { $pvp = 1 } 'pvp-enforced' { $pvp = 2 } default { $pvp = 0 } }
    $log = Join-Path $LogDir 'login_service.log'
    $env:CANARY_LOCAL_DB_PASS = $state.dbPassword
    try {
        $argList = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$(Join-Path $LauncherDir 'login_service.ps1')`"",
            '-Port', $L.httpPort, '-MariaDbClient', "`"$(Join-Path $MariaDir 'bin\mariadb.exe')`"", '-DbPort', $L.dbPort,
            '-Database', $L.database, '-GamePort', $L.gamePort, '-WorldName', "`"$($run.ServerName)`"", '-PvpType', $pvp, '-LogFile', "`"$log`"")
        $p = Start-Process powershell.exe -ArgumentList $argList -WindowStyle Hidden -PassThru
    } finally { Remove-Item Env:CANARY_LOCAL_DB_PASS -ErrorAction SilentlyContinue }
    Add-TrackedProc 'login' $p.Id
    Write-Info "login service pid $($p.Id) starting (checked before the client starts)"
    return $p
}

# The login service needs nothing but the DB, so it starts before canary and is only waited for here
# (a cold PowerShell start has been seen to take over a minute on a busy machine).
function Wait-LoginService($p) {
    $url = "http://127.0.0.1:$($L.httpPort)/login.php"
    $log = Join-Path $LogDir 'login_service.log'
    $sw = [Diagnostics.Stopwatch]::StartNew()
    while ($sw.Elapsed.TotalSeconds -lt $L.loginTimeoutSec) {
        if ($p.HasExited) { throw "login service exited (code $($p.ExitCode)) - see $log" }
        try {
            $r = Invoke-WebRequest -Uri $url -Method Post -Body '{"type":"cacheinfo"}' -ContentType 'application/json' -UseBasicParsing -TimeoutSec 3
            if ($r.StatusCode -eq 200) { Write-Ok "login endpoint $url answers (pid $($p.Id))"; return }
        } catch { }
        Start-Sleep -Milliseconds 500
    }
    throw "login service did not answer on $url within $($L.loginTimeoutSec) s (see $log)"
}

# ----------------------------------------------------------------------------
#  Client
# ----------------------------------------------------------------------------
function Get-ClientDir { return (Resolve-RepoPath $Cfg.client.dir) }

# The installed client is never written to. An overlay folder holds a copy of its init.lua with the
# server list replaced, plus junctions to its data / modules / mods; OTClient takes the CURRENT
# directory as its work dir when it holds an init.lua (ResourceManager::discoverWorkDir), and the
# exe is started from the install with the overlay as its working directory. Settings (hotkeys,
# window, saved logins) stay in the client's usual user folder.
function Initialize-ClientOverlay([string]$loginUrl, [int]$loginPort) {
    $src = Get-ClientDir
    New-Item -ItemType Directory -Force -Path $ClientOverlay | Out-Null
    foreach ($d in @('data', 'modules', 'mods')) {
        $t = Join-Path $src $d
        if (Test-Path $t) { New-Junction (Join-Path $ClientOverlay $d) $t }
    }
    Get-ChildItem -Path $src -File | Where-Object { $_.Extension -in @('.lua', '.ini', '.pem', '.otml', '.json') -and $_.Name -ne 'init.lua' } |
        ForEach-Object { Copy-Item -Force $_.FullName (Join-Path $ClientOverlay $_.Name) }
    $init = Get-Content -Raw -Encoding UTF8 (Join-Path $src 'init.lua')
    $inject = @"
-- ===== Start-CanaryLocal.ps1 (#482): generated, do not edit (rewritten every launch) =====
Servers_init = {
    ["$loginUrl"] = { port = $loginPort, protocol = $([int]$Cfg.client.protocol), httpLogin = true, useAuthenticator = false }
}
Services = Services or {}
Services.status = "$loginUrl"
-- ===== end of launcher block =====

"@
    $anchor = 'g_app.setName('
    $i = $init.IndexOf($anchor)
    if ($i -lt 0) { throw "client init.lua has no '$anchor' line - cannot inject the server list" }
    $init = $init.Substring(0, $i) + $inject + $init.Substring($i)
    [IO.File]::WriteAllText((Join-Path $ClientOverlay 'init.lua'), $init, (New-Object Text.UTF8Encoding($false)))
}

function Start-Client {
    $dir = Get-ClientDir
    $exe = Join-Path $dir $Cfg.client.exe
    $ws = $(if ($HiddenClient) { 'Hidden' } else { 'Normal' })
    $p = Start-Process -FilePath $exe -WorkingDirectory $ClientOverlay -WindowStyle $ws -PassThru
    Add-TrackedProc 'client' $p.Id
    return $p
}

function Wait-ClientSession($clientProc) {
    $name = [IO.Path]::GetFileNameWithoutExtension($Cfg.client.exe)
    do {
        $clientProc.WaitForExit()
        Write-Host "`nClient closed. Waiting $($L.clientGraceSec) s in case you start it again..." -ForegroundColor Cyan
        $again = $null
        $sw = [Diagnostics.Stopwatch]::StartNew()
        while ($sw.Elapsed.TotalSeconds -lt $L.clientGraceSec) {
            Start-Sleep -Milliseconds 500
            $again = Get-Process -Name $name -ErrorAction SilentlyContinue | Where-Object { $_.StartTime -gt (Get-Date).AddSeconds(-($L.clientGraceSec + 2)) } |
                     Sort-Object StartTime -Descending | Select-Object -First 1
            if ($again) { break }
        }
        if ($again) { $clientProc = $again; Write-Ok "client is back (pid $($clientProc.Id)) - server stays up" }
    } while ($again)
}

# ----------------------------------------------------------------------------
#  Leftovers from a crashed / closed launcher
# ----------------------------------------------------------------------------
function Stop-Leftovers([switch]$Report) {
    if (-not (Test-Path $PidFile)) { return $false }
    $old = Get-Content -Raw $PidFile | ConvertFrom-Json
    $found = $false
    $state = Get-State
    foreach ($name in @('client', 'canary', 'canary_cmd', 'login', 'mariadbd')) {
        $prop = $old.PSObject.Properties[$name]
        if (-not $prop) { continue }
        $procId = [int]$prop.Value
        $proc = Get-Process -Id $procId -ErrorAction SilentlyContinue
        if (-not $proc) { continue }
        if ($name -ne 'client' -and -not (Test-OurProcess $procId)) { continue }
        if ($name -eq 'client' -and $proc.ProcessName -notlike 'otclient*') { continue }
        $found = $true
        if ($Report) { Write-Warn "left over from an earlier run: $name (pid $procId)"; continue }
        switch ($name) {
            'canary'   { Stop-Canary $proc }
            'mariadbd' { if ($state) { Stop-MariaDb (Get-MariaDbDir) $state.dbPassword $proc } else { $proc.Kill() } }
            'client'   { Write-Info "leaving the client (pid $procId) alone" }
            default    { try { $proc.Kill(); Write-Ok "$name stopped (pid $procId)" } catch { } }
        }
    }
    if (-not $Report) { Remove-Item -Force $PidFile -ErrorAction SilentlyContinue }
    return $found
}

# ----------------------------------------------------------------------------
#  Main
# ----------------------------------------------------------------------------
$transcript = $false
New-Item -ItemType Directory -Force -Path $LogDir | Out-Null
if (-not $Check) {
    try { Start-Transcript -Path (Join-Path $LogDir ("launcher_{0:yyyyMMdd_HHmmss}.log" -f (Get-Date))) -Force | Out-Null; $transcript = $true } catch { }
    Get-ChildItem $LogDir -Filter 'launcher_*.log' -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -Skip 20 | Remove-Item -Force -ErrorAction SilentlyContinue
    Get-ChildItem $LogDir -Filter 'canary_*.log' -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending | Select-Object -Skip 10 | Remove-Item -Force -ErrorAction SilentlyContinue
}

$script:exitCode = 0
$script:useLocal = $false
$script:mariaDir = $null; $script:state = $null; $script:dbProc = $null; $script:loginProc = $null; $script:canaryRun = $null

function Invoke-Launcher {
    if ($Stop) {
        Write-Step 'Stopping a stack left by an earlier run'
        if (-not (Stop-Leftovers)) { Write-Ok 'nothing of ours is running' }
        return
    }

    # --- decide ---------------------------------------------------------------
    Write-Step "Where to play (mode: $Mode)"
    $remoteUp = $false
    if ($Mode -ne 'Local') {
        $remoteUp = $true
        foreach ($port in $Cfg.remote.probePorts) {
            $ok = Test-Port $Cfg.remote.probeHost ([int]$port) ([int]$Cfg.remote.probeTimeoutMs)
            if ($ok) { Write-Ok "$($Cfg.remote.probeHost):$port answers" } else { Write-Info "$($Cfg.remote.probeHost):$port does not answer"; $remoteUp = $false }
        }
    }
    $script:useLocal = $(if ($Mode -eq 'Local') { $true } elseif ($Mode -eq 'Remote') { $false } else { -not $remoteUp })
    if ($Mode -eq 'Remote' -and -not $remoteUp) { Write-Warn 'remote server not reachable, starting the client anyway (-Mode Remote)' }
    Write-Ok $(if ($script:useLocal) { 'LOCAL: starting a private server on this PC' } else { "REMOTE: $($Cfg.remote.loginUrl)" })

    # --- preflight ------------------------------------------------------------
    Write-Step 'Checking what is needed'
    $problems = @()
    $clientDir = Get-ClientDir
    if (-not $NoClient) {
        if (Test-Path (Join-Path $clientDir $Cfg.client.exe)) { Write-Ok "client $clientDir" }
        else { $problems += "game client not found: $(Join-Path $clientDir $Cfg.client.exe) (set client.dir in launcher.local.json)" }
    }
    $canaryExe = $null
    if ($script:useLocal) {
        $canaryExe = Find-CanaryExe
        if ($canaryExe) { Write-Ok "canary.exe $canaryExe" } else { $problems += "canary.exe not found - put it in $(Join-Path $Root 'bin') or set local.canaryExe (see README: Building canary.exe)" }
        $md = Get-MariaDbDir
        if (Test-Path (Join-Path $md 'bin\mariadbd.exe')) { Write-Ok "MariaDB $md" } else { Write-Info "MariaDB $($L.mariadb.version) will be downloaded once (pinned sha256) into $(Join-Path $Root 'mariadb')" }
        if (Test-MapPresent) { Write-Ok 'map data-otservbr-global\world\otservbr.otbm' } else { Write-Warn 'map otservbr.otbm missing - canary downloads it on first start (~180 MB, config mapDownloadUrl)' }
        if ($L.database -in $DenyDatabases) { $problems += "local.database '$($L.database)' is a shared database name - pick another (default canary_local)" }
        $leftover = Stop-Leftovers -Report
        foreach ($port in @($L.dbPort, $L.loginPort, $L.gamePort, $L.httpPort)) {
            $owner = Get-PortOwner ([int]$port)
            if ($owner) {
                if ($leftover) { Write-Warn "port $port in use by $owner (an earlier run of this launcher - it will be stopped first)" }
                else { $problems += "port $port is in use by $owner - change the port in launcher.local.json" }
            } else { Write-Ok "port $port free" }
        }
        $st = Get-State
        if ($st -and $st.provisioned) { Write-Ok "database '$($L.database)' provisioned $($st.provisionedAt)" } else { Write-Info "first run: database '$($L.database)' will be imported (schema.sql + database/bots)" }
    }
    if ($problems.Count -gt 0) {
        foreach ($p in $problems) { Write-Bad $p }
        $script:exitCode = 1
        return
    }
    if ($Check) {
        Write-Step 'Check only: nothing was started'
        if ($script:useLocal) {
            Write-Info "would start: MariaDB 127.0.0.1:$($L.dbPort) -> login http://127.0.0.1:$($L.httpPort)/login.php -> canary 127.0.0.1:$($L.loginPort)/$($L.gamePort) ($($L.botPlayersOnline) bots) -> client"
        } else {
            Write-Info "would start: client -> $($Cfg.remote.loginUrl)"
        }
        return
    }

    # --- remote: client only -----------------------------------------------------
    if (-not $script:useLocal) {
        if ($NoClient) { Write-Ok 'remote mode with -NoClient: nothing to start'; return }
        Write-Step 'Starting the client'
        Initialize-ClientOverlay $Cfg.remote.loginUrl ([int]$Cfg.remote.loginPort)
        $c = Start-Client
        Write-Ok "client started (pid $($c.Id)) against $($Cfg.remote.loginUrl)"
        return
    }

    # --- local stack ---------------------------------------------------------------
    if (Stop-Leftovers -Report) {
        Write-Step 'Stopping what an earlier run left behind'
        $null = Stop-Leftovers
    }
    Write-Step 'Database'
    $script:state = Get-State
    if (-not $script:state) { $script:state = [pscustomobject]@{ dbPassword = (New-RandomPassword); provisioned = $false; provisionedAt = ''; provisionedFrom = '' }; Save-State $script:state }
    if ($Reprovision -and $script:state.provisioned) {
        $ans = Read-Host "Drop and re-import '$($L.database)'? All local characters and progress are lost. Type YES"
        if ($ans -ne 'YES') { $Reprovision = $false; Write-Info 'keeping the database' }
    }
    $script:mariaDir = Install-MariaDb
    Initialize-DataDir $script:mariaDir $script:state.dbPassword
    $script:dbProc = Start-MariaDb $script:mariaDir $script:state.dbPassword
    Initialize-Database $script:mariaDir $script:state

    Write-Step 'Server files'
    $run = Initialize-RunDir $canaryExe $script:state
    Write-Ok "run dir $RunDir (config.lua -> 127.0.0.1:$($L.dbPort)/$($L.database))"

    Write-Step 'Login endpoint'
    $script:loginProc = Start-LoginService $script:mariaDir $script:state $run

    Write-Step "Starting canary (map + $($L.botPlayersOnline) bots: a few minutes)"
    $script:canaryRun = Start-Canary $run.ServerName
    Wait-LoginService $script:loginProc

    if ($NoClient) {
        Write-Step 'Server is up (no client)'
        Write-Info "login: http://127.0.0.1:$($L.httpPort)/login.php   game: 127.0.0.1:$($L.gamePort)   account @god / god12345"
        if ($RunSeconds -gt 0) {
            Write-Info "stopping in $RunSeconds s (-RunSeconds)"
            $sw = [Diagnostics.Stopwatch]::StartNew()
            while ($sw.Elapsed.TotalSeconds -lt $RunSeconds) {
                if ($script:canaryRun.Proc.HasExited) { throw "canary exited on its own (code $($script:canaryRun.Proc.ExitCode))" }
                Start-Sleep -Seconds 5
            }
        } else {
            Read-Host 'Press Enter to stop the server'
        }
    } else {
        Write-Step 'Starting the client'
        Initialize-ClientOverlay "http://127.0.0.1:$($L.httpPort)/login.php" ([int]$L.httpPort)
        $client = Start-Client
        Write-Ok "client started (pid $($client.Id))"
        Write-Host "`n  Log in with your local account (fresh database: @god / god12345)." -ForegroundColor Cyan
        Write-Host '  Close the game when you are done: this window then stops the server for you.' -ForegroundColor Cyan
        Write-Host '  (Do not close THIS window first - the server would keep running until the next launch.)' -ForegroundColor DarkGray
        Wait-ClientSession $client
    }
}

try {
    Invoke-Launcher
} catch {
    $script:exitCode = 2
    Write-Bad $_.Exception.Message
} finally {
    if ($script:useLocal -and -not $Check -and -not $Stop -and $script:Procs.Count -gt 0) {
        Write-Step 'Shutting down'
        # By tracked pid, so a step that failed half-way (process started, function threw) is stopped too.
        $cp = $(if ($script:Procs.Contains('canary')) { Get-Process -Id $script:Procs['canary'] -ErrorAction SilentlyContinue } else { $null })
        if ($cp) { Stop-Canary $cp }
        foreach ($n in @('canary_cmd', 'login')) {
            if (-not $script:Procs.Contains($n)) { continue }
            $pp = Get-Process -Id $script:Procs[$n] -ErrorAction SilentlyContinue
            if ($pp -and (Test-OurProcess $pp.Id)) { try { $pp.Kill(); Write-Ok "$n stopped" } catch { } }
        }
        $dp = $(if ($script:Procs.Contains('mariadbd')) { Get-Process -Id $script:Procs['mariadbd'] -ErrorAction SilentlyContinue } else { $null })
        if ($dp) { Stop-MariaDb $script:mariaDir $script:state.dbPassword $dp }
        Remove-Item -Force $PidFile -ErrorAction SilentlyContinue
        Write-Host "`nAll stopped." -ForegroundColor Green
    }
    if ($transcript) { try { Stop-Transcript | Out-Null } catch { } }
    if (-not $NoPause -and $script:exitCode -ne 0) { Read-Host 'Something went wrong (see above). Press Enter to close' | Out-Null }
}
exit $script:exitCode
