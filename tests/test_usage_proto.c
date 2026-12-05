// tests/test_usage_proto.c —— 用量快照协议、分片重组与格式化的 host 测试。
//
// GOLDEN_SNAPSHOT_HEX 由 tools/ai_usage_feeder/snapshot.py 编码得到;
// tests/test_ai_usage_feeder.py 从本文件读取同一常量并断言 Python 编码结果一致,
// 两端线格式因此互相锁定。
#include "usage_proto.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static const char GOLDEN_SNAPSHOT_HEX[] =
    "4149553101030000a03c3269e001000000010300797b4c000000000088c24b00"
    "00000000f1b800000000000019c5660100000000e803000000000000d0070000"
    "b80b000000000000d430000094130000ffff000000000000000000000000636c"
    "617564652d6f7075732d352d3500000001070100e0630c0000000000f00d0c00"
    "00000000f055000000000000607e120000000000000000000000000000000000"
    "0000000000000000900100002c030000220c2c012c1f00006027407e05006770"
    "742d352e352d636f646578000000000002000000000000000000000000000000"
    "0000000000000000000000000000000000000000000000000000000000000000"
    "00000000000000000000000000000000ffff0000000000000000000000000000"
    "00000000000000000000000000000000";

static size_t unhex(const char *hex, uint8_t *out, size_t cap) {
    size_t n = strlen(hex) / 2;
    assert(n <= cap);
    for (size_t i = 0; i < n; i++) {
        unsigned v;
        assert(sscanf(hex + 2 * i, "%2x", &v) == 1);
        out[i] = (uint8_t)v;
    }
    return n;
}

static void expect_tokens(uint64_t v, const char *want) {
    char buf[16];
    usage_format_tokens(v, buf, sizeof(buf));
    if (strcmp(buf, want) != 0) {
        fprintf(stderr, "format_tokens(%llu) = %s, want %s\n",
                (unsigned long long)v, buf, want);
        assert(0);
    }
}

static void test_golden_decode(void) {
    uint8_t buf[USAGE_SNAPSHOT_MAX_SIZE];
    size_t n = unhex(GOLDEN_SNAPSHOT_HEX, buf, sizeof(buf));
    assert(n == USAGE_SNAPSHOT_MAX_SIZE);
    usage_snapshot_t s;
    assert(usage_snapshot_decode(buf, n, &s));
    assert(s.generated_unix == 1764900000u);
    assert(s.utc_offset_min == 480);

    const usage_provider_t *c = &s.providers[USAGE_PROVIDER_CLAUDE];
    assert(c->present && c->flags == USAGE_FLAG_HAS_DATA);
    assert(c->today_total == 5012345u && c->today_input == 4965000u);
    assert(c->today_output == 47345u && c->sessions_today == 3);
    assert(c->week_total == 23512345u);
    assert(c->daily_ktok[0] == 1000u && c->daily_ktok[5] == 12500u && c->daily_ktok[6] == 5012u);
    assert(strcmp(c->model, "claude-opus-5-5") == 0);
    assert(c->primary_used_pct == USAGE_PCT_UNKNOWN);

    const usage_provider_t *x = &s.providers[USAGE_PROVIDER_CODEX];
    assert(x->flags == (USAGE_FLAG_HAS_DATA | USAGE_FLAG_PRIMARY_LIMIT |
                        USAGE_FLAG_SECONDARY_LIMIT));
    assert(x->primary_used_pct == 34 && x->primary_window_min == 300);
    assert(x->primary_reset_s == 7980u);
    assert(x->secondary_used_pct == 12 && x->secondary_window_min == 10080);
    assert(x->secondary_reset_s == 360000u);
    assert(strcmp(x->model, "gpt-5.5-codex") == 0);

    const usage_provider_t *g = &s.providers[USAGE_PROVIDER_GEMINI];
    assert(g->present && g->flags == 0 && g->today_total == 0 && g->model[0] == '\0');
}

