# 自动找 BOOTSEL 盘, 刷 dist 里最新的那份固件（按文件修改时间取最新）
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path

$fw = Get-ChildItem $here -Filter 'nyanithm_v3_*.uf2' -File |
      Sort-Object LastWriteTime |
      Select-Object -Last 1
if (-not $fw) {
    Write-Host "dist 里没有固件（应该有一个 nyanithm_v3_community_*.uf2）" -ForegroundColor Red
    exit 1
}
Write-Host "固件: $($fw.Name)" -ForegroundColor Cyan

# 卷标是 bootrom 焊死的, 只能是这两个
$vol = Get-Volume | Where-Object { $_.FileSystemLabel -in @('RPI-RP2', 'RP2350') } | Select-Object -First 1
if (-not $vol) {
    Write-Host "没找到 RPI-RP2 / RP2350 盘。" -ForegroundColor Yellow
    Write-Host "确认: 1) 长按面板四个角 2 秒进刷写  2) 插线后出现一个 U 盘(不用装驱动)" -ForegroundColor Yellow
    exit 1
}

$dst = "$($vol.DriveLetter):\"
Write-Host "写入: $dst" -ForegroundColor Cyan
Copy-Item -LiteralPath $fw.FullName -Destination $dst -Force
Write-Host "已写入，板子会自动重启进新固件。" -ForegroundColor Green
