#!/usr/bin/env node
/**
 * validate-patches.mjs —— 校验本插件的 bundle patch 能不能被 DSH 的 YAML 解析器接受。
 *
 * 为什么要它：0.2.3 的 YAML 解析器对**重复键**报错（旧版容忍），
 * 一个重复键就会让整个 bundle 被跳过：
 *   dsh: failed to parse overlay …cordis.patch.yml: Map keys must be unique at line 98
 * 这类错误在运行时才暴露，所以放进 check.ps1 里当离线门禁。
 *
 * 校验内容：
 *   1. 顶层是「patch 数组」，每一项要么有 insert，要么有 id；
 *   2. 整份 YAML 能解析（重复键、缩进、tab、非法块都会在这里炸）；
 *   3. insert 里的行必须有 name；preset 行的 config 必须有 id 和 plugins。
 *
 * 用法: node scripts/validate-patches.mjs
 */
import { createRequire } from 'node:module'
import { existsSync, readFileSync, readdirSync } from 'node:fs'
import { dirname, join, resolve } from 'node:path'
import { fileURLToPath } from 'node:url'

const here = dirname(fileURLToPath(import.meta.url))
const root = resolve(here, '..')

/* 用 profile 里的 YAML 解析器（和 DSH 自己同一套生态），找不到再退回 js-yaml */
function loadYaml() {
  const candidates = [
    join(process.env.USERPROFILE ?? '', '.dsh', 'profiles', 'desktop', 'index.cjs'),
    join(process.env.USERPROFILE ?? '', '.dsh', 'profiles', 'web', 'index.cjs'),
  ]
  for (const anchor of candidates) {
    // 锚点文件本身可以不存在：createRequire 只用它定位 node_modules
    const require = createRequire(anchor)
    try {
      const yaml = require('yaml')
      return { parse: (text, file) => yaml.parse(text, { uniqueKeys: true, filePath: file }), name: 'yaml' }
    } catch { /* 换下一个 */ }
    try {
      const yaml = require('js-yaml')
      return { parse: (text) => yaml.load(text, { json: false }), name: 'js-yaml' }
    } catch { /* 换下一个 */ }
  }
  return undefined
}

const yaml = loadYaml()
if (!yaml) {
  console.log('  skip 找不到 yaml 解析器（profile 里既没有 yaml 也没有 js-yaml）')
  process.exit(0)
}

const files = ['cordis.patch.yml']
const presetDir = join(root, 'presets')
if (existsSync(presetDir)) {
  for (const name of readdirSync(presetDir)) {
    if (name.endsWith('.yml') || name.endsWith('.yaml')) files.push(join('presets', name))
  }
}

let failures = 0
console.log(`\npatch 校验（${yaml.name}）\n`)

for (const relative of files) {
  const file = join(root, relative)
  if (!existsSync(file)) {
    console.log(`  FAIL ${relative} 不存在`)
    failures += 1
    continue
  }
  let parsed
  try {
    parsed = yaml.parse(readFileSync(file, 'utf8'), file)
  } catch (error) {
    console.log(`  FAIL ${relative} 解析失败：${String(error?.message ?? error).split('\n')[0]}`)
    failures += 1
    continue
  }
  const problems = []
  if (!Array.isArray(parsed)) problems.push('顶层必须是 patch 数组')
  else {
    for (const [index, patch] of parsed.entries()) {
      if (!patch || typeof patch !== 'object') { problems.push(`第 ${index + 1} 项不是对象`); continue }
      if (!patch.insert && !patch.id) problems.push(`第 ${index + 1} 项既没有 insert 也没有 id`)
      for (const [rowIndex, row] of (patch.insert ?? []).entries()) {
        if (!row || typeof row !== 'object') { problems.push(`第 ${index + 1} 项 insert[${rowIndex}] 不是对象`); continue }
        if (!row.name) problems.push(`insert[${rowIndex}] 缺少 name`)
        if (row.name === '@deepseek-ai/dsh-agent-preset') {
          if (!row.config?.id) problems.push(`preset 行 ${row.id ?? rowIndex} 缺少 config.id`)
          if (!Array.isArray(row.config?.plugins)) problems.push(`preset 行 ${row.id ?? rowIndex} 缺少 config.plugins 数组`)
        }
      }
    }
  }
  if (problems.length > 0) {
    console.log(`  FAIL ${relative}`)
    for (const problem of problems) console.log(`         · ${problem}`)
    failures += 1
  } else {
    const rows = parsed.reduce((sum, patch) => sum + (patch.insert?.length ?? 0), 0)
    console.log(`  ok   ${relative}（${parsed.length} 个 patch，${rows} 行）`)
  }
}

console.log(failures === 0 ? '\n全部通过 ✅\n' : `\n${failures} 个文件有问题 ❌\n`)
process.exit(failures === 0 ? 0 : 1)
