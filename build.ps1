param([string]$QtRoot = $env:Qt6_ROOT,[string]$Destination = 'dist\PlanetProcessing',[string]$BuildDirectory = 'build',[ValidateRange(1,64)][int]$BuildJobs = 8)
$ErrorActionPreference = 'Stop'
Set-Location -LiteralPath $PSScriptRoot
$vs = 'D:\DevTools\VS2022BuildTools'
if (!(Test-Path "$vs\VC\Auxiliary\Build\vcvars64.bat")) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
}
if (!$QtRoot) {
    $qtCandidates = @()
    $qmake = Get-Command qmake -CommandType Application -ErrorAction SilentlyContinue
    if ($qmake) {
        $qmakeRoot = & $qmake.Source -query QT_INSTALL_PREFIX
        if ($LASTEXITCODE -eq 0) { $qtCandidates += $qmakeRoot }
    }
    $planetCapture = Join-Path (Split-Path $PSScriptRoot) 'PlanetCapture'
    $qtCandidates += (Join-Path $planetCapture '.tools\Qt\6.8.3\msvc2022_64')
    $qtCandidates += (Join-Path $planetCapture 'PlanetCapture-0.3.9-device-handoff-20260905\source\.tools\Qt\6.8.3\msvc2022_64')
    $QtRoot = $qtCandidates | Where-Object { $_ -and (Test-Path -LiteralPath (Join-Path $_ 'bin\Qt6Widgets.dll') -PathType Leaf) } | Select-Object -First 1
}
if (!$QtRoot -or !(Test-Path -LiteralPath (Join-Path $QtRoot 'bin\Qt6Widgets.dll') -PathType Leaf)) { throw 'Specify -QtRoot <Qt 6 MSVC x64 SDK directory>.' }
& cmd.exe /d /s /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') { [Environment]::SetEnvironmentVariable($matches[1],$matches[2],'Process') }
}
$env:VSLANG = '1033'
$env:PATH = "$QtRoot\bin;$env:PATH"
$cargoBin = Join-Path $env:USERPROFILE '.cargo\bin'
if (Test-Path -LiteralPath (Join-Path $cargoBin 'cargo.exe') -PathType Leaf) {
    $env:PATH = "$cargoBin;$env:PATH"
}
$cargo = Get-Command cargo -CommandType Application -ErrorAction SilentlyContinue
if (!$cargo) { throw 'Install the stable Windows x64 MSVC Rust toolchain (rustup) before building.' }
if (!(Get-Command cmake -CommandType Application -ErrorAction SilentlyContinue)) {
    $vsCmake = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake'
    $env:PATH = "$vsCmake\CMake\bin;$vsCmake\Ninja;$env:PATH"
}
$env:QT_PLUGIN_PATH = "$QtRoot\plugins"
$build = [IO.Path]::GetFullPath($BuildDirectory, $PSScriptRoot)
$bin = Join-Path $build 'bin'
$dist = if ([IO.Path]::IsPathRooted($Destination)) { $Destination } else { Join-Path $PSScriptRoot $Destination }
& cmake -S . -B $build -G Ninja "-DCMAKE_PREFIX_PATH=$QtRoot" "-DCMAKE_RUNTIME_OUTPUT_DIRECTORY=$bin" "-DPP_CARGO_EXECUTABLE=$($cargo.Source)" -DPP_RUST_SHARPEN=ON -DCMAKE_BUILD_TYPE=Release
if ($LASTEXITCODE) { throw 'CMake configuration failed.' }
& cmake --build $build --parallel $BuildJobs
if ($LASTEXITCODE) { throw 'Build failed.' }
& ctest --test-dir $build --output-on-failure
if ($LASTEXITCODE) { throw 'Regression tests failed.' }
New-Item -ItemType Directory -Path $dist -Force | Out-Null
foreach ($name in 'PlanetProcessing','pp_image','sms_cli','solar_cli') { Copy-Item -LiteralPath "$bin\$name.exe" -Destination $dist -Force }
& "$QtRoot\bin\windeployqt.exe" --release --no-translations --no-compiler-runtime --no-opengl-sw --no-system-d3d-compiler --skip-plugin-types generic,networkinformation,tls,styles,iconengines,imageformats --dir $dist "$dist\PlanetProcessing.exe"
if ($LASTEXITCODE) { throw 'Qt deployment failed.' }
Copy-Item -LiteralPath "$QtRoot\plugins\platforms\qoffscreen.dll" -Destination "$dist\platforms" -Force
$imageFormats = Join-Path $dist 'imageformats'
New-Item -ItemType Directory -Path $imageFormats -Force | Out-Null
Copy-Item -LiteralPath "$QtRoot\plugins\imageformats\qgif.dll" -Destination $imageFormats -Force
Copy-Item -LiteralPath "$QtRoot\plugins\imageformats\qjpeg.dll" -Destination $imageFormats -Force
if ((Test-Path -LiteralPath "$QtRoot\plugins\imageformats\qsvg.dll") -and (Test-Path -LiteralPath "$QtRoot\bin\Qt6Svg.dll")) {
    Copy-Item -LiteralPath "$QtRoot\plugins\imageformats\qsvg.dll" -Destination $imageFormats -Force
    Copy-Item -LiteralPath "$QtRoot\bin\Qt6Svg.dll" -Destination $dist -Force
}
$redist = Join-Path $env:VCToolsRedistDir 'x64'
Copy-Item -Path "$redist\Microsoft.VC143.CRT\*.dll","$redist\Microsoft.VC143.OpenMP\vcomp140.dll" -Destination $dist -Force
Copy-Item -LiteralPath 'README.md','LICENSE','THIRD_PARTY.md' -Destination $dist -Force
$licenseTarget = Join-Path $dist 'licenses'
New-Item -ItemType Directory -Path $licenseTarget -Force | Out-Null
Get-ChildItem -LiteralPath 'licenses' -File | Copy-Item -Destination $licenseTarget -Force
$manifest = Join-Path $PSScriptRoot 'rust\Cargo.toml'
$rustTarget = 'x86_64-pc-windows-msvc'
$rustTree = & $cargo.Source tree --locked -p pp-ffi --target $rustTarget --manifest-path $manifest --edges normal --prefix none --format '{p}'
if ($LASTEXITCODE) { throw 'Could not identify the Rust release dependencies.' }
$rustMetadata = & $cargo.Source metadata --locked --format-version 1 --filter-platform $rustTarget --manifest-path $manifest
if ($LASTEXITCODE) { throw 'Could not read the Rust dependency licenses.' }
$rustDependencies = $rustTree | ForEach-Object { $_ -replace ' \(\*\)$','' } | Sort-Object -Unique
$rustNotices = foreach ($package in ($rustMetadata | ConvertFrom-Json).packages | Sort-Object name,version) {
    if (!$package.source -or "$($package.name) v$($package.version)" -notin $rustDependencies) { continue }
    "$($package.name) $($package.version) — $($package.license)"
    $root = Split-Path -Parent $package.manifest_path
    $texts = @(Get-ChildItem -LiteralPath $root -File |
        Where-Object Name -Match '^(licen[cs]e|copying|copyright|notice)([._-].*)?$' |
        ForEach-Object FullName)
    if ($package.license_file) { $texts += Join-Path $root $package.license_file }
    foreach ($file in ($texts | Sort-Object -Unique)) {
        Get-Content -LiteralPath $file -Raw
    }
    ''
}
$rustNotices | Set-Content -LiteralPath (Join-Path $licenseTarget 'Rust-Dependencies.txt') -Encoding utf8
$releaseDocs = @(
    'menu-audit-0.15.0.html', 'p2-workflows.md', 'preview-service.md',
    'workspace.png', 'containers.png', 'processing-0.10.0.png', 'planet-map-0.10.0.png', 'sharpcap-stretch-0.6.0.png'
)
$docSources = foreach ($name in $releaseDocs) {
    $source = Join-Path (Join-Path $PSScriptRoot 'docs') $name
    if (!(Test-Path -LiteralPath $source -PathType Leaf)) { throw "Missing release document: $source" }
    $source
}
$docsTarget = Join-Path $dist 'docs'
New-Item -ItemType Directory -Path $docsTarget -Force | Out-Null
$docsFolder = Get-Item -LiteralPath $docsTarget -Force
if ($docsFolder.Attributes -band [IO.FileAttributes]::ReparsePoint) {
    throw "Release docs directory must not be a symbolic link or junction: $docsTarget"
}
Copy-Item -LiteralPath $docSources -Destination $docsTarget -Force
Get-ChildItem -LiteralPath $docsTarget -File -Force | Where-Object { $_.Name -notin $releaseDocs } | ForEach-Object {
    Remove-Item -LiteralPath $_.FullName -Force
}
$example = 'examples\木星实拍'
$exampleTarget = Join-Path $dist $example
New-Item -ItemType Directory -Path $exampleTarget -Force | Out-Null
foreach ($file in '木星处理.ppworkspace','木星_170帧.tif','木星_681帧.tif') {
    Copy-Item -LiteralPath (Join-Path $example $file) -Destination $exampleTarget -Force
}
Write-Host "Ready: $dist\PlanetProcessing.exe"
