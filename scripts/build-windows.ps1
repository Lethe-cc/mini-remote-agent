param(
    [string]$MingwBin,
    [string]$OpenSslRoot,
    [string]$CaFile,
    [string]$BuildDir = 'build\windows-mingw',
    [switch]$Test
)

$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path $PSScriptRoot -Parent
$originalPath = $env:Path
Push-Location $projectRoot
try {
    if (-not [System.IO.Path]::IsPathRooted($BuildDir)) {
        $BuildDir = Join-Path $projectRoot $BuildDir
    }
    $BuildDir = [System.IO.Path]::GetFullPath($BuildDir)
    if (-not $MingwBin) {
        $gcc = Get-Command gcc.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($gcc) {
            $MingwBin = Split-Path $gcc.Source -Parent
        } else {
            $MingwBin = Join-Path $env:ProgramFiles 'CodeBlocks\MinGW\bin'
        }
    }
    foreach ($tool in @('gcc.exe', 'g++.exe', 'windres.exe')) {
        if (-not (Test-Path -LiteralPath (Join-Path $MingwBin $tool) -PathType Leaf)) {
            throw "Cannot find $tool in $MingwBin. Pass -MingwBin with the MinGW bin directory."
        }
    }
    $MingwBin = (Resolve-Path -LiteralPath $MingwBin).Path
    $env:Path = "$MingwBin;$originalPath"
    $cmake = Get-Command cmake.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    $ninja = Get-Command ninja.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $cmake -or -not $ninja) {
        throw 'CMake and Ninja are required. Install them or add them to PATH.'
    }

    $perl = Get-Command perl.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($perl) {
        $perlPath = $perl.Source
    } else {
        $perlPath = Join-Path $env:LOCALAPPDATA 'Programs\Git\usr\bin\perl.exe'
    }
    if (-not (Test-Path -LiteralPath $perlPath -PathType Leaf)) {
        throw 'Perl is required to build libvterm. Install Perl or add it to PATH.'
    }

    if (-not $OpenSslRoot) {
        if ($env:OPENSSL_ROOT_DIR) {
            $OpenSslRoot = $env:OPENSSL_ROOT_DIR
        } else {
            $OpenSslRoot = Join-Path $projectRoot 'build\mingw-openssl\ucrt64'
        }
    }
    if (-not (Test-Path -LiteralPath (Join-Path $OpenSslRoot 'include\openssl\ssl.h') -PathType Leaf)) {
        throw "OpenSSL headers not found under $OpenSslRoot. Pass -OpenSslRoot with a compatible MinGW OpenSSL development directory."
    }
    $OpenSslRoot = (Resolve-Path -LiteralPath $OpenSslRoot).Path

    if (-not $CaFile) {
        if ($env:CMAKE_TLS_CAINFO) {
            $CaFile = $env:CMAKE_TLS_CAINFO
        } else {
            $gitCa = Join-Path $env:LOCALAPPDATA 'Programs\Git\usr\ssl\certs\ca-bundle.crt'
            if (Test-Path -LiteralPath $gitCa -PathType Leaf) {
                $CaFile = $gitCa
            }
        }
    }
    $configureArgs = @(
        '--preset', 'bundled', '-B', $BuildDir,
        "-DCMAKE_MAKE_PROGRAM:FILEPATH=$($ninja.Source)",
        "-DOPENSSL_ROOT_DIR:PATH=$OpenSslRoot",
        "-DPERL_EXECUTABLE:FILEPATH=$perlPath",
        '-DCMAKE_TLS_VERIFY=ON'
    )
    if ($CaFile) {
        if (-not (Test-Path -LiteralPath $CaFile -PathType Leaf)) {
            throw "CA bundle not found: $CaFile"
        }
        $caPath = (Resolve-Path -LiteralPath $CaFile).Path.Replace('\', '\\')
        $configureArgs += "-DCMAKE_TLS_CAINFO:STRING=$caPath"
    }

    & $cmake.Source @configureArgs
    if ($LASTEXITCODE -ne 0) { throw "CMake configuration failed with exit code $LASTEXITCODE." }
    & $cmake.Source --build $BuildDir
    if ($LASTEXITCODE -ne 0) { throw "Build failed with exit code $LASTEXITCODE." }

    if ($Test) {
        $ctest = Join-Path (Split-Path $cmake.Source -Parent) 'ctest.exe'
        if (-not (Test-Path -LiteralPath $ctest -PathType Leaf)) {
            throw "CTest not found next to $($cmake.Source)."
        }
        & $ctest --test-dir $BuildDir --output-on-failure
        if ($LASTEXITCODE -ne 0) { throw "Tests failed with exit code $LASTEXITCODE." }
    }
    Write-Host "Built: $(Join-Path $BuildDir 'mini-remote-client.exe')"
} finally {
    $env:Path = $originalPath
    Pop-Location
}
