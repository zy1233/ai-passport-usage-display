// main/usage_proto.h —— AI 用量快照的 BLE 传输协议与格式化(纯逻辑,无 ESP-IDF/LVGL 依赖)。
//
// 电脑端 tools/ai_usage_feeder 只读取 Claude Code / Codex CLI / Gemini CLI 在本机写下的
// 用量日志,汇总成一个定长二进制快照,再分片写入本设备的 GATT 特征。设备不持有任何账号
// 凭据,也不直接访问任何 AI 服务。线格式见 tools/ai_usage_feeder/README.md。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// ---- 快照(v1) ----------------------------------------------------------------
#define USAGE_SNAPSHOT_MAGIC        "AIU1"
#define USAGE_SNAPSHOT_VERSION      1u
#define USAGE_SNAPSHOT_HEADER_SIZE  16u
#define USAGE_PROVIDER_RECORD_SIZE  96u
#define USAGE_PROVIDER_COUNT        3u
#define USAGE_SNAPSHOT_MAX_SIZE \
    (USAGE_SNAPSHOT_HEADER_SIZE + USAGE_PROVIDER_COUNT * USAGE_PROVIDER_RECORD_SIZE)
#define USAGE_DAYS                  7u
#define USAGE_MODEL_LEN             18u   // 记录里的定长字段,含结尾 NUL 的空间
#define USAGE_PCT_UNKNOWN           0xFFu

typedef enum {
    USAGE_PROVIDER_CLAUDE = 0,
    USAGE_PROVIDER_CODEX = 1,
    USAGE_PROVIDER_GEMINI = 2,
} usage_provider_id_t;

#define USAGE_FLAG_HAS_DATA        0x01u  // 电脑上找到了该工具的日志
#define USAGE_FLAG_PRIMARY_LIMIT   0x02u  // primary_* 字段有效(CLI 自己记录的限额快照)
#define USAGE_FLAG_SECONDARY_LIMIT 0x04u  // secondary_* 字段有效

typedef struct {
    uint8_t present;                  // 快照里是否带了这一家
    uint8_t flags;
    uint16_t sessions_today;
    uint64_t today_total;
    uint64_t today_input;
    uint64_t today_output;
    uint64_t week_total;
    uint32_t daily_ktok[USAGE_DAYS];  // 千 token;下标 6 = 今天
    uint8_t primary_used_pct;
    uint8_t secondary_used_pct;
    uint16_t primary_window_min;
    uint32_t primary_reset_s;         // 生成快照时距离重置的秒数
    uint16_t secondary_window_min;
    uint32_t secondary_reset_s;
    char model[USAGE_MODEL_LEN + 1];  // 已清洗为可打印 ASCII,保证 NUL 结尾
} usage_provider_t;

typedef struct {
    uint32_t generated_unix;          // 电脑端生成时间(UTC 秒)
    int16_t utc_offset_min;           // 电脑端本地时区偏移
    usage_provider_t providers[USAGE_PROVIDER_COUNT];  // 按 usage_provider_id_t 下标
} usage_snapshot_t;

// 校验并解码一份完整快照。任何字段不合法都返回 false,且不保证 out 内容。
bool usage_snapshot_decode(const uint8_t *data, size_t len, usage_snapshot_t *out);

// ---- 分片重组 ------------------------------------------------------------------
// 每次 GATT 写入 = 6 字节帧头 + 数据:
//   [0]=0xA5 [1]=transfer_id [2..3]=offset(LE) [4..5]=total(LE) [6..]=data
// 分片必须按顺序到达;offset=0 开始新的传输(丢弃未完成的旧传输)。
#define USAGE_FRAME_MAGIC        0xA5u
#define USAGE_FRAME_HEADER_SIZE  6u
#define USAGE_FRAME_MAX_TOTAL    512u

typedef enum {
    USAGE_FRAME_PARTIAL = 0,   // 已接受,等待后续分片
    USAGE_FRAME_COMPLETE,      // 已接受,payload 完整,可调用 decode
    USAGE_FRAME_ERROR,         // 帧不合法或顺序错乱,当前传输已丢弃
} usage_frame_result_t;

typedef struct {
    uint8_t buf[USAGE_FRAME_MAX_TOTAL];
    uint16_t total;
    uint16_t received;
    uint8_t transfer_id;
    bool active;
} usage_reassembler_t;

void usage_reassembler_reset(usage_reassembler_t *r);
usage_frame_result_t usage_reassembler_push(usage_reassembler_t *r,
                                            const uint8_t *frame, size_t len);

// ---- 显示格式化 ----------------------------------------------------------------
// 1234 -> "1.2K",12345678 -> "12.3M";结果总能装进 8 字节。
void usage_format_tokens(uint64_t tokens, char *out, size_t out_size);
// 以下三个函数输出 UTF-8 中文(每个汉字 3 字节),缓冲区至少 USAGE_TEXT_MAX 字节。
// 用到的汉字必须在 assets/fonts 的字库子集里,见 tools/gen_usage_fonts.py。
#define USAGE_TEXT_MAX 32
// 距今秒数 -> "刚刚" / "5分钟前" / "3小时前" / "2天前"。
void usage_format_ago(uint32_t seconds, char *out, size_t out_size);
// 剩余秒数 -> "45分钟" / "2小时13分" / "4天3小时"。
void usage_format_duration(uint32_t seconds, char *out, size_t out_size);
// 限额窗口长度(分钟) -> "5小时" / "每周" / "30天" / "90分钟"。
void usage_format_window(uint16_t minutes, char *out, size_t out_size);
// 生成时刻对应的本地星期几:0=周一 … 6=周日。
int usage_local_weekday(uint32_t unix_s, int16_t utc_offset_min);
// 把 7 天数据按最大值缩放到 [0, max_px];非零值至少 1px。
void usage_bar_heights(const uint32_t values[USAGE_DAYS], int max_px, int out[USAGE_DAYS]);
// 限额已过重置时刻(elapsed >= reset)后,快照里的百分比不再可信。
bool usage_limit_still_valid(uint32_t reset_s, uint32_t elapsed_s);
