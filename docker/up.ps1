param(
	[switch]$NoBuild,
	[switch]$SkipCleanup,
	[switch]$Lan,
	[string]$CleanupUntil = "168h"
)

$ErrorActionPreference = "Stop"
if (Get-Variable -Name PSNativeCommandUseErrorActionPreference -ErrorAction SilentlyContinue) {
	$PSNativeCommandUseErrorActionPreference = $false
}

Set-Location -LiteralPath $PSScriptRoot

function Test-CommandExists {
	param([string]$Name)

	return $null -ne (Get-Command $Name -ErrorAction SilentlyContinue)
}

function Stop-WithMessage {
	param([string]$Message)

	Write-Error $Message
	exit 1
}

function Invoke-DockerProbe {
	param([string[]]$Arguments)

	$previousErrorActionPreference = $ErrorActionPreference
	$ErrorActionPreference = "Continue"
	try {
		& docker @Arguments > $null 2> $null
		$exitCode = $LASTEXITCODE
	} finally {
		$ErrorActionPreference = $previousErrorActionPreference
	}

	return $exitCode
}

function Get-EnvValue {
	param(
		[string]$Path,
		[string]$Name,
		[string]$DefaultValue
	)

	$line = Get-Content -LiteralPath $Path | Where-Object { $_ -match "^$([regex]::Escape($Name))=" } | Select-Object -First 1
	if (-not $line) {
		return $DefaultValue
	}

	return $line.Substring($line.IndexOf("=") + 1)
}

function Set-EnvValue {
	param(
		[string]$Path,
		[string]$Name,
		[string]$Value
	)

	$lines = @(Get-Content -LiteralPath $Path)
	$found = $false
	for ($i = 0; $i -lt $lines.Count; $i++) {
		if ($lines[$i] -match "^$([regex]::Escape($Name))=") {
			$lines[$i] = "$Name=$Value"
			$found = $true
			break
		}
	}

	if (-not $found) {
		$lines += "$Name=$Value"
	}

	[System.IO.File]::WriteAllText((Resolve-Path -LiteralPath $Path), (($lines -join "`n") + "`n"), [System.Text.UTF8Encoding]::new($false))
}

function Resolve-QuickstartPath {
	param([string]$Path)

	if ([System.IO.Path]::IsPathRooted($Path)) {
		return [System.IO.Path]::GetFullPath($Path)
	}
	return [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot $Path))
}

function Invoke-OpenSsl {
	param([string[]]$Arguments)

	& openssl @Arguments *> $null
	if ($LASTEXITCODE -ne 0) {
		Stop-WithMessage "OpenSSL could not provision the Canary RSA key."
	}
}

function Initialize-RsaKey {
	if (-not (Test-CommandExists "openssl")) {
		Stop-WithMessage "OpenSSL was not found. Install it to create the deployment-specific Canary RSA key."
	}
	$privateKey = Resolve-QuickstartPath (Get-EnvValue -Path ".env" -Name "CANARY_RSA_KEY_PATH" -DefaultValue "./secrets/canary-rsa-key.pem")
	$publicKey = Resolve-QuickstartPath (Get-EnvValue -Path ".env" -Name "CANARY_RSA_PUBLIC_KEY_PATH" -DefaultValue "./secrets/canary-rsa-public.pem")
	if ($privateKey -eq $publicKey) {
		Stop-WithMessage "The Canary RSA private and public key paths must differ."
	}
	if ((Test-Path -LiteralPath $privateKey) -and -not (Test-Path -LiteralPath $privateKey -PathType Leaf)) {
		Stop-WithMessage "CANARY_RSA_KEY_PATH must name a regular file."
	}
	if ((Test-Path -LiteralPath $publicKey) -and -not (Test-Path -LiteralPath $publicKey -PathType Leaf)) {
		Stop-WithMessage "CANARY_RSA_PUBLIC_KEY_PATH must name a regular file."
	}
	New-Item -ItemType Directory -Force -Path ([System.IO.Path]::GetDirectoryName($privateKey)), ([System.IO.Path]::GetDirectoryName($publicKey)) | Out-Null
	$privateTemporary = $privateKey + "." + [guid]::NewGuid().ToString("N") + ".tmp"
	$publicTemporary = $publicKey + "." + [guid]::NewGuid().ToString("N") + ".tmp"
	try {
		if (-not (Test-Path -LiteralPath $privateKey -PathType Leaf)) {
			Invoke-OpenSsl -Arguments @("genpkey", "-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:1024", "-out", $privateTemporary)
			Move-Item -LiteralPath $privateTemporary -Destination $privateKey
			Write-Host "Created a deployment-specific Canary RSA key."
		}
		Invoke-OpenSsl -Arguments @("pkey", "-in", $privateKey, "-check", "-noout")
		Invoke-OpenSsl -Arguments @("pkey", "-in", $privateKey, "-pubout", "-out", $publicTemporary)
		Move-Item -LiteralPath $publicTemporary -Destination $publicKey -Force
	} finally {
		Remove-Item -LiteralPath $privateTemporary, $publicTemporary -Force -ErrorAction SilentlyContinue
	}
}

