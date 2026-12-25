param(
    [string]$Tag = "",
    [string]$Edition = "",
    [switch]$SkipBuild
)

$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$tc = Join-Path (Split-Path -Parent $here) 'toolchain'
$cmake = Join-Path $tc 'cmake-4.5.1-windows-x86_64\bin\cmake.exe'
$ninja = Join-Path $tc 'ninja.exe'
$py = 'C:\Users\93543\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe'

if (-not $Tag) { $Tag = 'beta_' + (Get-Date -Format 'yyyyMMddHHmm') }
if (-not $Edition) {
    $t = Get-Content (Join-Path $here 'include\nyan_tune.h') -Raw -Encoding UTF8
    if ($t -match '#define NYAN_FW_EDITION\s+"([^"]*)"') { $Edition = $Matches[1] } else { $Edition = 'community' }
}

$tunePath = Join-Path $here 'include\nyan_tune.h'
$tune = Get-Content $tunePath -Raw -Encoding UTF8
$pattern = '#define NYAN_FW_TAG\s+"[^"]*"'
if ($tune -notmatch $pattern) { throw 'NYAN_FW_TAG not found' }
$tune = [regex]::Replace($tune, $pattern, "#define NYAN_FW_TAG            `"$Tag`"")
Set-Content -Path $tunePath -Value $tune -Encoding UTF8 -NoNewline

if (-not $SkipBuild) {
    $env:TMP = Join-Path $tc 'tmp'
    $env:TEMP = $env:TMP
    $env:PATH = (Join-Path $tc 'xpack-arm-none-eabi-gcc-15.2.1-1.1\bin') + ';' + $tc + ';' + $env:PATH
    & $cmake -S $here -B (Join-Path $here 'build') -G Ninja -DCMAKE_BUILD_TYPE=Release `
        "-DPICO_SDK_PATH=$tc\pico-sdk" -DPICO_PLATFORM=rp2040 -DPICO_BOARD=pico `
        -DPICO_NO_PICOTOOL=1 "-DCMAKE_MAKE_PROGRAM=$ninja" `
        "-DPython3_EXECUTABLE=$py"
    if ($LASTEXITCODE -ne 0) { throw 'CMake configure failed' }
    & $cmake --build (Join-Path $here 'build')
    if ($LASTEXITCODE -ne 0) { throw 'Build failed' }
}

$dist = Join-Path $here 'dist'
New-Item -ItemType Directory -Force -Path $dist | Out-Null
$uf2 = Join-Path $dist "nyanithm_v3_${Edition}_$Tag.uf2"
& $py (Join-Path $here 'tools\mkuf2.py') (Join-Path $here 'build\nyanithm_v3.bin') $uf2 rp2040
if ($LASTEXITCODE -ne 0) { throw 'UF2 packaging failed' }
$h = (Get-FileHash $uf2 -Algorithm SHA256).Hash
Write-Host ("{0} {1} bytes SHA256={2}" -f (Split-Path $uf2 -Leaf), (Get-Item $uf2).Length, $h)
