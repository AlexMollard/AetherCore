param([string]$StateDirectory = "$PSScriptRoot/../../.temp/willowmere-host/runtime")
$ErrorActionPreference = 'Stop'
& python "$PSScriptRoot/tools/host_world.py" stop --state-dir $StateDirectory
if ($LASTEXITCODE -ne 0) { throw 'Willowmere stop failed; no unrelated process was signalled.' }
