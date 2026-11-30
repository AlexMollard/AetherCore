param(
    [string]$WebRoot = "$PSScriptRoot/Builds/Web/Willowmere",
    [string]$BuildRoot = "$PSScriptRoot/../../build/vs2026-msvc",
    [string]$Configuration = 'Debug',
    [string]$ServerPath = '',
    [string]$GatewayPath = '',
    [string]$DataDirectory = "$PSScriptRoot/../../.temp/willowmere-host/data",
    [string]$StateDirectory = "$PSScriptRoot/../../.temp/willowmere-host/runtime",
    [string]$LogDirectory = "$PSScriptRoot/../../logs/willowmere/selfhost",
    [string]$Bind = '127.0.0.1',
    [string]$PublicHost = '',
    [string]$PublicWebUrl = '',
    [string]$PublicGatewayUrl = '',
    [string]$Origins = '',
    [string]$GatewayToken = 'willowmere-local',
    [int]$ServerPort = 27050,
    [int]$GatewayPort = 8788,
    [int]$WebPort = 18991,
    [switch]$AllowLan
)
$ErrorActionPreference = 'Stop'
$arguments = @('start', '--web-root', $WebRoot, '--build-root', $BuildRoot, '--config', $Configuration,
    '--data-dir', $DataDirectory, '--state-dir', $StateDirectory, '--log-dir', $LogDirectory,
    '--bind', $Bind, '--gateway-token', $GatewayToken, '--server-port', $ServerPort, '--gateway-port', $GatewayPort, '--web-port', $WebPort)
if ($ServerPath) { $arguments += @('--server', $ServerPath) }
if ($GatewayPath) { $arguments += @('--gateway', $GatewayPath) }
if ($PublicHost) { $arguments += @('--public-host', $PublicHost) }
if ($PublicWebUrl) { $arguments += @('--public-web-url', $PublicWebUrl) }
if ($PublicGatewayUrl) { $arguments += @('--public-gateway-url', $PublicGatewayUrl) }
if ($Origins) { $arguments += @('--origins', $Origins) }
if ($AllowLan) { $arguments += '--allow-lan' }
& python "$PSScriptRoot/tools/host_world.py" @arguments
if ($LASTEXITCODE -ne 0) { throw 'Willowmere did not start; see the reported prerequisites or log.' }