static void test_decode_rejects_bad_input(void) {
    uint8_t buf[USAGE_SNAPSHOT_MAX_SIZE];
    usage_snapshot_t s;
    size_t n = unhex(GOLDEN_SNAPSHOT_HEX, buf, sizeof(buf));

    assert(!usage_snapshot_decode(buf, n - 1, &s));          // 截断
    assert(!usage_snapshot_decode(NULL, n, &s));

    uint8_t bad[USAGE_SNAPSHOT_MAX_SIZE];
    memcpy(bad, buf, n);
    bad[0] = 'X';
    assert(!usage_snapshot_decode(bad, n, &s));               // magic

    memcpy(bad, buf, n);
    bad[4] = 2;
    assert(!usage_snapshot_decode(bad, n, &s));               // 版本

    memcpy(bad, buf, n);
    bad[USAGE_SNAPSHOT_HEADER_SIZE + USAGE_PROVIDER_RECORD_SIZE] = 0;   // codex 记录改成 claude
    assert(!usage_snapshot_decode(bad, n, &s));               // 重复 provider

    memcpy(bad, buf, n);
    bad[USAGE_SNAPSHOT_HEADER_SIZE + USAGE_PROVIDER_RECORD_SIZE + 64] = 101;
    assert(!usage_snapshot_decode(bad, n, &s));               // 百分比越界

    memcpy(bad, buf, n);
    bad[USAGE_SNAPSHOT_HEADER_SIZE + 1] = 0x80;
    assert(!usage_snapshot_decode(bad, n, &s));               // 未知 flag

    memcpy(bad, buf, n);
    memset(bad + USAGE_SNAPSHOT_HEADER_SIZE + 28, 0, 8);      // week < today
    assert(!usage_snapshot_decode(bad, n, &s));

    // 只含一家的短快照合法;缺席的 provider present=0。
    memcpy(bad, buf, USAGE_SNAPSHOT_HEADER_SIZE + USAGE_PROVIDER_RECORD_SIZE);
    bad[5] = 1;
    assert(usage_snapshot_decode(bad, USAGE_SNAPSHOT_HEADER_SIZE + USAGE_PROVIDER_RECORD_SIZE, &s));
    assert(s.providers[0].present && !s.providers[1].present && !s.providers[2].present);

    // 模型名里的非 ASCII 字节被替换,结果始终 NUL 结尾。
    memcpy(bad, buf, n);
    memset(bad + USAGE_SNAPSHOT_HEADER_SIZE + 78, 0xE4, USAGE_MODEL_LEN);
    assert(usage_snapshot_decode(bad, n, &s));
    assert(strlen(s.providers[0].model) == USAGE_MODEL_LEN);
    assert(s.providers[0].model[0] == '?');
}

static size_t make_frame(uint8_t *out, uint8_t id, uint16_t offset, uint16_t total,
                         const uint8_t *data, size_t len) {
    out[0] = USAGE_FRAME_MAGIC;
    out[1] = id;
    out[2] = (uint8_t)offset;
    out[3] = (uint8_t)(offset >> 8);
    out[4] = (uint8_t)total;
    out[5] = (uint8_t)(total >> 8);
    memcpy(out + USAGE_FRAME_HEADER_SIZE, data, len);
    return len + USAGE_FRAME_HEADER_SIZE;
}

static void test_reassembly(void) {
    uint8_t payload[USAGE_SNAPSHOT_MAX_SIZE];
    size_t n = unhex(GOLDEN_SNAPSHOT_HEX, payload, sizeof(payload));
    usage_reassembler_t r;
    usage_reassembler_reset(&r);
    uint8_t frame[256];

    // 194 字节一片(与 feeder 的 200 字节写入上限一致):两片完成。
    size_t len = make_frame(frame, 7, 0, (uint16_t)n, payload, 194);
    assert(usage_reassembler_push(&r, frame, len) == USAGE_FRAME_PARTIAL);
    len = make_frame(frame, 7, 194, (uint16_t)n, payload + 194, n - 194);
    assert(usage_reassembler_push(&r, frame, len) == USAGE_FRAME_COMPLETE);
    assert(r.received == n && memcmp(r.buf, payload, n) == 0);
    usage_snapshot_t s;
    assert(usage_snapshot_decode(r.buf, r.received, &s));

    // 乱序 / 换了 transfer id / 没有开头 都丢弃。
    len = make_frame(frame, 8, 14, (uint16_t)n, payload + 14, 14);
    assert(usage_reassembler_push(&r, frame, len) == USAGE_FRAME_ERROR);
    len = make_frame(frame, 8, 0, (uint16_t)n, payload, 14);
    assert(usage_reassembler_push(&r, frame, len) == USAGE_FRAME_PARTIAL);
    len = make_frame(frame, 9, 14, (uint16_t)n, payload + 14, 14);
    assert(usage_reassembler_push(&r, frame, len) == USAGE_FRAME_ERROR);
    assert(!r.active);

    // 新的 offset=0 会放弃未完成的旧传输,重新开始。
    len = make_frame(frame, 1, 0, (uint16_t)n, payload, 100);
    assert(usage_reassembler_push(&r, frame, len) == USAGE_FRAME_PARTIAL);
    len = make_frame(frame, 2, 0, 10, payload, 10);
    assert(usage_reassembler_push(&r, frame, len) == USAGE_FRAME_COMPLETE);
    assert(r.received == 10);

    // 越界、超长、坏 magic、空数据。
    len = make_frame(frame, 3, 0, 10, payload, 11);
    assert(usage_reassembler_push(&r, frame, len) == USAGE_FRAME_ERROR);
    len = make_frame(frame, 3, 0, USAGE_FRAME_MAX_TOTAL + 1, payload, 10);
    assert(usage_reassembler_push(&r, frame, len) == USAGE_FRAME_ERROR);
    len = make_frame(frame, 3, 0, 10, payload, 10);
    frame[0] = 0;
    assert(usage_reassembler_push(&r, frame, len) == USAGE_FRAME_ERROR);
    len = make_frame(frame, 3, 0, 10, payload, 0);
    assert(usage_reassembler_push(&r, frame, len) == USAGE_FRAME_ERROR);
    assert(usage_reassembler_push(&r, frame, 3) == USAGE_FRAME_ERROR);
}

