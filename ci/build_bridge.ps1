# Builds JasonPark Bridge (Windows) on GitHub Actions (windows-latest)
#
#   x64  : JasonParkBridge.vst3 (template), JasonParkBridgeBuilder.exe,
#          JasonParkBridgeProbe64.exe, JasonParkBridgeTests.exe
#   Win32: JasonParkBridgeHelper32.exe
#
# Output: dist/JasonPark_Bridge_Windows_x64.zip containing the flat runtime
# folder (Builder + template + helpers) ready to copy anywhere.
#
# Visual Studio detection: vswhere lists installed instances (VS 2019/2022/2026),
# each is matched to the CMake generator with the same major version.

$ErrorActionPreference = 'Stop'
Set-Location -Path $env:GITHUB_WORKSPACE

Write-Host '=== Toolchain diagnostics ==='
cmake --version
$cmakeHelp = (cmake --help) -join "`n"

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$instances = @()
if (Test-Path $vswhere) {
    $raw = & $vswhere -all -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -format json
    $instances = @($raw | ConvertFrom-Json)
}
foreach ($inst in $instances) {
    Write-Host ("VS instance: {0}  version={1}" -f $inst.displayName, $inst.installationVersion)
}

$vsGenerators = @()
foreach ($line in ($cmakeHelp -split "`n")) {
    if ($line -match 'Visual Studio (\d+)\s+(\d{4})') {
        $vsGenerators += [pscustomobject]@{
            Name  = $Matches[0].Trim()
            Major = [int]$Matches[1]
            Year  = [int]$Matches[2]
        }
    }
}

$generator = $null
$sorted = @($instances | Sort-Object { [version]$_.installationVersion } -Descending)
foreach ($inst in $sorted) {
    $major = [int](($inst.installationVersion -split '\.')[0])
    $match = $vsGenerators | Where-Object { $_.Major -eq $major } | Sort-Object Year -Descending | Select-Object -First 1
    if ($match) {
        $generator = $match.Name
        Write-Host ("Selected generator: {0}" -f $generator)
        break
    }
}
if (-not $generator) { Write-Host 'No matching VS generator; using CMake default.' }

$genArgs = @()
if ($generator) { $genArgs = @('-G', $generator) }

# ---------------------------------------------------------------------------
#  x64 build
# ---------------------------------------------------------------------------
Write-Host '=== Configure x64 ==='
cmake -S . -B build_x64 @genArgs -A x64 -DCMAKE_BUILD_TYPE=Release -DJASONPARK_BUILD_TESTS=ON
if ($LASTEXITCODE -ne 0) { throw "x64 configure failed ($LASTEXITCODE)" }

Write-Host '=== Build x64 targets ==='
cmake --build build_x64 --config Release --target JasonParkBridge JasonParkBridgeBuilder JasonParkBridgeProbe64 JasonParkBridgeTests --parallel
if ($LASTEXITCODE -ne 0) { throw "x64 build failed ($LASTEXITCODE)" }

Write-Host '=== Run unit tests ==='
$testExe = Get-ChildItem -Path build_x64 -Recurse -Filter 'JasonParkBridgeTests.exe' | Select-Object -First 1
if (-not $testExe) { throw 'JasonParkBridgeTests.exe not found' }
& $testExe.FullName
if ($LASTEXITCODE -ne 0) { throw "Unit tests failed ($LASTEXITCODE)" }

# ---------------------------------------------------------------------------
#  Win32 x86 helper build
# ---------------------------------------------------------------------------
Write-Host '=== Configure Win32 x86 ==='
cmake -S . -B build_x86 @genArgs -A Win32 -DCMAKE_BUILD_TYPE=Release -DJASONPARK_BUILD_TESTS=OFF
if ($LASTEXITCODE -ne 0) { throw "x86 configure failed ($LASTEXITCODE)" }

Write-Host '=== Build JasonParkBridgeHelper32 ==='
cmake --build build_x86 --config Release --target JasonParkBridgeHelper32 --parallel
if ($LASTEXITCODE -ne 0) { throw "x86 build failed ($LASTEXITCODE)" }

# ---------------------------------------------------------------------------
#  Stage dist + zip
# ---------------------------------------------------------------------------
Write-Host '=== Stage dist ==='
$stage = Join-Path 'dist' 'JasonPark_Bridge_Windows_x64'
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Force -Path $stage | Out-Null

function Copy-Found($root, $name) {
    $f = Get-ChildItem -Path $root -Recurse -Filter $name | Select-Object -First 1
    if (-not $f) { throw "Required artifact not found: $name" }
    Copy-Item $f.FullName (Join-Path $stage $name) -Force
    Write-Host ("  {0}  <-  {1}" -f $name, $f.FullName.Substring($root.Length))
}

Copy-Found 'build_x64' 'JasonParkBridge.vst3'
Copy-Found 'build_x64' 'JasonParkBridgeBuilder.exe'
Copy-Found 'build_x64' 'JasonParkBridgeProbe64.exe'
Copy-Found 'build_x86' 'JasonParkBridgeHelper32.exe'
if (Test-Path 'README.md') { Copy-Item 'README.md' (Join-Path $stage 'README.md') -Force }

Get-ChildItem -Path $stage | ForEach-Object { '{0,12}  {1}' -f $_.Length, $_.Name }

$zip = Join-Path 'dist' 'JasonPark_Bridge_Windows_x64.zip'
if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path $stage -DestinationPath $zip -CompressionLevel Optimal
Get-Item $zip | Format-List Name, Length
