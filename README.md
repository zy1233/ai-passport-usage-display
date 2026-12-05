# AI Passport · AI 用量看板

把 FoloToy AI Passport(ESP32-C3,240×320 屏)变成桌面 AI 用量看板,显示本机
**Claude Code**、**Codex CLI** 和 **Gemini**(Gemini CLI 与 Antigravity)的 token 用量概览。

```text
本机 CLI 日志 ──> tools/ai_usage_feeder(电脑)──BLE──> AI Passport(只负责显示)
                    只读本地文件,只发送聚合数字
```

## 功能

- **总览页**:三家今日 token 总量、近 7 天总量、7 天柱状图;Codex 显示 CLI 自己记录的限额百分比。
- **详情页**:今日输入/输出、会话数、模型名、近 7 天柱状图、限额与重置倒计时。
- **简体中文界面**:思源黑体 SC 子集字库,由 `tools/gen_usage_fonts.py` 生成。
- **省电**:一分钟无操作调暗,十分钟关屏;收到新数据不会点亮屏幕。

| 按键 | 动作 |
| --- | --- |
| UP / DOWN | 翻页:总览、Claude、Codex、Gemini(双击连跳两页) |
| OK | 回到总览 |
| OK 长按 | 关屏 |

## 服务条款边界

电脑端脚本只读取官方 CLI 写在本机的会话日志,不打开任何凭据文件、不调用任何 AI 服务接口、
不抓取网页;离开电脑的只有 token 数、会话数、模型名等聚合数字。详见
[电脑端说明](tools/ai_usage_feeder/README.zh_CN.md#服务条款边界)。

## 快速开始

1. 用 ESP-IDF 5.5.3 构建并烧录固件:`./tools/validate.sh --firmware`,
   再按 [烧录说明](docs/development/engineering/firmware-layout.md#flashing-and-stored-data) 烧录。
2. 在电脑上安装依赖并运行(请在“终端”或 iTerm 中运行,以便 macOS 弹出蓝牙授权):

   ```bash
   python3 -m pip install -r tools/ai_usage_feeder/requirements.txt
   python3 -m tools.ai_usage_feeder --interval 300
   ```

完整说明、显示字段定义与蓝牙线格式见 [tools/ai_usage_feeder/README.zh_CN.md](tools/ai_usage_feeder/README.zh_CN.md)
([English](tools/ai_usage_feeder/README.md))。

## 注意

- 数字只代表这台电脑上的 CLI 用量,不是账单,也不含网页版、其他电脑或直接 API 调用。
- Claude 与 Gemini 的套餐额度本机没有官方记录,因此不显示。
- Antigravity 的数据库格式没有公开文档,版本更新后可能暂时读不到它的用量。
- 蓝牙链路不加密,附近设备可以读取或替换显示的数字,但无法接触电脑上的文件或账号。

基于 [FoloToy AI Passport](docs/README.md) 开源工程;硬件与开发文档见 [docs/](docs/README.md)。
