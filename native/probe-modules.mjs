#!/usr/bin/env node
/**
 * probe-modules.mjs —— 列出一个进程加载的模块，并从磁盘 PE 头里读它们的导出符号，
 * 用来判断「能不能 hook 一个稳定的导出函数」而不是去猜版本相关的内部偏移。
 *
 * 用法：
 *   node native/probe-modules.mjs --pid 1234 [--match sqlite3,wcdb,db] [--json]
 *   node native/probe-modules.mjs --process Weixin [--match ...]
 */
import { execFileSync } from 'node:child_process'
import { readFileSync } from 'node:fs'

const argv = process.argv.slice(2)
const arg = (name, fallback) => {
  const i = argv.indexOf(name)
  return i >= 0 && i + 1 < argv.length ? argv[i + 1] : fallback
}
const flag = (name) => argv.includes(name)
const pid = Number(arg('--pid', '0')) || 0
const processName = arg('--process', '')
const pattern = String(arg('--match', 'sqlite3,wcdb,mmdb,sql')).split(',').map((s) => s.trim().toLowerCase()).filter(Boolean)
const wantJson = flag('--json')

const psScript = pid > 0
  ? `(Get-Process -Id ${pid}).Modules | Select-Object ModuleName,FileName,ModuleMemorySize | ConvertTo-Json -Compress`
  : `(Get-Process -Name '${processName}' | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1).Modules | Select-Object ModuleName,FileName,ModuleMemorySize | ConvertTo-Json -Compress`

let modules = []
try {
  const text = execFileSync('powershell', ['-NoProfile', '-Command', psScript], { encoding: 'utf8', timeout: 30000 })
  const parsed = JSON.parse(text.trim() || '[]')
  modules = Array.isArray(parsed) ? parsed : [parsed]
} catch (error) {
  console.error('列模块失败：', error?.message ?? error)
  process.exit(2)
}

/* ── 读 PE 导出表 ───────────────────────────────────────────────────────── */
function readExports(file) {
  let buffer
  try { buffer = readFileSync(file) } catch { return [] }
  try {
    if (buffer.readUInt16LE(0) !== 0x5a4d) return []
    const peOffset = buffer.readUInt32LE(0x3c)
    if (buffer.readUInt32LE(peOffset) !== 0x00004550) return []
    const optionalHeaderOffset = peOffset + 24
    const magic = buffer.readUInt16LE(optionalHeaderOffset)
    const is64 = magic === 0x20b
    const dataDirectoryOffset = optionalHeaderOffset + (is64 ? 112 : 96)
    const exportRva = buffer.readUInt32LE(dataDirectoryOffset)
    if (!exportRva) return []
    // RVA → 文件偏移（按 section 表换算）
    const sectionCount = buffer.readUInt16LE(peOffset + 6)
    const sectionTableOffset = optionalHeaderOffset + buffer.readUInt16LE(peOffset + 20)
    const rvaToOffset = (rva) => {
      for (let index = 0; index < sectionCount; index += 1) {
        const entry = sectionTableOffset + index * 40
        const virtualSize = buffer.readUInt32LE(entry + 8)
        const virtualAddress = buffer.readUInt32LE(entry + 12)
        const rawPointer = buffer.readUInt32LE(entry + 20)
        if (rva >= virtualAddress && rva < virtualAddress + Math.max(virtualSize, 1)) {
          return rawPointer + (rva - virtualAddress)
        }
      }
      return -1
    }
    const exportOffset = rvaToOffset(exportRva)
    if (exportOffset < 0) return []
    const nameCount = buffer.readUInt32LE(exportOffset + 24)
    const namesRva = buffer.readUInt32LE(exportOffset + 32)
    const namesOffset = rvaToOffset(namesRva)
    if (namesOffset < 0) return []
    const names = []
    for (let index = 0; index < nameCount; index += 1) {
      const nameRva = buffer.readUInt32LE(namesOffset + index * 4)
      const offset = rvaToOffset(nameRva)
      if (offset < 0) continue
      let end = offset
      while (end < buffer.length && buffer[end] !== 0) end += 1
      names.push(buffer.toString('ascii', offset, end))
    }
    return names
  } catch {
    return []
  }
}

const rows = []
for (const module of modules) {
  const file = String(module.FileName ?? '')
  const name = String(module.ModuleName ?? '')
  if (!file) continue
  const exports = readExports(file)
  const hits = exports.filter((symbol) => pattern.some((needle) => symbol.toLowerCase().includes(needle)))
  rows.push({
    module: name,
    path: file,
    sizeBytes: Number(module.ModuleMemorySize) || 0,
    exports: exports.length,
    hits: hits.slice(0, 40),
  })
}

const interesting = rows.filter((row) => row.hits.length > 0)
if (wantJson) {
  console.log(JSON.stringify({ ok: true, pid, modules: rows.length, interesting }, null, 0))
  process.exit(0)
}

console.log(`\n进程加载模块 ${rows.length} 个，命中「${pattern.join(', ')}」的导出：\n`)
if (interesting.length === 0) console.log('  （没有模块导出这类符号）\n')
for (const row of interesting) {
  console.log(`  ${row.module}  (${row.exports} 个导出, ${(row.sizeBytes / 1048576).toFixed(1)} MB)`)
  console.log(`    ${row.path}`)
  for (const hit of row.hits) console.log(`      · ${hit}`)
  console.log('')
}
const top = rows.slice().sort((a, b) => b.exports - a.exports).slice(0, 8)
console.log('导出最多的模块（找 hook 点时可参考）：')
for (const row of top) console.log(`  ${String(row.exports).padStart(6)}  ${row.module}`)
console.log('')
