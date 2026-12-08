# 自动找 BOOTSEL 盘，刷最新的那份固件（文件名带构建时间，按修改时间取最新）
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path

# 优先用带时间戳的最新构建，找不到再退回固定别名
$fw = Get-ChildItem $here -Filter 'nyanithm_v3_*.uf2' -File |
      Sort-Object LastWriteTime |
      Select-Object -Last 1
if (-not $fw) {
    $fw = Get-Item (Join-Path $here 'nyanithm_v3.uf2') -ErrorAction SilentlyContinue
}
if (-not $fw) {
    Write-Host "找不到固件（dist 里应该有 nyanithm_v3_*.uf2）" -ForegroundColor Red
    exit 1
}
Write-Host "固件: $($fw.Name)" -ForegroundColor Cyan

# 卷标是 bootrom 焊死的, 只能是这两个
$vol = Get-Volume | Where-Object { $_.FileSystemLabel -in @('RPI-RP2', 'RP2350') } | Select-Object -First 1
if (-not $vol) {
    Write-Host "没找到 RPI-RP2 / RP2350 盘。" -ForegroundColor Yellow
    Write-Host "确认: 1) 按住 BOOT 再插线  2) 出现一个 U 盘(不需要装驱动)" -ForegroundColor Yellow
    exit 1
}

$dst = "$($vol.DriveLetter):\"
Write-Host "找到 $($vol.FileSystemLabel) 在 $dst，写入中..." -ForegroundColor Cyan
Copy-Item -LiteralPath $fw -Destination $dst -Force
Write-Host "已写入，板子会自动重启进新固件。" -ForegroundColor Green
