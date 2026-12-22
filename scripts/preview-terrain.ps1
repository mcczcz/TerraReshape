param(
    [long]$Seed = 42,
    [ValidateRange(-30000000, 30000000)][int]$CenterX = 0,
    [ValidateRange(-30000000, 30000000)][int]$CenterZ = 0,
    [ValidateRange(2, 2048)][int]$Size = 512,
    [ValidateRange(1, 128)][int]$Step = 4,
    [string]$Config = "$PSScriptRoot/../config.jsonc",
    [string]$Output = "$PSScriptRoot/../build/preview"
)

$ErrorActionPreference = 'Stop'
$configPath = (Resolve-Path -LiteralPath $Config).Path
$outputPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
Push-Location "$PSScriptRoot/.."
try {
    xmake build terrain-preview
    if ($LASTEXITCODE -ne 0) { throw 'Terrain preview build failed.' }
    xmake run terrain-preview $configPath $outputPath $Seed $CenterX $CenterZ $Size $Step
    if ($LASTEXITCODE -ne 0) { throw 'Terrain preview generation failed.' }
    $files = 'index.html', 'stats.json', 'terrain.png', 'vanilla.png', 'elevation.png', 'delta.png',
             'landforms.png', 'coast.png', 'water.png', 'depth.png', 'rivers.png', 'slope.png',
             'surface.png', 'section-x.png', 'section-z.png'
    foreach ($file in $files) { Join-Path $outputPath $file }
} finally {
    Pop-Location
}
