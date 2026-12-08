# build.ps1 —— 一键构建 + 自动打"版本来源标识 + 构建时间"
#
# 产物(以社区版为例):
#   dist\nyanithm_v3_community_<tag>.uf2        模拟+40门限口径
#   dist\nyanithm_v3_community_real_<tag>.uf2   真实值口径
#   dist\nyanithm_v3_community_fast_<tag>.uf2   最跟手口径(不做中值)
#   dist\nyanithm_v3.uf2                        第一份的固定别名(给 flash.bat 用)
#
# Edition 默认从 nyan_tune.h 的 NYAN_FW_EDITION 读(当前是 community)，
# Tag 默认 = beta_<yyyyMMddHHmm>，会写进固件里的 NYAN_FW_TAG，
# 所以上位机发 0xBE 读回来的标识和文件名一致。
param(
    [string]$Tag = "",
    [string]$Edition = "",
    [switch]$SkipBuild
)

$ErrorActionPreference = 'Continue'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$tc = Join-Path (Split-Path -Parent $here) 'toolchain'
$cmake = Join-Path $tc 'cmake-4.5.1-windows-x86_64\bin\cmake.exe'
$ninja = Join-Path $tc 'ninja.exe'
$py = 'C:\Users\93543\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe'

if (-not $Tag) {
    $Tag = 'beta_' + (Get-Date -Format 'yyyyMMddHHmm')
}
if (-not $Edition) {
    $t = Get-Content (Join-Path $here 'include\nyan_tune.h') -Raw -Encoding UTF8
    if ($t -match '#define NYAN_FW_EDITION\s+"([^"]*)"') { $Edition = $Matches[1] } else { $Edition = 'community' }
}
Write-Host "版本来源: $Edition   构建号: $Tag"

# ---- 1) 把 tag 写进 nyan_tune.h (NYAN_FW_TAG) ----
$tunePath = Join-Path $here 'include\nyan_tune.h'
$tune = Get-Content $tunePath -Raw -Encoding UTF8
$pattern = '#define NYAN_FW_TAG\s+"[^"]*"'
if ($tune -notmatch $pattern) { throw "nyan_tune.h 里找不到 NYAN_FW_TAG" }
$tune = [regex]::Replace($tune, $pattern, "#define NYAN_FW_TAG            `"$Tag`"")
Set-Content -Path $tunePath -Value $tune -Encoding UTF8 -NoNewline
Write-Host "固件标识: NYAN-V3 $Edition $Tag"

# ---- 2) 构建两个口径 ----
if (-not $SkipBuild) {
    $env:TMP = Join-Path $tc 'tmp'
    $env:TEMP = $env:TMP
    $env:PATH = (Join-Path $tc 'xpack-arm-none-eabi-gcc-15.2.1-1.1\bin') + ';' + $tc + ';' + $env:PATH

    foreach ($cfg in @(
            @{ Dir = 'build_B';    Def = '-DNYAN_CDC_ANALOG=ON'; Out = 'nyanithm_v3_B_analog.bin' },
            @{ Dir = 'build_real'; Def = '-DNYAN_CDC_NOFLOOR=ON'; Out = 'nyanithm_v3_real.bin' },
            @{ Dir = 'build_fastraw'; Def = '-DNYAN_CDC_ANALOG=ON -DNYAN_FAST_RAW=ON'; Out = 'nyanithm_v3_fast.bin' }
        )) {
        Write-Host "构建 $($cfg.Dir) ..."
        & $cmake -S $here -B (Join-Path $here $cfg.Dir) -G Ninja -DCMAKE_BUILD_TYPE=Release `
            "-DPICO_SDK_PATH=$tc\pico-sdk" -DPICO_PLATFORM=rp2040 -DPICO_BOARD=pico `
            -DPICO_NO_PICOTOOL=1 $cfg.Def `
            "-DCMAKE_MAKE_PROGRAM=$ninja" "-DPython3_EXECUTABLE=$py" 2>&1 | Out-Null
        & $cmake --build (Join-Path $here $cfg.Dir) 2>&1 | Select-String -Pattern 'error|warning|FAILED'
        if ($LASTEXITCODE -ne 0) { throw "$($cfg.Dir) 构建失败" }
    }
}

# ---- 3) 打包成带时间戳的 UF2 ----
$dist = Join-Path $here 'dist'
New-Item -ItemType Directory -Force -Path $dist | Out-Null

$jobs = @(
    @{ Bin = 'build_B\nyanithm_v3_B_analog.bin'; Uf2 = "nyanithm_v3_${Edition}_$Tag.uf2";        Alias = 'nyanithm_v3.uf2' },
    @{ Bin = 'build_real\nyanithm_v3_real.bin'; Uf2 = "nyanithm_v3_${Edition}_real_$Tag.uf2"; Alias = 'nyanithm_v3_real.uf2' },
    @{ Bin = 'build_fastraw\nyanithm_v3_fast.bin'; Uf2 = "nyanithm_v3_${Edition}_fast_$Tag.uf2"; Alias = 'nyanithm_v3_fast.uf2' }
)
foreach ($j in $jobs) {
    $bin = Join-Path $here $j.Bin
    $uf2 = Join-Path $dist $j.Uf2
    & $py (Join-Path $here 'tools\mkuf2.py') $bin $uf2 rp2040 | Out-Null
    Copy-Item $uf2 (Join-Path $dist $j.Alias) -Force
    $h = (Get-FileHash $uf2 -Algorithm SHA256).Hash
    Write-Host ("  {0,-52} {1,7} 字节  {2}" -f $j.Uf2, (Get-Item $uf2).Length, $h.Substring(0, 16))
}

Write-Host ""
Write-Host "完成。刷机用带 $Tag 的那份，或直接双击 dist\flash.bat（自动挑最新的）。"
