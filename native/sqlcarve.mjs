#!/usr/bin/env node
/**
 * sqlcarve.mjs —— 从 memscan 的 dump 里把 SQLite 库「抠」出来，并列出表/行。
 *
 * dump 格式（memscan --dump 产出）：每段 = 24 字节头（address u64 / pageSize u64 / length u64）+ 原始内存。
 *
 * 抠法：拿每段的 pageSize，从段首顺序切页；每页校验 b-tree 页头（第 1 页在偏移 100，
 * 其余页在偏移 0，类型 ∈ {2,5,10,13}），遇到不合法就停——得到一段连续的合法页序列。
 * 少于 2 页（只有文件头）就当失败，避免把半页数据当库。
 *
 * 用法：
 *   node native/sqlcarve.mjs --dump dump.bin [--out carved.db] [--json]
 *   node native/sqlcarve.mjs --dump dump.bin --sql "select * from message limit 20"
 */
import { readFileSync, writeFileSync } from 'node:fs'
import { DatabaseSync } from 'node:sqlite'

const argv = process.argv.slice(2)
const arg = (name, fallback) => {
  const index = argv.indexOf(name)
  return index >= 0 && index + 1 < argv.length ? argv[index + 1] : fallback
}
const flag = (name) => argv.includes(name)
const dumpPath = arg('--dump', '')
const outPath = arg('--out', '')
const sql = arg('--sql', '')
const wantJson = flag('--json')
const maxPages = Number(arg('--max-pages', '512')) || 512

if (!dumpPath) {
  console.error('usage: node native/sqlcarve.mjs --dump <dump.bin> [--out <db>] [--sql <select>] [--json]')
  process.exit(1)
}

const dump = readFileSync(dumpPath)
const segments = []
let cursor = 0
while (cursor + 24 <= dump.length) {
  const address = Number(dump.readBigUInt64LE(cursor))
  const pageSize = Number(dump.readBigUInt64LE(cursor + 8))
  const length = Number(dump.readBigUInt64LE(cursor + 16))
  cursor += 24
  if (pageSize < 512 || pageSize > 65536 || length <= 0 || cursor + length > dump.length) break
  segments.push({ address, pageSize, bytes: dump.subarray(cursor, cursor + length) })
  cursor += length
}

const isBtreePage = (type) => type === 2 || type === 5 || type === 10 || type === 13

/** 从一段内存里切出连续合法页 */
function carveSegment(segment) {
  const { pageSize, bytes } = segment
  const pageCount = Math.floor(bytes.length / pageSize)
  const pages = []
  for (let index = 0; index < Math.min(pageCount, maxPages); index += 1) {
    const page = bytes.subarray(index * pageSize, (index + 1) * pageSize)
    const typeOffset = index === 0 ? 100 : 0
    const type = page[typeOffset]
    if (!isBtreePage(type)) break
    pages.push(Buffer.from(page))
  }
  return pages
}

const candidates = []
for (const segment of segments) {
  const pages = carveSegment(segment)
  if (pages.length >= 2) {
    candidates.push({ segment, pages, pageSize: segment.pageSize })
  }
}

if (candidates.length === 0) {
  const payload = { ok: false, code: 'no-db', segments: segments.length, message: '没有切出连续合法页（只有文件头？行数太少的空库？）' }
  if (wantJson) console.log(JSON.stringify(payload))
  else console.log('没有可用的库：' + payload.message)
  process.exit(4)
}

/* 选最大的那个候选 */
candidates.sort((left, right) => right.pages.length - left.pages.length)
const best = candidates[0]
const dbBytes = Buffer.concat(best.pages)
const dbPath = outPath || dumpPath.replace(/\.bin$/i, '') + '.carved.db'
writeFileSync(dbPath, dbBytes)

let tables = []
let queryResult = null
let pageCount = 0
try {
  const db = new DatabaseSync(dbPath, { readOnly: true })
  pageCount = best.pages.length
  tables = db.prepare("select name, type, sql from sqlite_master where type in ('table','view') and name not like 'sqlite_%' order by name").all()
    .map((row) => ({ name: String(row.name), type: String(row.type), sql: String(row.sql ?? '').slice(0, 200) }))
  if (sql) queryResult = db.prepare(sql).all()
  db.close()
} catch (error) {
  const payload = { ok: false, code: 'parse-failed', dbPath, pages: best.pages.length, message: String(error?.message ?? error) }
  if (wantJson) console.log(JSON.stringify(payload))
  else console.log('抠出来了但打不开：' + payload.message)
  process.exit(5)
}

const payload = {
  ok: true,
  dbPath,
  pages: pageCount,
  pageSize: best.pageSize,
  sourceAddress: `0x${best.segment.address.toString(16)}`,
  tables,
  ...(queryResult ? { rows: queryResult } : {}),
}

if (wantJson) {
  console.log(JSON.stringify(payload))
  process.exit(0)
}
console.log(`\n抠出 ${pageCount} 页（pageSize=${best.pageSize}）→ ${dbPath}\n`)
console.log('表：')
for (const table of tables) console.log(`  ${table.name}  ${table.sql ? '— ' + table.sql.slice(0, 80) : ''}`)
if (queryResult) {
  console.log('\n查询结果：')
  for (const row of queryResult) console.log('  ' + JSON.stringify(row))
}
console.log('')
