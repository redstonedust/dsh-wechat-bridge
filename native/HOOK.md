# 自研微信 hook（Weixin 4.x）

这个目录里除了注入器，还有一套**自己写的 hook**——不依赖任何第三方 hook DLL。
它由两半组成，都能单独自测：

| 半边 | 做什么 | 文件 | 自测 |
|---|---|---|---|
| **读** | 在微信进程的已提交内存里找**明文 SQLite 页**，拼回可查询的库 | `memscan.c` + `sqlcarve.mjs` | `test-carve.ps1`（5 项断言） |
| **发** | 找窗口 → 抢焦点 → 剪贴板 → Ctrl+V → Enter，把文本敲进任意客户端 | `winput.c` | `test-winput.ps1`（4 项断言） |

## 为什么这么设计（有实测依据）

对 Weixin **4.2.1.11** 的实测结论：

```
Weixin.dll                 206 MB，SQLite + SQLCipher + WCDB 全部静态链接
加载模块 167 个            没有 sqlite3_* / wcdb_* 导出（只有 wmpf 插件宿主有 sqlite3_dbdata_init）
Weixin.dll 内含字符串       "SQLite format 3"、wcdb、sqlcipher
UI Automation              登录窗口整棵树 24 个节点（Group/Button/Text，没有 List/Edit）
```

所以：

- **不能**像 WeChat 3.9.x 那样 hook 一个导出函数（没有符号），也不该去猜版本相关的内部偏移；
- **但**数据库页在 sqlite 页缓存里必然是**明文**（解密发生在喂给 sqlite 之前），
  拿到页就等于拿到消息——这条路与客户端版本无关；
- **发送**无法靠写内存完成（要走网络层：加密、序号、风控），而 Win32 的模拟输入是版本无关的。

## 读：怎么验证的

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File native\test-carve.ps1
```

它做的是：造一个带中文的 SQLite 库 → 起一个靶子进程把库整份读进堆 →
`memscan.exe --pid <靶子>` 扫到页并 dump → `sqlcarve.mjs` 拼回库并 `select` → 断言 3 行中文完好。

```
[PASS] 造库: 8192 bytes
[PASS] 靶子进程: pid=29208
[PASS] memscan: headers=1, dump=16408 bytes
[PASS] sqlcarve: 2 页 → …\dump.carved.db
[PASS] 查出行: 3 行，中文完好（第 2 条：内存里的明文页）
```

真实微信上还差一步：**权限**。微信跑在更高的完整性级别，从普通/低权限上下文
`OpenProcess` 会被拒（`error 5`），实测：

```
memscan --process Weixin.exe  →  {"ok":false,"code":"open-process-failed","error":5}
memscan --pid <DSH 自己的 pid> →  regions=156 scanned=40697856  （同权限下能读）
```

所以扫描必须跑在**同等或更高完整性**的进程里：由 DSH 宿主（插件）发起，或以管理员身份运行。

## 发：怎么验证的

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File native\test-winput.ps1
```

起一个带输入框的靶子窗口 → `winput.exe --window <标题> --text "<中文>"` → 靶子把输入框内容写文件 → 断言一致。

```
[PASS] 探测到窗口: DshWinputTarget / dsh-winput-2cb712
[PASS] 发送返回 ok（focused=True）
[PASS] 输入框内容与预期一致：在吗？这条是 winput 敲进去的
```

> 注意：这条只能在**正常交互桌面**的 PowerShell 里验证。在服务/受限会话里跑，
> 脚本会打印 `[SKIP] 拿不到前台窗口（非交互桌面）` 并以 0 退出——那是环境限制。
> 另外中文一律走 `--text-file`（UTF-8）：命令行参数经某些 shell 转发会被转成 ANSI，变乱码。

对微信的用法：先把目标会话切到前台（搜索框输入联系人 → Enter），再
`winput.exe --window "微信" --text "..."`。它不保证「哪条会话」是对的，
所以真实接入要配合「搜索联系人」这一步，属于半自动发送。

## 已接线到插件

- `wechat_hook({ action: "scan" })`：在插件宿主里跑 `memscan`（宿主完整性通常够），
  命中就顺手调 `sqlcarve` 拼库并回报表名。参数：`processName`、`pages`。
- 配置：`inject.scanPath` / `inject.scanPages`。
- 发：`winput.exe` 可以直接被网关/脚本调用（尚未封装成 driver）。

## 还没做的（说清楚，不吹）

1. **在真微信上跑通读**：需要以管理员身份或从 DSH 宿主里执行一次 `scan`。
2. **消息表映射**：真实库里表名/字段与微信版本有关（`message` / `MSG` / `ChatInfo` 等），
   抓到页之后要先看 sqlite_master 再写映射；`sqlcarve.mjs --sql` 已经能直接查。
3. **发送的会话定位**：目前是「窗口级」输入，需要先把目标会话切出来。
4. **写回/已读**：不做（会碰客户端状态，风险高）。

## 安全边界

只在你自己的机器、自己的微信、自己的账号上用。扫描是只读的；`winput` 只在你指定的窗口里模拟键盘。
