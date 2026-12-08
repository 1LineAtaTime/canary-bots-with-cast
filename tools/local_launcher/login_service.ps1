<#
    login_service.ps1 -- the LOCAL stand-in for deployment/web/login.php (#482).

    Protocol 13+ clients (OTClient Redemption with httpLogin) authenticate over HTTP, not on the
    game server's login port, so a local server needs a login endpoint too. This is the smallest
    one that works: a loopback-only HTTP listener that answers the client's JSON POSTs from the
    LOCAL MariaDB through the bundled mariadb.exe client. Same answers as login.php for:
        type=login            account (email or account name) + SHA1 password -> character list,
                              session key "<descriptor>\n<password>" (what canary's
                              gameWorldAuthentication expects with authType = "password")
        type=login, @cast     viewer list: every bot / broadcaster (cast_broadcasters,
                              bot_active_players), session key "@cast\n<password>"
        anything else         {}   (status, boosted creature, event schedule: optional)
    No PHP, no web server, no admin rights: a TcpListener on 127.0.0.1 (HttpListener would need a
    URL ACL). Started hidden by Start-CanaryLocal.ps1; stopped by it. Never point it at a remote DB:
    it refuses any -DbHost that is not loopback.

    The DB password comes from the environment (CANARY_LOCAL_DB_PASS), never the command line.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][int]$Port,
    [Parameter(Mandatory = $true)][string]$MariaDbClient,
    [string]$DbHost = '127.0.0.1',
    [Parameter(Mandatory = $true)][int]$DbPort,
    [string]$DbUser = 'root',
    [Parameter(Mandatory = $true)][string]$Database,
    [Parameter(Mandatory = $true)][int]$GamePort,
    [string]$WorldName = 'Canary',
    [int]$PvpType = 0,
    [string]$LogFile = ''
)

$ErrorActionPreference = 'Stop'
if ($DbHost -notin @('127.0.0.1', 'localhost', '::1')) { throw "login_service: refusing non-loopback DB host '$DbHost'" }
if (-not (Test-Path $MariaDbClient)) { throw "login_service: mariadb client not found: $MariaDbClient" }
$DbPass = $env:CANARY_LOCAL_DB_PASS

function Write-Log([string]$m) {
    $line = '{0} {1}' -f (Get-Date -Format 'HH:mm:ss'), $m
    if ($LogFile) { Add-Content -Path $LogFile -Value $line -Encoding UTF8 } else { Write-Host $line }
}

$VOC = @{ 0 = 'None'; 1 = 'Sorcerer'; 2 = 'Druid'; 3 = 'Paladin'; 4 = 'Knight'; 5 = 'Master Sorcerer'; 6 = 'Elder Druid';
          7 = 'Royal Paladin'; 8 = 'Elite Knight'; 9 = 'Monk'; 10 = 'Exalted Monk' }

# One query -> array of string[] rows (tab separated, -N -B). The password travels in MYSQL_PWD.
function Invoke-Query([string]$sql) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $MariaDbClient
    $psi.Arguments = "--host=$DbHost --port=$DbPort --user=$DbUser --skip-ssl --default-character-set=utf8mb4 -N -B $Database"
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.RedirectStandardInput = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.StandardOutputEncoding = [System.Text.Encoding]::UTF8
    $psi.EnvironmentVariables['MYSQL_PWD'] = $DbPass
    $p = [System.Diagnostics.Process]::Start($psi)
    $p.StandardInput.Write($sql)
    $p.StandardInput.Close()
    $out = $p.StandardOutput.ReadToEnd()
    $err = $p.StandardError.ReadToEnd()
    $p.WaitForExit()
    if ($p.ExitCode -ne 0) { throw "query failed: $err" }
    $rows = @()
    foreach ($l in ($out -split "`r?`n")) { if ($l -ne '') { $rows += , ($l -split "`t") } }
    return , $rows
}

