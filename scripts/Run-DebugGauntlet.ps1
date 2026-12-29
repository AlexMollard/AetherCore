#!/usr/bin/env pwsh
<#
.SYNOPSIS
    Full autonomous build/test/validation gauntlet for AetherCore.
.DESCRIPTION
    One entry point that runs the whole debug loop without a human in it:

      0. Guard   - the GPU abstraction guard (scripts/check-gpu-abstraction.ps1).
      1. Build   - compile Editor, GameRuntime and EngineTests (MSVC multi-config).
      2. Unit    - run EngineTests.exe and parse the doctest summary.
      3. Editor  - tools/playtest/playtest.py opens the project in Editor.exe under
                   Vulkan validation, presses Play, checks the hero walks on their
                   own, captures the project's fixed shots, then quits.
      4. Runtime - the same project in the standalone game (AetherGame.exe): its
                   scripts must run.

    Both launches fail on any error, validation message or unexplained warning in the
    log, and on a crash, a hang (thread stacks go in the report) or an unclean exit. A
    shot fails when it is blank or shows the missing-texture colour; one that only looks
    different from its reference is reported as a note. They need Python 3 with Pillow
    (AETHER_PYTHON, else python on PATH).

    Emits a human-readable summary and a machine-readable report.json, and exits
    non-zero if any phase fails, so CI can gate on it.

    The Vulkan validation TIER is a compile-time choice in src/engine/Defines.hpp
    (VULKAN_CPU_DEBUG / VULKAN_GPU_DEBUG / VULKAN_BEST_PRACTICES); this harness
    runs whatever the current build compiled and reports which tier it detected.
.PARAMETER BuildDir
    CMake build directory (default: build/vs2022-msvc).
.PARAMETER Config
    Multi-config build type: Debug or Release (default: Debug).
.PARAMETER Targets
    Targets to build (default: Editor GameRuntime EngineTests). In a build tree
    configured with AETHERCORE_BUILD_EDITOR=OFF, Editor is dropped automatically
    and the editor smoke is skipped (runtime + tests still run).
.PARAMETER RunSeconds
    Least time each launch spends playing after the startup scene loads
    (default: 12). GPU-AV instrumentation is slow; bump this for that tier.
