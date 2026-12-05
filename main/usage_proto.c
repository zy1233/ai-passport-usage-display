// main/usage_proto.c —— 见 usage_proto.h。纯 C,可在主机上测试。
#include "usage_proto.h"

#include <stdio.h>
#include <string.h>

static uint16_t rd_u16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t rd_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t rd_u64(const uint8_t *p) {
    return (uint64_t)rd_u32(p) | ((uint64_t)rd_u32(p + 4) << 32);
}

static bool pct_ok(uint8_t pct) {
    return pct <= 100u || pct == USAGE_PCT_UNKNOWN;
}

static bool decode_provider(const uint8_t *p, usage_snapshot_t *out) {
    const uint8_t id = p[0];
    if (id >= USAGE_PROVIDER_COUNT) return false;
    usage_provider_t *u = &out->providers[id];
    if (u->present) return false;   // 同一家出现两次

    memset(u, 0, sizeof(*u));
    u->present = 1;
    u->flags = p[1];
    if (u->flags & ~(USAGE_FLAG_HAS_DATA | USAGE_FLAG_PRIMARY_LIMIT |
                     USAGE_FLAG_SECONDARY_LIMIT)) {
        return false;
    }
    u->sessions_today = rd_u16(p + 2);
    u->today_total = rd_u64(p + 4);
    u->today_input = rd_u64(p + 12);
    u->today_output = rd_u64(p + 20);
    u->week_total = rd_u64(p + 28);
    for (unsigned i = 0; i < USAGE_DAYS; i++) {
        u->daily_ktok[i] = rd_u32(p + 36 + i * 4);
    }
    u->primary_used_pct = p[64];
    u->secondary_used_pct = p[65];
    u->primary_window_min = rd_u16(p + 66);
    u->primary_reset_s = rd_u32(p + 68);
    u->secondary_window_min = rd_u16(p + 72);
    u->secondary_reset_s = rd_u32(p + 74);
    if (!pct_ok(u->primary_used_pct) || !pct_ok(u->secondary_used_pct)) return false;
    if ((u->flags & USAGE_FLAG_PRIMARY_LIMIT) && u->primary_used_pct > 100u) return false;
    if ((u->flags & USAGE_FLAG_SECONDARY_LIMIT) && u->secondary_used_pct > 100u) return false;
    if (u->week_total < u->today_total) return false;

    // 模型名来自电脑端日志:只保留可打印 ASCII,其余替换为 '?',保证内置字体能显示。
    size_t n = 0;
    for (; n < USAGE_MODEL_LEN && p[78 + n] != 0; n++) {
        const uint8_t c = p[78 + n];
        u->model[n] = (c >= 0x20 && c < 0x7F) ? (char)c : '?';
    }
    u->model[n] = '\0';
    return true;
}

bool usage_snapshot_decode(const uint8_t *data, size_t len, usage_snapshot_t *out) {
    if (!data || !out || len < USAGE_SNAPSHOT_HEADER_SIZE) return false;
    if (memcmp(data, USAGE_SNAPSHOT_MAGIC, 4) != 0) return false;
    if (data[4] != USAGE_SNAPSHOT_VERSION) return false;
    const uint8_t count = data[5];
    if (count > USAGE_PROVIDER_COUNT) return false;
    if (len != USAGE_SNAPSHOT_HEADER_SIZE + (size_t)count * USAGE_PROVIDER_RECORD_SIZE) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    out->generated_unix = rd_u32(data + 8);
    out->utc_offset_min = (int16_t)rd_u16(data + 12);
    if (out->utc_offset_min < -14 * 60 || out->utc_offset_min > 14 * 60) return false;
    for (uint8_t i = 0; i < count; i++) {
        const uint8_t *rec = data + USAGE_SNAPSHOT_HEADER_SIZE + i * USAGE_PROVIDER_RECORD_SIZE;
        if (!decode_provider(rec, out)) return false;
    }
    return true;
}

void usage_reassembler_reset(usage_reassembler_t *r) {
    r->total = 0;
    r->received = 0;
    r->transfer_id = 0;
    r->active = false;
}

usage_frame_result_t usage_reassembler_push(usage_reassembler_t *r,
                                            const uint8_t *frame, size_t len) {
    if (!frame || len < USAGE_FRAME_HEADER_SIZE || frame[0] != USAGE_FRAME_MAGIC) {
        usage_reassembler_reset(r);
        return USAGE_FRAME_ERROR;
    }
    const uint8_t id = frame[1];
    const uint16_t offset = rd_u16(frame + 2);
    const uint16_t total = rd_u16(frame + 4);
    const size_t data_len = len - USAGE_FRAME_HEADER_SIZE;

    if (total == 0 || total > USAGE_FRAME_MAX_TOTAL || data_len == 0 ||
        (size_t)offset + data_len > total) {
        usage_reassembler_reset(r);
        return USAGE_FRAME_ERROR;
    }
    if (offset == 0) {
        r->active = true;
        r->transfer_id = id;
        r->total = total;
        r->received = 0;
    } else if (!r->active || r->transfer_id != id || r->total != total ||
               r->received != offset) {
        usage_reassembler_reset(r);
        return USAGE_FRAME_ERROR;
    }

    memcpy(r->buf + offset, frame + USAGE_FRAME_HEADER_SIZE, data_len);
    r->received = (uint16_t)(offset + data_len);
    if (r->received == r->total) {
        r->active = false;
        return USAGE_FRAME_COMPLETE;
    }
    return USAGE_FRAME_PARTIAL;
}