function Esc([string]$s) { return $s.Replace('\', '\\').Replace("'", "\'") }

function Get-Sha1Hex([string]$s) {
    $sha = [System.Security.Cryptography.SHA1]::Create()
    $b = $sha.ComputeHash([System.Text.Encoding]::UTF8.GetBytes($s))
    return -join ($b | ForEach-Object { $_.ToString('x2') })
}

function New-World {
    return [ordered]@{
        id = 0; name = $WorldName
        externaladdress = '127.0.0.1'; externalport = $GamePort
        externaladdressprotected = '127.0.0.1'; externalportprotected = $GamePort
        externaladdressunprotected = '127.0.0.1'; externalportunprotected = $GamePort
        previewstate = 0; location = 'BRA'; anticheatprotection = $false; pvptype = $PvpType
        istournamentworld = $false; restrictedstore = $false; currenttournamentphase = 2
    }
}

function New-Session([string]$key) {
    return [ordered]@{
        sessionkey = $key; lastlogintime = 0; ispremium = $true
        premiumuntil = [int64]([DateTimeOffset]::UtcNow.ToUnixTimeSeconds() + 30 * 86400); status = 'active'
        returnernotification = $false; showrewardnews = $false; isreturner = $false; fpstracking = $false
        optiontracking = $false; tournamentticketpurchasestate = 0; emailcoderequest = $false
    }
}

function ConvertTo-Characters($rows) {
    $list = New-Object System.Collections.ArrayList
    $first = $true
    foreach ($r in $rows) {
        [void]$list.Add([ordered]@{
            worldid = 0; name = $r[0]; ismale = ($r[2] -eq '1'); tutorial = $false; level = [int]$r[1]
            vocation = $(if ($VOC.ContainsKey([int]$r[3])) { $VOC[[int]$r[3]] } else { 'Unknown' })
            outfitid = [int]$r[4]; headcolor = [int]$r[5]; torsocolor = [int]$r[6]; legscolor = [int]$r[7]
            detailcolor = [int]$r[8]; addonsflags = [int]$r[9]; ishidden = $false; istournamentparticipant = $false
            ismaincharacter = $first; dailyrewardstate = 0; remainingdailytournamentplaytime = 0
        })
        $first = $false
    }
    return , $list
}

function Get-LoginAnswer($req) {
    if ($req.type -ne 'login') { return @{} }
    $email = ''; if ($req.email) { $email = ([string]$req.email).Trim() }
    $accName = ''; if ($req.accountname) { $accName = ([string]$req.accountname).Trim() }
    $password = ''; if ($null -ne $req.password) { $password = [string]$req.password }
    $descriptor = $(if ($email -ne '') { $email } else { $accName })
    $cols = 'name, level, sex, vocation, looktype, lookhead, lookbody, looklegs, lookfeet, lookaddons'

    if ($descriptor -eq '@cast' -or $descriptor -eq '@livestream') {
        $rows = Invoke-Query ("SELECT $cols FROM players WHERE deletion = 0 AND (id IN (SELECT player_id FROM cast_broadcasters) " +
                              "OR id IN (SELECT player_id FROM bot_active_players)) ORDER BY name")
        Write-Log "login $descriptor -> $($rows.Count) casts"
        return [ordered]@{ session = (New-Session "$descriptor`n$password")
                           playdata = [ordered]@{ worlds = @(New-World); characters = (ConvertTo-Characters $rows) } }
    }
    if ($descriptor -eq '') { return [ordered]@{ errorCode = 3; errorMessage = 'Email or password is not correct.' } }
    $where = $(if ($email -ne '') { "email = '$(Esc $email)'" } else { "name = '$(Esc $accName)'" })
    $acc = Invoke-Query "SELECT id, password FROM accounts WHERE $where LIMIT 1"
    if ($acc.Count -eq 0 -or $acc[0][1] -ne (Get-Sha1Hex $password)) {
        Write-Log "login '$descriptor' refused"
        return [ordered]@{ errorCode = 3; errorMessage = 'Email or password is not correct.' }
    }
    $rows = Invoke-Query "SELECT $cols FROM players WHERE account_id = $([int]$acc[0][0]) AND deletion = 0 ORDER BY experience DESC"
    Write-Log "login '$descriptor' ok, $($rows.Count) character(s)"
    return [ordered]@{ session = (New-Session "$descriptor`n$password")
                       playdata = [ordered]@{ worlds = @(New-World); characters = (ConvertTo-Characters $rows) } }
}

function Send-Response($stream, [int]$code, [string]$body) {
    $bodyBytes = [System.Text.Encoding]::UTF8.GetBytes($body)
    $reason = $(if ($code -eq 200) { 'OK' } else { 'Bad Request' })
    $head = "HTTP/1.1 $code $reason`r`nContent-Type: application/json`r`nContent-Length: $($bodyBytes.Length)`r`nConnection: close`r`n`r`n"
    $headBytes = [System.Text.Encoding]::ASCII.GetBytes($head)
    $stream.Write($headBytes, 0, $headBytes.Length)
    $stream.Write($bodyBytes, 0, $bodyBytes.Length)
    $stream.Flush()
}

# Reads one HTTP request (headers + Content-Length body). Returns @{ method; path; body } or $null.
function Read-Request($stream) {
    $buf = New-Object byte[] 65536
    $ms = New-Object System.IO.MemoryStream
    $headerEnd = -1
    $sw = [Diagnostics.Stopwatch]::StartNew()
    while ($headerEnd -lt 0 -and $sw.ElapsedMilliseconds -lt 5000) {
        $n = $stream.Read($buf, 0, $buf.Length)
        if ($n -le 0) { break }
        $ms.Write($buf, 0, $n)
        $text = [System.Text.Encoding]::ASCII.GetString($ms.ToArray())
        $headerEnd = $text.IndexOf("`r`n`r`n")
    }
    if ($headerEnd -lt 0) { return $null }
    $all = $ms.ToArray()
    $headerText = [System.Text.Encoding]::ASCII.GetString($all, 0, $headerEnd)
    $lines = $headerText -split "`r`n"
    $parts = $lines[0] -split ' '
    $len = 0
    foreach ($h in $lines[1..($lines.Count - 1)]) {
        if ($h -match '^(?i)content-length:\s*(\d+)') { $len = [int]$matches[1] }
    }
    $bodyStart = $headerEnd + 4
    while (($all.Length - $bodyStart) -lt $len -and $sw.ElapsedMilliseconds -lt 5000) {
        $n = $stream.Read($buf, 0, $buf.Length)
        if ($n -le 0) { break }
        $ms.Write($buf, 0, $n)
        $all = $ms.ToArray()
    }
    $body = ''
    if ($len -gt 0) { $body = [System.Text.Encoding]::UTF8.GetString($all, $bodyStart, [Math]::Min($len, $all.Length - $bodyStart)) }
    return @{ method = $parts[0]; path = $(if ($parts.Count -gt 1) { $parts[1] } else { '/' }); body = $body }
}

$listener = New-Object System.Net.Sockets.TcpListener([System.Net.IPAddress]::Loopback, $Port)
$listener.Start()
Write-Log "local login on http://127.0.0.1:$Port/login.php (db $DbHost`:$DbPort/$Database, game port $GamePort)"
try {
    while ($true) {
        $client = $listener.AcceptTcpClient()
        try {
            $client.ReceiveTimeout = 5000
            $stream = $client.GetStream()
            $req = Read-Request $stream
            if ($null -eq $req) { continue }
            $answer = @{}
            if ($req.method -eq 'POST' -and $req.body) {
                try { $json = $req.body | ConvertFrom-Json } catch { $json = $null }
                if ($json) { $answer = Get-LoginAnswer $json }
            }
            Send-Response $stream 200 (ConvertTo-Json $answer -Depth 8 -Compress)
        } catch {
            Write-Log "request failed: $($_.Exception.Message)"
            try { Send-Response $stream 200 '{"errorCode":3,"errorMessage":"Login service error, see the launcher log."}' } catch { }
        } finally {
            $client.Close()
        }
    }
} finally {
    $listener.Stop()
}