.PARAMETER ReadyTimeoutSeconds
    Max wait for the "startup scene loaded" marker before declaring a hang
    (default: 240; the first run on a fresh clone imports the smoke project's models).
.PARAMETER SmokeProject
    Project both launches open, relative to the repository (default: projects/AnimeNPR:
    skinned toon character, PBR city, springs, particles, physics and C# gameplay).
    What to expect of it is in its playtest/playtest.json.
.PARAMETER Repack
    Delete the built engine.pak/project.pak before building so shaders repack
    from source (use after editing shaders or the SPIR-V processor).
.PARAMETER ReportPath
    Where to write the JSON report (default: <BuildDir>/gauntlet-report.json).
.PARAMETER SkipGuard / -SkipBuild / -SkipUnit / -SkipEditor / -SkipRuntime
    Skip individual phases.
.PARAMETER CI
    Hosted-runner mode: skips the Editor and Runtime smokes (a hosted runner has no
    GPU or display). Explicit only - the manual CI workflow passes it. It is NOT
    inferred from $env:CI: agent and tool shells set that variable, which silently
    downgraded the local full run to build+unit while still printing GAUNTLET PASSED.
.EXAMPLE
    ./scripts/Run-DebugGauntlet.ps1
    ./scripts/Run-DebugGauntlet.ps1 -Config Release -Repack
    ./scripts/Run-DebugGauntlet.ps1 -CI            # build + unit only
    ./scripts/Run-DebugGauntlet.ps1 -SkipRuntime -RunSeconds 25
#>

param(
    # Reuse the dev tree instead of the separate Debug one. Same validation coverage (the
    # smokes force --validation, and the layer is compiled into both dev configs), and it
    # skips a second full build of the whole engine - which is what makes the default mode
    # expensive after any widely-included header changes. The tradeoff is real and worth
    # stating: RelWithDebInfo drops AE_ASSERT, so this trades assert coverage for minutes.
    # Use it as the routine gate; run the default before merging.
    [switch]$Fast,
    [string]$BuildDir = "",
    [ValidateSet("Debug", "RelWithDebInfo", "Release")]
    [string]$Config = "",
    [string[]]$Targets = @("Editor", "GameRuntime", "EngineTests", "aether-ctl"),
    [int]$RunSeconds = 12,
    [int]$ReadyTimeoutSeconds = 240,
    [string]$SmokeProject = "projects/AnimeNPR",
    [switch]$Repack,
    [string]$ReportPath = "",
    [switch]$SkipBuild,
    [switch]$SkipUnit,
    [switch]$SkipEditor,
    [switch]$SkipRuntime,
    [switch]$SkipGuard,
    [switch]$CI
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
. "$PSScriptRoot/Qualification.Common.ps1"

# -Fast picks the dev tree; an explicit -BuildDir/-Config still wins over both.
if (-not $BuildDir) { $BuildDir = if ($Fast) { "build/default" } else { "build/vs2022-msvc" } }
if (-not $Config)   { $Config   = if ($Fast) { "RelWithDebInfo" } else { "Debug" } }

$BuildRoot = if ([System.IO.Path]::IsPathRooted($BuildDir)) { $BuildDir } else { Join-Path $RepoRoot $BuildDir }

$CacheFile = Join-Path $BuildRoot "CMakeCache.txt"
if (-not $ReportPath) { $ReportPath = Join-Path $BuildRoot "gauntlet-report.json" }

# Runtime-only tolerance. A tree configured with AETHERCORE_BUILD_EDITOR=OFF has no
# Editor target, so asking cmake to build it (or smoking its exe) would fail for a
# reason that is not a regression. The build directory's cache is the authority;
# a not-yet-configured tree keeps the default all-targets behaviour.
$EditorDisabled = $false
if (Test-Path $CacheFile) {
    $EditorDisabled = [bool](Select-String -LiteralPath $CacheFile -Pattern '^AETHERCORE_BUILD_EDITOR:BOOL=OFF' -Quiet)
}
if ($EditorDisabled -and $Targets -contains "Editor") {
    $Targets = @($Targets | Where-Object { $_ -ne "Editor" })
    Write-Host "  AETHERCORE_BUILD_EDITOR=OFF in this build tree - dropped Editor from the target list." -ForegroundColor DarkYellow
}

# -CI is explicit on purpose; see the .PARAMETER note. Do not re-add $env:CI sniffing.
if ($CI) { $SkipEditor = $true; $SkipRuntime = $true }

# Fresh per-run user state prevents stale log evidence and leaves real preferences alone.
$UserState = Join-Path $RepoRoot "logs/gauntlet-state/$([guid]::NewGuid().ToString('N'))"
New-Item -ItemType Directory -Force $UserState | Out-Null

# --- Console helpers -----------------------------------------------------
function Write-Head($text) { Write-Host "`n=== $text ===" -ForegroundColor Cyan }
function Write-Ok($text)   { Write-Host "  [PASS] $text" -ForegroundColor Green }
function Write-Bad($text)  { Write-Host "  [FAIL] $text" -ForegroundColor Red }
function Write-Skip($text) { Write-Host "  [SKIP] $text" -ForegroundColor DarkGray }
function Write-Note($text) { Write-Host "  $text" -ForegroundColor DarkYellow }

$phases = [System.Collections.Generic.List[object]]::new()
function Add-Phase($obj) { $phases.Add([pscustomobject]$obj) }

# --- Phase 0: Static guards ----------------------------------------------
# The architectural check that used to run on a hosted runner. It costs seconds on the
# machine the code was written on, so there is no reason for it to live anywhere else.
function Invoke-Guard {
    Write-Head "Phase 0: GPU abstraction guard"
    $guardScript = Join-Path $PSScriptRoot "check-gpu-abstraction.ps1"
    if (-not (Test-Path $guardScript)) {
        Write-Bad "check-gpu-abstraction.ps1 not found at $guardScript"
        Add-Phase @{ name = "guard"; status = "fail"; detail = "guard script missing" }
        return $false
    }
    # The guard shells out to ripgrep for every check. Without it each rg call errors and
    # the checks quietly pass on nothing, so refuse rather than report a false clean.
    if (-not (Get-Command rg -ErrorAction SilentlyContinue)) {
        Write-Bad "ripgrep (rg) is not on PATH - the guard cannot run"
        Add-Phase @{ name = "guard"; status = "fail"; detail = "ripgrep not installed" }
        return $false
    }
    Push-Location $RepoRoot
    try { & $guardScript; $exit = $LASTEXITCODE }
    finally { Pop-Location }
    $ok = ($exit -eq 0)
    if ($ok) { Write-Ok "No new GPU abstraction leaks" }
    else { Write-Bad "GPU abstraction guard failed (exit $exit)" }
    Add-Phase @{ name = "guard"; status = if ($ok) { "pass" } else { "fail" } }
    return $ok
}

# --- Phase 1: Build ------------------------------------------------------
function Invoke-Build {
    Write-Head "Phase 1: Build ($Config)"
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    if ($Repack) {
        Get-ChildItem (Join-Path $BuildRoot "data") -Filter "*.pak*" -ErrorAction SilentlyContinue | Remove-Item -Force -ErrorAction SilentlyContinue
        Write-Note "Removed built paks - shaders will repack."
    }
    $args = @("--build", $BuildRoot, "--config", $Config, "--target") + $Targets
    # CMake prints status (e.g. "volk: using Vulkan_INCLUDE_DIRS...") on stderr; under
    # $ErrorActionPreference="Stop" the 2>&1 merge turns those into terminating
    # NativeCommandErrors. Success is judged by $LASTEXITCODE + error regex below.
    $ErrorActionPreference = "Continue"
    $output = & cmake @args 2>&1
    $ErrorActionPreference = "Stop"
    $exit = $LASTEXITCODE
    $sw.Stop()
    $compileErrors = @($output | Where-Object { $_ -match "error C[0-9]|error LNK|error MSB|: error " } | Select-Object -First 25)
    $ok = ($exit -eq 0) -and ($compileErrors.Count -eq 0)
    if ($ok) { Write-Ok "Built $($Targets -join ', ') in $($sw.Elapsed.TotalSeconds.ToString('F1'))s" }
    else {
        Write-Bad "Build failed (exit $exit)"
        $compileErrors | ForEach-Object { Write-Note $_ }
    }
    Add-Phase @{ name = "build"; status = if ($ok) { "pass" } else { "fail" }; durationSec = [math]::Round($sw.Elapsed.TotalSeconds, 1); targets = $Targets; errors = $compileErrors }
    return $ok
}

# --- Phase 2: Unit tests -------------------------------------------------
function Invoke-UnitTests {
    $suiteReport = Join-Path (Split-Path ([IO.Path]::GetFullPath($ReportPath))) 'ctest-qualification.json'
    & pwsh -NoProfile -File "$PSScriptRoot/Invoke-CTestQualification.ps1" -BuildDir $BuildRoot -Config $Config -ReportPath $suiteReport
    $ok = $LASTEXITCODE -eq 0
    $detail = Get-Content -LiteralPath $suiteReport -Raw | ConvertFrom-Json
    Add-Phase @{ name = 'unit'; status = if ($ok) { 'pass' } else { 'fail' }; testCases = $detail.testCases; passed = $detail.passed; failed = $detail.failed; suites = $detail.suites; report = $suiteReport }
    return $ok
}

# --- Playtest (shared by editor + runtime) -------------------------------
function Invoke-Playtest([string]$Name) {
    Write-Head "Phase: $Name playtest"
    $python = if ($env:AETHER_PYTHON) { $env:AETHER_PYTHON } else { 'python' }
    if (-not (Get-Command $python -ErrorAction SilentlyContinue)) {
        Write-Bad "Python not found ($python) - the $Name playtest cannot run"
        Add-Phase @{ name = $Name; status = "fail"; detail = "python not found: $python" }
        return $false
    }
    $state = Join-Path $UserState $Name
    $phaseReport = Join-Path $state 'playtest.json'
    # Out-Host: its output must not become part of this function's return value.
    & $python "$RepoRoot/tools/playtest/playtest.py" $Name --build-root $BuildRoot --config $Config `
        --project (Join-Path $RepoRoot $SmokeProject) --user-state $state --report $phaseReport `
        --run-seconds $RunSeconds --ready-timeout $ReadyTimeoutSeconds | Out-Host
    $ok = $LASTEXITCODE -eq 0
    if (Test-Path -LiteralPath $phaseReport) { $phases.Add((Get-Content -LiteralPath $phaseReport -Raw | ConvertFrom-Json)) }
    else {
        $ok = $false
        Add-Phase @{ name = $Name; status = "fail"; detail = "the playtest wrote no report; its error is above" }
    }
    if ($ok) { Write-Ok "$Name playtest clean" } else { Write-Bad "$Name playtest failed" }
    return $ok
}

# --- Run -----------------------------------------------------------------
Write-Host "AetherCore Debug Gauntlet" -ForegroundColor White
Write-Host "  build: $BuildRoot ($Config)  |  mode: $(if ($CI) { 'CI (build+unit)' } elseif ($Fast) { 'fast (dev tree, no asserts)' } else { 'full' })" -ForegroundColor DarkGray

$results = @{}
$overall = $true

# Independent of the build, so it runs first and never short-circuits it.
if ($SkipGuard) { Write-Head "Phase 0: GPU abstraction guard"; Write-Skip "skipped"; Add-Phase @{ name = "guard"; status = "skip" } }
else { $results.guard = Invoke-Guard; if (-not $results.guard) { $overall = $false } }

if ($SkipBuild) { Write-Head "Phase 1: Build"; Write-Skip "skipped"; Add-Phase @{ name = "build"; status = "skip" } }
else { $results.build = Invoke-Build; if (-not $results.build) { $overall = $false } }

# A broken build makes every later phase meaningless - short-circuit.
$buildOk = $SkipBuild -or $results.build
if (-not $buildOk) {
    Write-Head "Aborting: build failed"
}
else {
    if ($SkipUnit) { Write-Head "Phase 2: Unit tests"; Write-Skip "skipped"; Add-Phase @{ name = "unit"; status = "skip" } }
    else { $results.unit = Invoke-UnitTests; if (-not $results.unit) { $overall = $false } }

    if ($SkipEditor) { Write-Head "Phase: editor playtest"; Write-Skip $(if ($CI) { "skipped (CI: no GPU/display)" } else { "skipped" }); Add-Phase @{ name = "editor"; status = "skip" } }
    elseif ($EditorDisabled) {
        Write-Head "Phase: editor playtest"
        Write-Skip "skipped (AETHERCORE_BUILD_EDITOR=OFF - runtime-only tree, no Editor to launch)"
        Add-Phase @{ name = "editor"; status = "skip"; detail = "editor not built (AETHERCORE_BUILD_EDITOR=OFF)" }
    }
    else { $results.editor = Invoke-Playtest "editor"; if (-not $results.editor) { $overall = $false } }

    if ($SkipRuntime) { Write-Head "Phase: runtime playtest"; Write-Skip $(if ($CI) { "skipped (CI: no GPU/display)" } else { "skipped" }); Add-Phase @{ name = "runtime"; status = "skip" } }
    else { $results.runtime = Invoke-Playtest "runtime"; if (-not $results.runtime) { $overall = $false } }
}

# --- Report --------------------------------------------------------------
$report = [pscustomobject]@{
    timestamp = (Get-Date).ToString("o")
    repoRoot  = $RepoRoot
    buildDir  = $BuildRoot
    userState = $UserState
    config    = $Config
    mode      = if ($CI) { "ci" } else { "full" }
    overall   = if (-not $overall) { 'FAIL' } elseif (@($phases | Where-Object { $_.status -ne 'pass' }).Count) { 'PARTIAL' } else { 'PASS' }
    qualification = Get-QualificationStatus $phases @('guard','build','unit','editor','runtime')
    phases    = $phases
}
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $ReportPath) | Out-Null
$report | ConvertTo-Json -Depth 8 | Set-Content -Path $ReportPath -Encoding UTF8

Write-Head "Summary"
foreach ($p in $phases) {
    $colour = switch ($p.status) { "pass" { "Green" } "fail" { "Red" } default { "DarkGray" } }
    Write-Host ("  {0,-9} {1}" -f $p.name, $p.status.ToUpper()) -ForegroundColor $colour
}
Write-Host "`n  report: $ReportPath" -ForegroundColor DarkGray
if ($overall) { Write-Host "`nGAUNTLET EXECUTED SUCCESSFULLY (qualification: $($report.qualification))`n" -ForegroundColor Green; exit 0 }
else { Write-Host "`nGAUNTLET FAILED`n" -ForegroundColor Red; exit 1 }