static void test_formatting(void) {
    expect_tokens(0, "0");
    expect_tokens(999, "999");
    expect_tokens(1000, "1.0K");
    expect_tokens(1049, "1.0K");
    expect_tokens(1050, "1.1K");
    expect_tokens(99949, "99.9K");
    expect_tokens(99960, "100K");
    expect_tokens(123456, "123K");
    expect_tokens(999499, "999K");
    expect_tokens(999960, "1.0M");
    expect_tokens(5012345, "5.0M");
    expect_tokens(83456789, "83.5M");
    expect_tokens(1234567890ULL, "1.2B");
    expect_tokens(999999999999999ULL, "1000T");

    char buf[USAGE_TEXT_MAX];
    // 最长输出(UTF-8 中文)也要留出结尾的 NUL。
    usage_format_duration(UINT32_MAX, buf, sizeof(buf));
    assert(strcmp(buf, "49710天6小时") == 0 && strlen(buf) < USAGE_TEXT_MAX);
    usage_format_duration(86340, buf, sizeof(buf));  assert(strcmp(buf, "23小时59分") == 0);
    usage_format_ago(UINT32_MAX, buf, sizeof(buf));  assert(strlen(buf) < USAGE_TEXT_MAX);
    usage_format_window(UINT16_MAX, buf, sizeof(buf)); assert(strcmp(buf, "65535分钟") == 0);
    usage_format_ago(0, buf, sizeof(buf));      assert(strcmp(buf, "刚刚") == 0);
    usage_format_ago(59, buf, sizeof(buf));     assert(strcmp(buf, "刚刚") == 0);
    usage_format_ago(60, buf, sizeof(buf));     assert(strcmp(buf, "1分钟前") == 0);
    usage_format_ago(7199, buf, sizeof(buf));   assert(strcmp(buf, "1小时前") == 0);
    usage_format_ago(172800, buf, sizeof(buf)); assert(strcmp(buf, "2天前") == 0);

    usage_format_duration(1, buf, sizeof(buf));      assert(strcmp(buf, "1分钟") == 0);
    usage_format_duration(2700, buf, sizeof(buf));   assert(strcmp(buf, "45分钟") == 0);
    usage_format_duration(7980, buf, sizeof(buf));   assert(strcmp(buf, "2小时13分") == 0);
    usage_format_duration(360000, buf, sizeof(buf)); assert(strcmp(buf, "4天4小时") == 0);

    usage_format_window(300, buf, sizeof(buf));   assert(strcmp(buf, "5小时") == 0);
    usage_format_window(10080, buf, sizeof(buf)); assert(strcmp(buf, "每周") == 0);
    usage_format_window(43200, buf, sizeof(buf)); assert(strcmp(buf, "30天") == 0);
    usage_format_window(90, buf, sizeof(buf));    assert(strcmp(buf, "90分钟") == 0);

    // 1764900000 = 2025-12-05 02:00 UTC(周五);UTC+8 仍是周五,UTC-5 是周四。
    assert(usage_local_weekday(1764900000u, 480) == 4);
    assert(usage_local_weekday(1764900000u, -300) == 3);
    assert(usage_local_weekday(0, 0) == 3);

    const uint32_t vals[USAGE_DAYS] = { 0, 1, 50, 100, 0, 200, 3 };
    int h[USAGE_DAYS];
    usage_bar_heights(vals, 40, h);
    assert(h[0] == 0 && h[1] == 1 && h[2] == 10 && h[3] == 20 && h[5] == 40 && h[6] == 1);
    const uint32_t zeros[USAGE_DAYS] = { 0 };
    usage_bar_heights(zeros, 40, h);
    for (unsigned i = 0; i < USAGE_DAYS; i++) assert(h[i] == 0);

    assert(usage_limit_still_valid(100, 99));
    assert(!usage_limit_still_valid(100, 100));
}

int main(void) {
    test_golden_decode();
    test_decode_rejects_bad_input();
    test_reassembly();
    test_formatting();
    printf("test_usage_proto: PASS\n");
    return 0;
}
