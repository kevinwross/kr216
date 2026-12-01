<#
.SYNOPSIS
    The kr216 gate: configure, build and test on this host.

.DESCRIPTION
    One shape across the machines, so the family gate can call any of them with
    the same arguments: -Preset selects the tree, -Krc and -Krld point at a
    toolchain when the rows that need one should run, and -SkipTests builds
    without running the suite.

    The row count is asserted. A suite that registers fewer rows still reports
    success, and a smaller suite is exactly the failure this catches.

.EXAMPLE
    ./scripts/gate-windows.ps1
    ./scripts/gate-windows.ps1 -Preset windows-msvc-debug -SkipTests
#>
[CmdletBinding()]
param(
    [string]$Preset = 'windows-msvc-debug',
    [string]$Krc = '',
    [string]$Krld = '',
    [switch]$SkipTests
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root

# The row counts this gate expects, per preset. A preset that is not listed is
# configured and built but its count is only printed, because a number nobody
# measured is worse than no assertion. The guest rows are opt-in, so the count
# depends on whether this invocation names a toolchain: both counts are measured,
# not guessed, and the configure below forces the option to the matching value so
# a build directory reused from the other shape cannot report the wrong total.
$expectedFull = @{
    'windows-msvc-debug' = 85
}
$expectedHostOnly = 27

$doctor = Join-Path $root 'scripts/doctor.ps1'
if (Test-Path $doctor) {
    & pwsh -NoProfile -File $doctor -Repo kr216
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

# Both spellings are passed. This tree decides whether its guest rows exist from
# KRC_EXECUTABLE/KRLD_EXECUTABLE, and the family convention is KRG_KRC/KRG_KRLD; a
# gate that forwarded only the second silently registered fewer rows, which the row
# count caught. The guest option is set explicitly in both directions so a reused
# build directory cannot keep the other shape's value and pass the wrong count.
$guestTests = [bool]$Krc -and [bool]$Krld
$arguments = @('--preset', $Preset,
               "-DKR216_BUILD_GUEST_TESTS=$(if ($guestTests) { 'ON' } else { 'OFF' })")
if ($Krc) { $arguments += "-DKRG_KRC=$Krc"; $arguments += "-DKRC_EXECUTABLE=$Krc" }
if ($Krld) { $arguments += "-DKRG_KRLD=$Krld"; $arguments += "-DKRLD_EXECUTABLE=$Krld" }

cmake @arguments
if ($LASTEXITCODE -ne 0) { throw "configure failed for $Preset" }
cmake --build --preset $Preset
if ($LASTEXITCODE -ne 0) { throw "build failed for $Preset" }

if ($expectedFull.ContainsKey($Preset)) {
    $expected = if ($guestTests) { $expectedFull[$Preset] } else { $expectedHostOnly }
    $count = (ctest --preset $Preset -N 2>&1 | Select-String -Pattern 'Total Tests: (\d+)' | Select-Object -First 1)
    $rows = if ($count) { $count.Matches.Groups[1].Value } else { '0' }
    if ("$rows" -ne "$expected") {
        throw "$Preset registered $rows rows, expected $expected; a missing row reports success"
    }
    Write-Output "rows registered: $rows (guest rows: $(if ($guestTests) { 'on' } else { 'off' }))"
}

if (-not $SkipTests) {
    ctest --preset $Preset --output-on-failure
    if ($LASTEXITCODE -ne 0) { throw "tests failed for $Preset" }
}

Write-Output "GATE KR216: PASS ($Preset)"
