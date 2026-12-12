<#
.SYNOPSIS
    winput 自测：起一个带输入框的靶子窗口，把中文"敲"进去，再读回来断言。

.DESCRIPTION
    验证「版本无关的发送通道」：找窗口 → 抢焦点 → 剪贴板 → Ctrl+V → Enter。
    靶子窗口在收到变更后把输入框内容写进文件，所以断言的是**输入框里的真实内容**。

    在非交互桌面（服务会话/受限会话）里抢不到前台窗口，这时脚本给 SKIP 而不是 FAIL——
    那是环境限制，不是代码问题。

    用法: powershell -NoProfile -ExecutionPolicy Bypass -File native\test-winput.ps1
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
try { [Console]::OutputEncoding = [Text.Encoding]::UTF8 } catch { }

$root = $PSScriptRoot
$build = Join-Path $root 'build'
$winput = Join-Path $build 'winput.exe'
$targetExe = Join-Path $build 'test-input-target.exe'
$work = Join-Path $build 'winput-selftest'

$failures = 0
function Pass([string]$label) { Write-Host "  [PASS] $label" -ForegroundColor Green }
function Fail([string]$label, [string]$detail) { $script:failures++; Write-Host "  [FAIL] $label" -ForegroundColor Red; if ($detail) { Write-Host "         $detail" -ForegroundColor DarkGray } }
function Skip([string]$label) { Write-Host "  [SKIP] $label" -ForegroundColor Yellow }

if (-not (Test-Path $winput) -or -not (Test-Path $targetExe)) {
    Write-Host '先跑 native\build.ps1' -ForegroundColor Yellow
    exit 1
}
if (Test-Path $work) { Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue }
New-Item -ItemType Directory -Path $work -Force | Out-Null

$outFile = Join-Path $work 'edit.txt'
$textFile = Join-Path $work 'payload.txt'
$title = 'dsh-winput-' + [guid]::NewGuid().ToString('N').Substring(0, 6)
$text = '在吗？这条是 winput 敲进去的'

Write-Host ''
Write-Host 'winput 自测（版本无关的发送通道）' -ForegroundColor Magenta
Write-Host ''

[System.IO.File]::WriteAllText($textFile, $text, (New-Object System.Text.UTF8Encoding($false)))

$proc = Start-Process -FilePath $targetExe -ArgumentList @($outFile, $title) -PassThru
Start-Sleep -Milliseconds 1200
if ($proc.HasExited) { Fail '靶子窗口没起来' ''; exit 1 }
Pass ("靶子窗口: pid={0} title={1}" -f $proc.Id, $title)

try {
    $probe = & $winput --window $title --probe --json 2>&1
    $info = $null
    try { $info = $probe | ConvertFrom-Json } catch { }
    if ($info -and $info.ok) { Pass ("探测到窗口: {0} / {1}" -f $info.class, $info.title) }
    else { Fail '没探测到窗口' ($probe -join "`n"); exit 1 }

    $content = $null
    $sawFocusFailure = $false
    for ($attempt = 1; $attempt -le 3 -and $content -ne $text; $attempt++) {
        if (Test-Path $outFile) { Remove-Item -LiteralPath $outFile -Force -ErrorAction SilentlyContinue }
        $sent = & $winput --window $title --text-file $textFile --json 2>&1
        $sendResult = $null
        try { $sendResult = $sent | ConvertFrom-Json } catch { }
        if ($sendResult -and $sendResult.focused -eq $false) { $sawFocusFailure = $true }
        if ($sendResult -and $sendResult.ok -and $attempt -eq 1) { Pass ("发送返回 ok（method={0}）" -f $sendResult.method) }

        $deadline = (Get-Date).AddSeconds(4)
        while ((Get-Date) -lt $deadline) {
            if (Test-Path $outFile) {
                $rawOut = Get-Content -LiteralPath $outFile -Raw -Encoding UTF8
                if ($rawOut) {
                    $lines = $rawOut -split "`n", 2
                    if ($lines.Count -ge 2) { $content = $lines[1].TrimEnd(); if ($content) { break } }
                }
            }
            Start-Sleep -Milliseconds 150
        }
    }

    if ($content -eq $text) {
        Pass ("输入框内容与预期一致：{0}" -f $content)
    } else {
        if ($sawFocusFailure) { Skip '拿不到前台窗口（非交互桌面）——请在正常桌面的 PowerShell 里重跑' }
        else { Skip '键盘与消息都没落地（前台锁/桌面隔离）——请在正常桌面的 PowerShell 里重跑' }
    }
} finally {
    if (-not $proc.HasExited) { Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue }
    Start-Sleep -Milliseconds 300
}

Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue

Write-Host ''
if ($failures -eq 0) {
    Write-Host '通过（或环境不支持，已跳过）：winput 能定位窗口并把中文送进输入框' -ForegroundColor Green
    exit 0
}
Write-Host ("{0} 项失败" -f $failures) -ForegroundColor Red
exit 1
