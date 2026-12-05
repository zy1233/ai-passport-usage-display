// main/usage_nav.h —— 用量看板的页面导航与屏幕亮度状态机(纯逻辑,便于 host 测试)。
//
// 按键:
//   UP / DOWN 单击   上一页 / 下一页(循环:总览 -> Claude -> Codex -> Gemini)
//   UP / DOWN 双击   连跳两页(按键驱动会把快速连按合并成双击)
//   OK 单击          回到总览
//   OK 长按          关屏;关屏或调暗时任意键只负责点亮,不翻页
// 无操作 USAGE_DIM_AFTER_MS 后调暗,USAGE_OFF_AFTER_MS 后关屏。收到新数据不点亮屏幕。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define USAGE_DIM_AFTER_MS  (60 * 1000)
#define USAGE_OFF_AFTER_MS  (10 * 60 * 1000)
#define USAGE_BACKLIGHT_ON  100
#define USAGE_BACKLIGHT_DIM 15

typedef enum {
    USAGE_PAGE_OVERVIEW = 0,
    USAGE_PAGE_CLAUDE,
    USAGE_PAGE_CODEX,
    USAGE_PAGE_GEMINI,
    USAGE_PAGE_COUNT,
} usage_page_t;

typedef enum {
    USAGE_SCREEN_ON = 0,
    USAGE_SCREEN_DIM,
    USAGE_SCREEN_OFF,
} usage_screen_t;

typedef enum {
    USAGE_KEY_UP = 0,
    USAGE_KEY_DOWN,
    USAGE_KEY_OK,
} usage_key_t;

typedef enum {
    USAGE_KEY_CLICK = 0,
    USAGE_KEY_DOUBLE,
    USAGE_KEY_LONG,
} usage_key_event_t;

typedef struct {
    usage_page_t page;
    usage_screen_t screen;
    int64_t last_activity_ms;
} usage_nav_t;

typedef struct {
    bool page_changed;
    bool screen_changed;
} usage_nav_result_t;

void usage_nav_init(usage_nav_t *nav, int64_t now_ms);
usage_nav_result_t usage_nav_key(usage_nav_t *nav, usage_key_t key,
                                 usage_key_event_t event, int64_t now_ms);
usage_nav_result_t usage_nav_tick(usage_nav_t *nav, int64_t now_ms);
uint8_t usage_nav_backlight(const usage_nav_t *nav);
// 页面对应的 provider 下标(usage_provider_id_t);总览返回 -1。
int usage_nav_provider(usage_page_t page);
