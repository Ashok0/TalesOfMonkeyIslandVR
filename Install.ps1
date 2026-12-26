# Copies the built mod into every episode folder, or removes it again.
#   powershell -ExecutionPolicy Bypass -File Install.ps1
#   powershell -ExecutionPolicy Bypass -File Install.ps1 -Uninstall
param(
    [string]$Game = 'C:\Program Files (x86)\GOG Galaxy\Games\Tales of Monkey Island',
    [string]$Configuration = 'Release',
    [switch]$Uninstall
)
$ErrorActionPreference = 'Stop'
$bin = Join-Path $PSScriptRoot "bin\$Configuration"
$episodes = @(Get-ChildItem -LiteralPath $Game -Directory | Where-Object { Test-Path (Join-Path $_.FullName 'MonkeyIsland10?.exe') })
if (-not $episodes) { throw "No episode folders found in '$Game'. Pass the right folder with -Game." }
if (-not $Uninstall -and -not (Test-Path "$bin\d3d9.dll")) { throw "Build the $Configuration configuration first." }

# Never touch a d3d9.dll that belongs to something else (ReShade, dgVoodoo, ...).
function Test-OurDll([string]$Path) {
    [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($Path)).Contains('TomiVR.ini')
}

foreach ($e in $episodes) {
    $dll = Join-Path $e.FullName 'd3d9.dll'
    if ((Test-Path -LiteralPath $dll) -and -not (Test-OurDll $dll)) {
        Write-Warning "$($e.Name): skipped, it already has a d3d9.dll from another mod."
        continue
    }
    if ($Uninstall) {
        if (-not (Test-Path -LiteralPath $dll)) { Write-Host "$($e.Name): not installed"; continue }
        foreach ($f in 'd3d9.dll', 'openxr_loader.dll', 'TomiVR.ini', 'TomiVR.log', 'TomiVR_left.bmp', 'TomiVR_right.bmp') {
            $p = Join-Path $e.FullName $f
            if (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p }
        }
        Write-Host "$($e.Name): removed"
    } else {
        Copy-Item "$bin\d3d9.dll", "$bin\openxr_loader.dll" -Destination $e.FullName -Force
        # Keep the settings of an earlier install.
        if (-not (Test-Path -LiteralPath (Join-Path $e.FullName 'TomiVR.ini'))) { Copy-Item "$bin\TomiVR.ini" -Destination $e.FullName }
        Write-Host "$($e.Name): installed"
    }
}