function Get-PrimaryLanIPv4 {
	$defaultRoute = Get-NetRoute -DestinationPrefix "0.0.0.0/0" -ErrorAction SilentlyContinue |
		Where-Object { $_.NextHop -and $_.NextHop -ne "0.0.0.0" } |
		Sort-Object RouteMetric, InterfaceMetric |
		Select-Object -First 1

	if ($defaultRoute) {
		$ip = Get-NetIPAddress -AddressFamily IPv4 -InterfaceIndex $defaultRoute.InterfaceIndex -ErrorAction SilentlyContinue |
			Where-Object { $_.IPAddress -notlike "127.*" -and $_.IPAddress -notlike "169.254.*" } |
			Select-Object -First 1
		if ($ip) {
			return $ip.IPAddress
		}
	}

	$ip = Get-NetIPAddress -AddressFamily IPv4 -ErrorAction SilentlyContinue |
		Where-Object { $_.IPAddress -notlike "127.*" -and $_.IPAddress -notlike "169.254.*" -and $_.InterfaceAlias -notlike "vEthernet*" } |
		Sort-Object InterfaceMetric |
		Select-Object -First 1
	if ($ip) {
		return $ip.IPAddress
	}

	return $null
}

if (-not (Test-CommandExists "docker")) {
	Stop-WithMessage "Docker was not found. Install Docker Desktop, start it, then run this script again: https://docs.docker.com/get-started/get-docker/"
}

if ((Invoke-DockerProbe -Arguments @("info")) -ne 0) {
	Stop-WithMessage "Docker is installed but the daemon is not running. Start Docker Desktop or the Docker service, then run this script again."
}

if ((Invoke-DockerProbe -Arguments @("compose", "version")) -ne 0) {
	Stop-WithMessage "Docker Compose v2 was not found. Update Docker Desktop or install the Docker Compose plugin."
}

if (-not (Test-Path -LiteralPath ".env")) {
	if (-not (Test-Path -LiteralPath ".env.dist")) {
		Stop-WithMessage "Missing .env.dist. Run this script from the docker directory in a complete Canary checkout."
	}
	Copy-Item -LiteralPath ".env.dist" -Destination ".env"
	Write-Host "Created docker/.env from docker/.env.dist."
}

if ($Lan) {
	$lanIp = Get-PrimaryLanIPv4
	if (-not $lanIp) {
		Stop-WithMessage "Could not detect a LAN IPv4 address. Edit docker/.env manually and set CANARY_SERVER_IP to the address other PCs can reach."
	}

	$myaacPort = Get-EnvValue -Path ".env" -Name "MYAAC_HTTP_PORT" -DefaultValue "8080"
	Set-EnvValue -Path ".env" -Name "CANARY_SERVER_IP" -Value $lanIp
	Set-EnvValue -Path ".env" -Name "MYAAC_SITE_URL" -Value "http://${lanIp}:${myaacPort}"
	Write-Host "Configured docker/.env for LAN access at ${lanIp}."
}

Initialize-RsaKey

$projectName = if ($env:COMPOSE_PROJECT_NAME) { $env:COMPOSE_PROJECT_NAME } else { "otbr" }

$composeArgs = @("compose", "up", "-d", "--remove-orphans")
if (-not $NoBuild) {
	$composeArgs += "--build"
}

& docker @composeArgs
if ($LASTEXITCODE -ne 0) {
	exit $LASTEXITCODE
}

if (-not $SkipCleanup) {
	& docker container prune --force --filter "label=com.docker.compose.project=$projectName"
	if ($LASTEXITCODE -ne 0) {
		exit $LASTEXITCODE
	}

	& docker image prune --force --filter "label=com.docker.compose.project=$projectName"
	if ($LASTEXITCODE -ne 0) {
		exit $LASTEXITCODE
	}

	if ($CleanupUntil) {
		& docker builder prune --force --filter "until=$CleanupUntil"
	} else {
		& docker builder prune --force
	}
	if ($LASTEXITCODE -ne 0) {
		exit $LASTEXITCODE
	}
}

& docker system df
