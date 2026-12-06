# Builds the streaming-audio simulator.
#
#   .\build.ps1           -> current implementation
#   .\build.ps1 -Old      -> the 5 ms polling version (A/B comparison)
#
# Needs MSVC (cl.exe) on PATH, i.e. run it from a Developer PowerShell.
param([switch]$Old)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$project = Resolve-Path (Join-Path $root '..\..\project')
$out = if ($Old) { 'stream-sim-old.exe' } else { 'stream-sim.exe' }
$defines = if ($Old) { '/DSIM_OLD' } else { '/DSIM_NEW' }

Push-Location $root
try {
    $args = @(
        '/nologo', '/EHsc', '/std:c++17', '/O2', '/W3', $defines,
        '/I', (Join-Path $root 'include'),
        '/I', (Join-Path $project 'include'),
        '/I', (Join-Path $project 'lib\drmp3'),
        'main.cpp', 'sim_al.cpp',
        ('/Fe:' + $out)
    )
    & cl @args
    if ($LASTEXITCODE -ne 0) { throw 'cl failed' }
    Write-Host ('built ' + $out)
}
finally {
    Pop-Location
}