void usage_format_tokens(uint64_t tokens, char *out, size_t out_size) {
    static const char SUFFIX[] = { 'K', 'M', 'B', 'T' };
    if (tokens < 1000u) {
        snprintf(out, out_size, "%u", (unsigned)tokens);
        return;
    }
    uint64_t unit = 1000u;
    unsigned idx = 0;
    while (idx + 1 < sizeof(SUFFIX) && tokens >= unit * 1000u) {
        unit *= 1000u;
        idx++;
    }
    // 小于 100 保留一位小数,否则取整;四舍五入进位到 1000 时换下一个单位
    // (999.96K -> 1.0M)。每种写法都直接从原值舍入,避免两次舍入。
    for (;;) {
        const uint64_t tenths = (tokens * 10u + unit / 2u) / unit;
        if (tenths < 1000u) {
            snprintf(out, out_size, "%u.%u%c", (unsigned)(tenths / 10u),
                     (unsigned)(tenths % 10u), SUFFIX[idx]);
            return;
        }
        const uint64_t whole = (tokens + unit / 2u) / unit;
        if (whole < 1000u || idx + 1 >= sizeof(SUFFIX)) {
            snprintf(out, out_size, "%u%c", (unsigned)whole, SUFFIX[idx]);
            return;
        }
        unit *= 1000u;
        idx++;
    }
}

void usage_format_ago(uint32_t seconds, char *out, size_t out_size) {
    if (seconds < 60u) {
        snprintf(out, out_size, "刚刚");
    } else if (seconds < 3600u) {
        snprintf(out, out_size, "%u分钟前", (unsigned)(seconds / 60u));
    } else if (seconds < 86400u) {
        snprintf(out, out_size, "%u小时前", (unsigned)(seconds / 3600u));
    } else {
        snprintf(out, out_size, "%u天前", (unsigned)(seconds / 86400u));
    }
}

void usage_format_duration(uint32_t seconds, char *out, size_t out_size) {
    // 向上取整,避免剩 30 秒显示 0 分钟;不用 seconds + 59,以免 UINT32_MAX 回绕成 0。
    const uint32_t minutes = seconds / 60u + (seconds % 60u != 0u);
    if (minutes < 60u) {
        snprintf(out, out_size, "%u分钟", (unsigned)minutes);
    } else if (minutes < 24u * 60u) {
        snprintf(out, out_size, "%u小时%u分", (unsigned)(minutes / 60u),
                 (unsigned)(minutes % 60u));
    } else {
        snprintf(out, out_size, "%u天%u小时", (unsigned)(minutes / 1440u),
                 (unsigned)((minutes % 1440u) / 60u));
    }
}

void usage_format_window(uint16_t minutes, char *out, size_t out_size) {
    if (minutes == 7u * 24u * 60u) {
        snprintf(out, out_size, "每周");
    } else if (minutes != 0u && minutes % 1440u == 0u) {
        snprintf(out, out_size, "%u天", (unsigned)(minutes / 1440u));
    } else if (minutes != 0u && minutes % 60u == 0u) {
        snprintf(out, out_size, "%u小时", (unsigned)(minutes / 60u));
    } else {
        snprintf(out, out_size, "%u分钟", (unsigned)minutes);
    }
}

int usage_local_weekday(uint32_t unix_s, int16_t utc_offset_min) {
    const int64_t local = (int64_t)unix_s + (int64_t)utc_offset_min * 60;
    int64_t days = local / 86400;
    if (local < 0 && local % 86400 != 0) days--;
    // 1970-01-01 是周四(周一=0 时为 3)。
    int64_t wd = (days + 3) % 7;
    if (wd < 0) wd += 7;
    return (int)wd;
}

void usage_bar_heights(const uint32_t values[USAGE_DAYS], int max_px, int out[USAGE_DAYS]) {
    uint32_t peak = 0;
    for (unsigned i = 0; i < USAGE_DAYS; i++) {
        if (values[i] > peak) peak = values[i];
    }
    for (unsigned i = 0; i < USAGE_DAYS; i++) {
        if (peak == 0 || values[i] == 0 || max_px <= 0) {
            out[i] = 0;
            continue;
        }
        int h = (int)(((uint64_t)values[i] * (uint64_t)max_px + peak / 2u) / peak);
        out[i] = h < 1 ? 1 : h;
    }
}

bool usage_limit_still_valid(uint32_t reset_s, uint32_t elapsed_s) {
    return reset_s > elapsed_s;
}
