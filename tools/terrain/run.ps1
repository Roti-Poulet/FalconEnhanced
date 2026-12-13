# One command for the 1:1 terrain check: generate the reference chunks with the real server (tools/terrain/gen_reference.ps1) and compare Falcon's own against them
# (falcon_terrain_compare). See tools/terrain/README.md.
#
#   powershell -File tools\terrain\run.ps1 -AcceptEula
#   powershell -File tools\terrain\run.ps1 -AcceptEula -Seed 1 -NoGenerate    # compare an existing reference world again
#
# The comparison tool is built on request (it is not part of the ordinary client build):
#   cmake --build build --target falcon_terrain_compare -j 3
param(
    [string[]]$Seed = @('1', '2', '3'),   # (comma-separated works: powershell.exe -File passes one string, split below)
    [string]$OutDir = (Join-Path $env:TEMP 'falcon-terrain'),
    [string]$Compare = (Join-Path (Split-Path -Parent (Split-Path -Parent $PSScriptRoot)) 'build\falcon_terrain_compare.exe'),
    [string]$Data = (Join-Path $env:LOCALAPPDATA 'Falcon\game\26.3'),
    [string]$Paper = '',
    [string]$PaperBase = '',
    [int]$Radius = 5,
    [string[]]$Target = @(),
    [switch]$NoGenerate,
    [switch]$AcceptEula
)
$ErrorActionPreference = 'Stop'
$Seed = @($Seed | ForEach-Object { $_ -split ',' } | Where-Object { $_ -ne '' } | ForEach-Object { [long]$_ })
if (-not (Test-Path $Compare)) {
    throw "no comparison tool at $Compare`: build it first with  cmake --build build --target falcon_terrain_compare -j 3"
}
if (-not $NoGenerate) {
    if ($Paper) {
        & (Join-Path $PSScriptRoot 'gen_reference.ps1') -Seed $Seed -OutDir $OutDir -Radius $Radius -Target $Target -Paper $Paper -PaperBase $PaperBase -AcceptEula:$AcceptEula
    } else {
        & (Join-Path $PSScriptRoot 'gen_reference.ps1') -Seed $Seed -OutDir $OutDir -Radius $Radius -Target $Target -AcceptEula:$AcceptEula
    }
}
foreach ($worldSeed in $Seed) {
    $world = Join-Path $OutDir ("seed-" + $worldSeed + '\world')
    if (-not (Test-Path (Join-Path $world 'level.dat'))) { throw "no reference world at $world (run without -NoGenerate)" }
    $report = Join-Path $OutDir ("report-seed-" + $worldSeed + '.txt')
    $csv = Join-Path $OutDir ("report-seed-" + $worldSeed + '.csv')
    $err = Join-Path $OutDir ("report-seed-" + $worldSeed + '.stderr.txt')
    Write-Host "seed ${worldSeed}: comparing $world"
    $arguments = @('--world', "`"$world`"", '--seed', [string]$worldSeed, '--data', "`"$Data`"", '--csv', "`"$csv`"", '--top', '5')
    $p = Start-Process -FilePath $Compare -ArgumentList $arguments -NoNewWindow -Wait -PassThru -RedirectStandardOutput $report -RedirectStandardError $err
    if ($p.ExitCode -ne 0) { throw "the comparison failed for seed ${worldSeed} (see $err)" }
    Get-Content $report -Tail 40
    Write-Host "seed ${worldSeed}: $report and $csv"
}
