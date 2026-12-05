<p align="right">
  <strong>简体中文</strong> · <a href="README.md">English</a>
</p>

# AI 用量看板

这个固件把 AI Passport 变成一块桌面用量看板,显示三个 AI 编程 CLI 的用量:
**Claude Code**、**Codex CLI** 和 **Gemini**(Gemini CLI 与 Antigravity)。电脑上的小脚本读取各 CLI 本来就写在本机
磁盘上的用量记录,汇总成几个数字,再通过低功耗蓝牙发给设备。

```text
~/.claude/projects/**/*.jsonl ─┐
~/.codex/sessions/**/*.jsonl  ─┼─> ai_usage_feeder(你的电脑)──BLE──> AI Passport
~/.gemini/tmp/*/chats/*       ─┤     只发送聚合数字                    只负责显示
~/.gemini/antigravity*/conversations/*.db ─┘
```

## 服务条款边界

设计上刻意避开了各平台条款所限制的做法:

- **不使用、不转移任何凭据。** 脚本从不打开 `~/.claude/.credentials.json`、
  `~/.codex/auth.json`、`~/.gemini/oauth_creds.json`、API Key 或浏览器 Cookie。设备上不保存
  任何账号数据。
- **不向服务发请求。** 不调用 Anthropic、OpenAI、Google 的 API、网页应用或未公开接口,不抓取
  `claude.ai`、`chatgpt.com` 或 Google 页面,也不把订阅账号的 OAuth 令牌拿到官方客户端以外使用。
- **只读你自己本机的文件。** 读取的是官方 CLI 为当前登录用户写在同一台电脑上的会话日志,
  和你自己打开这些文件没有区别。Antigravity 的会话数据库以只读方式打开(SQLite `mode=ro`),
  只解析 token 数、模型名和时间戳字段。
- **离开电脑的只有聚合数字。** 发送的是 token 数、会话数、模型名,以及 Codex CLI 自己记录的
  限额快照。提示词、回复、文件路径、项目名都不会发送;提示词和回复文本解析完该行即丢弃。

账号使用责任仍在你自己。如果平台修改了本地日志格式或条款,请先复核本工具再继续使用。

## 显示内容

| 字段 | Claude Code | Codex CLI | Gemini(CLI + Antigravity) |
| --- | --- | --- | --- |
| 今天 / 近 7 天 | 输入 + 缓存写入 + 缓存读取 + 输出 token | `token_count` 事件中 `total_tokens` 的增量 | CLI:每条 `gemini` 消息的 `tokens.total`;Antigravity:每次生成的输入 + 缓存输入 + 输出 |
| 输入 / 输出 | 含缓存的输入 / 输出 | 含缓存的输入 / 含推理的输出 | 含缓存的输入 / 含 thoughts 的输出 |
| 今日会话 | 不同的 `sessionId` 数 | 今天有用量的 rollout 文件数 | 今天有用量的 CLI 会话文件与 Antigravity 对话数 |
| 套餐限额 | 本地无记录 | CLI 自己记录的主/次窗口 | 本地无记录 |

Antigravity 的会话数据库格式没有公开文档,脚本尽力解析:读不了或格式变化的文件会跳过并计数,
不会猜测数值。如果以后的 Antigravity 版本改了格式,Gemini 栏可能暂时不含它的用量,直到更新
解析代码。同一个对话同时出现在 `antigravity` 和 `antigravity-ide` 中时只算一次。

“天”按电脑的本地日历日计算。数字只代表这台电脑上的 CLI 用量,不是账单,也不含网页版/桌面
App、其他电脑或直接 API 调用。Claude 和 Gemini 的套餐额度不显示:本机没有官方记录,要获取
就只能采用上面列出的受限做法。

## 电脑端设置

读取日志只用 Python 标准库。蓝牙发送需要 [`bleak`](https://pypi.org/project/bleak/):

```bash
python3 -m pip install -r tools/ai_usage_feeder/requirements.txt
```

不连蓝牙,先看看会发送什么:

```bash
python3 -m tools.ai_usage_feeder --dry-run
```

发送一次,或每 5 分钟持续更新(在仓库根目录运行):

```bash
python3 -m tools.ai_usage_feeder --once
python3 -m tools.ai_usage_feeder --interval 300
```

常用参数:`--providers claude,codex` 只统计部分来源;`--device <地址>` 跳过扫描;
`--claude-dir`、`--codex-dir`、`--gemini-dir` 指定非默认目录。支持 `CLAUDE_CONFIG_DIR` 和
`CODEX_HOME` 环境变量。macOS 第一次运行时请允许终端访问蓝牙。发送模式请在“终端”或 iTerm
等终端应用里运行:如果由没有声明蓝牙权限的应用(部分 IDE、AI 代理应用)启动,macOS 不会弹窗
询问,而是直接以退出码 134 终止 Python 并生成 TCC 崩溃报告。`--dry-run` 不访问蓝牙,在哪里都能运行。Python 3.14 及以上还能读取
zstd 压缩的 Codex 归档会话;更低版本会跳过这些文件并提示。

## 设备操作

设备以 `AI Usage Passport` 名称广播,同一时间只接受一个连接。

| 按键 | 动作 |
| --- | --- |
| UP / DOWN | 上一页 / 下一页:总览、Claude、Codex、Gemini(双击连跳两页) |
| OK | 回到总览 |
| OK 长按 | 关屏 |
| 暗屏或关屏时按任意键 | 只点亮屏幕 |

一分钟无按键自动调暗,十分钟后关屏;收到新数据不会点亮屏幕。总览页底部显示最近一次同步
时间,超过两小时变为黄色。电量计可用时右上角显示电量。

界面为简体中文,汉字来自为本应用生成的思源黑体 SC 子集,见
[资源目录 README](../../assets/README.zh_CN.md#ai-用量看板字库子集)。

## 线格式(v1)

每次写入特征 `7a1e0002-5c3b-4b8e-9d55-2f3c6a9e41b0`(服务 `7a1e0001-…`)是一帧:`A5`、
传输 id、payload 偏移(u16 小端)、payload 总长(u16 小端),然后是数据。分片按顺序到达,
偏移为 0 表示开始新的传输。

payload 是 16 字节头(`AIU1`、版本 1、provider 数、生成时间、UTC 偏移分钟)加每家一条 96 字节
记录:id、flags、今日会话数、今日总量/输入/输出与 7 天总量(u64)、7 个每日千 token 值
(u32,最后一个是今天)、主/次限额百分比、窗口分钟数与距重置秒数,以及 18 字节 ASCII 模型名。
解码在 `main/usage_proto.c`,编码在 `tools/ai_usage_feeder/snapshot.py`,
`tests/test_usage_proto.c` 里的金样快照同时约束两端。

这条链路不加密、不认证,因此无需配对即可使用。附近的 BLE 设备可以读取或替换显示的数字,
但无法通过这条通道接触你电脑上的文件或账号。
