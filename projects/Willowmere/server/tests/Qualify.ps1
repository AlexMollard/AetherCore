param(
    [string]$BuildDirectory = "$PSScriptRoot/../../../../.temp/willowmere-server-build/Debug",
    [string]$Repository = "$PSScriptRoot/../../../..",
    [int]$Port = 27054,
    [switch]$LoadOnly,
    [switch]$FloodOnly
)
$ErrorActionPreference = 'Stop'
$Repository = (Resolve-Path $Repository).Path
$BuildDirectory = (Resolve-Path $BuildDirectory).Path
$logs = Join-Path $Repository 'logs/willowmere'
New-Item -ItemType Directory -Force $logs | Out-Null
$runDirectory = Join-Path $Repository ('.temp/willowmere-qualification-' + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force $runDirectory | Out-Null
$server = Join-Path $BuildDirectory 'WillowmereServer.exe'
$probe = Join-Path $BuildDirectory 'WillowmereProbe.exe'
function Run-Phase([string]$Name, [string]$Data, [int]$Seconds, [string[]]$ProbeArguments) {
    $serverArguments = @('--data-dir', ('"' + $Data + '"'), '--port', $Port, '--run-seconds', ($Seconds + 3))
    $process = Start-Process -FilePath $server -ArgumentList $serverArguments -WindowStyle Hidden -PassThru -RedirectStandardOutput (Join-Path $logs "$Name-server.log") -RedirectStandardError (Join-Path $logs "$Name-server-errors.log")
    $null = $process.Handle
    try {
        & $probe --port $Port --seconds $Seconds @ProbeArguments | Tee-Object -FilePath (Join-Path $logs "$Name-probe.json")
        if ($LASTEXITCODE -ne 0) { throw "$Name probe failed with exit code $LASTEXITCODE" }
        $process.WaitForExit()
        $process.Refresh()
        if ($process.ExitCode -ne 0) { throw "$Name server failed with exit code $($process.ExitCode)" }
    }
    finally {
        if (-not $process.HasExited) { $process.WaitForExit(10000) | Out-Null }
    }
}
$resume = Join-Path $runDirectory 'credentials.json'
$gameData = Join-Path $runDirectory 'gameplay'
if ($LoadOnly) { Run-Phase 'load64' (Join-Path $runDirectory 'load') 6 @('--clients', '64'); return }
if ($FloodOnly) { Run-Phase 'flood' (Join-Path $runDirectory 'flood') 6 @('--clients', '4', '--flood'); return }
Run-Phase 'gameplay' $gameData 25 @('--clients', '2', '--exercise', '--resume-file', $resume)
Run-Phase 'restart' $gameData 4 @('--clients', '2', '--resume-file', $resume)
$first = Get-Content (Join-Path $logs 'gameplay-probe.json') -Raw | ConvertFrom-Json
$restored = Get-Content (Join-Path $logs 'restart-probe.json') -Raw | ConvertFrom-Json
if ($restored.firstPlayer -ne $first.firstPlayer -or $restored.firstPlayerCoins -ne 7 -or -not $restored.firstPlayerQuest) { throw 'Restart did not preserve the authoritative profile' }
Run-Phase 'load64' (Join-Path $runDirectory 'load') 6 @('--clients', '64')
Run-Phase 'flood' (Join-Path $runDirectory 'flood') 6 @('--clients', '4', '--flood')
Write-Output "Willowmere network qualification passed. Evidence: $logs"
