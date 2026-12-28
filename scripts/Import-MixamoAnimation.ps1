param(
	[Parameter(Mandatory = $true)]
	[string]$Source,
	[string]$ProjectRoot = "projects\AnimeNPR",
	[string]$Blender = "blender",
	[string]$AssetPacker
)

$ErrorActionPreference = "Stop"
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$projectRootPath = (Resolve-Path (Join-Path $repoRoot $ProjectRoot)).Path
$sourcePath = (Resolve-Path $Source).Path

if ([string]::IsNullOrWhiteSpace($AssetPacker))
{
	$candidates = @(
		(Join-Path $repoRoot "build\vs2026-msvc\tools\RelWithDebInfo\AssetPacker.exe"),
		(Join-Path $repoRoot "build\default\tools\RelWithDebInfo\AssetPacker.exe")
	)
	$AssetPacker = $candidates | Where-Object { Test-Path $_ } | Select-Object -First 1
}
if ([string]::IsNullOrWhiteSpace($AssetPacker) -or -not (Test-Path $AssetPacker))
{
	throw "AssetPacker was not found. Build the AssetPacker target or pass -AssetPacker."
}

$stem = [IO.Path]::GetFileNameWithoutExtension($sourcePath)
$stage = Join-Path $projectRootPath "Builds\Intermediate\mixamo-import\$stem"
$receipt = Join-Path $projectRootPath ".aether\model-bakes\Builds\Intermediate\mixamo-import\$stem\$stem.gltf.receipt"
New-Item -ItemType Directory -Force $stage | Out-Null

try
{
	& $Blender --background --python (Join-Path $PSScriptRoot "Export-MixamoAnimation.py") -- `
		--source $sourcePath --destination (Join-Path $stage "$stem.gltf")
	if ($LASTEXITCODE -ne 0)
	{
		throw "Blender failed to convert '$sourcePath'."
	}

	& $AssetPacker bake (Join-Path $stage "$stem.gltf") $projectRootPath
	if ($LASTEXITCODE -ne 0)
	{
		throw "AssetPacker failed to bake '$sourcePath'."
	}
}
finally
{
	Remove-Item $stage -Recurse -Force -ErrorAction SilentlyContinue
	Remove-Item $receipt -Force -ErrorAction SilentlyContinue
}
