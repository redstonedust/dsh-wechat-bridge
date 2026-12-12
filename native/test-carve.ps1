<#
.SYNOPSIS
    自研 hook「读」半边的端到端自测：造库 → 靶子进程把库读进内存 → memscan 抓页 → sqlcarve 拼库并查出行。

.DESCRIPTION
    不需要微信、不需要登录。验证的是技术本身：
      · 能不能在**别的进程**的已提交私有内存里找到 SQLite 页
      · 能不能把这些页拼成可查询的库并读出中文
    这套东西对任何 SQLite/WCDB 客户端都成立（不含版本相关的内部偏移）。

    用法: powershell -NoProfile -ExecutionPolicy Bypass -File native\test-carve.ps1
#>
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
try { [Console]::OutputEncoding = [Text.Encoding]::UTF8 } catch { }

$root = $PSScriptRoot
$build = Join-Path $root 'build'
$memscan = Join-Path $build 'memscan.exe'
$target = Join-Path $build 'test-sqlite-target.exe'
$work = Join-Path $root 'build\carve-selftest'

$failures = 0
function Pass([string]$label) { Write-Host "  [PASS] $label" -ForegroundColor Green }
function Fail([string]$label, [string]$detail) { $script:failures++; Write-Host "  [FAIL] $label" -ForegroundColor Red; if ($detail) { Write-Host "         $detail" -ForegroundColor DarkGray } }

if (-not (Test-Path $memscan) -or -not (Test-Path $target)) {
    Write-Host '先跑 native\build.ps1' -ForegroundColor Yellow
    exit 1
}
if (Test-Path $work) { Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue }
New-Item -ItemType Directory -Path $work -Force | Out-Null

$db = Join-Path $work 'fixture.db'
$dump = Join-Path $work 'dump.bin'

Write-Host ''
Write-Host '自研 hook：读半边自测' -ForegroundColor Magenta
Write-Host ''

# ── 1) 造一个带中文的库（用 node:sqlite，不依赖 python） ──────────────────
$makeDb = @'
const { DatabaseSync } = require('node:sqlite');
const db = new DatabaseSync(process.argv[2]);
db.exec('create table message(id integer primary key, talker text, content text, create_time integer)');
const insert = db.prepare('insert into message(talker,content,create_time) values(?,?,?)');
insert.run('wxid_alice', '你好，这是第 1 条', 1790000000);
insert.run('wxid_alice', '第 2 条：内存里的明文页', 1790000001);
insert.run('wxid_bob', '不同人的消息', 1790000002);
db.close();
console.log('fixture ready');
'@
$makeDbFile = Join-Path $work 'make-fixture.cjs'
Set-Content -LiteralPath $makeDbFile -Value $makeDb -Encoding UTF8
$made = & node $makeDbFile $db 2>&1
if ($LASTEXITCODE -ne 0 -or -not (Test-Path $db)) {
    Fail '造库失败' ($made -join "`n")
    exit 1
}
Pass ("造库: {0} bytes" -f (Get-Item $db).Length)

# ── 2) 起靶子进程，把库整份读进堆 ────────────────────────────────────────
$proc = Start-Process -FilePath $target -ArgumentList @($db, '60') -PassThru -WindowStyle Hidden
Start-Sleep -Milliseconds 1200
if ($proc.HasExited) {
    Fail '靶子进程没能起来' ''
    exit 1
}
Pass ("靶子进程: pid={0}" -f $proc.Id)

try {
    # ── 3) memscan 抓页 ──────────────────────────────────────────────────
    $scanOut = & $memscan --pid "$($proc.Id)" --dump $dump --window 4 --json 2>$null
    $scan = $null
    try { $scan = ($scanOut | Select-Object -Last 1) | ConvertFrom-Json } catch { }
    if (-not $scan -or -not $scan.ok -or $scan.headers -lt 1) {
        Fail 'memscan 没在靶子进程里找到 SQLite 页' ($scanOut -join "`n")
        exit 1
    }
    Pass ("memscan: headers={0}, dump={1} bytes" -f $scan.headers, (Get-Item $dump).Length)

    # ── 4) sqlcarve 拼库 + 查询 ─────────────────────────────────────────
    $carved = & node (Join-Path $root 'sqlcarve.mjs') --dump $dump --sql 'select id,talker,content from message order by id' --json 2>&1
    $carve = $null
    try { $carve = ($carved | Select-Object -Last 1) | ConvertFrom-Json } catch { }
    if (-not $carve -or -not $carve.ok) {
        Fail 'sqlcarve 失败' ($carved -join "`n")
        exit 1
    }
    Pass ("sqlcarve: {0} 页 → {1}" -f $carve.pages, $carve.dbPath)

    $rows = @($carve.rows)
    if ($rows.Count -eq 3 -and $rows[0].content -eq '你好，这是第 1 条' -and $rows[2].talker -eq 'wxid_bob') {
        Pass ("查出行: {0} 行，中文完好（{1}）" -f $rows.Count, $rows[1].content)
    } else {
        Fail '查询结果不对' (($rows | ConvertTo-Json -Compress))
    }
} finally {
    if (-not $proc.HasExited) { Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue }
    Start-Sleep -Milliseconds 300
}

Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue

Write-Host ''
if ($failures -eq 0) {
    Write-Host '全部通过：内存里的明文 SQLite 页可以被抓到、拼回、查询' -ForegroundColor Green
    exit 0
}
Write-Host ("$failures 项失败") -ForegroundColor Red
exit 1
