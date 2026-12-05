// main/usage_ui.h —— AI 用量看板的 LVGL 页面(总览 + 三家详情)。
// 所有函数都必须在持有 bsp_lvgl_lock() 时调用。
#pragma once

#include "usage_ble.h"
#include "usage_nav.h"
#include "usage_proto.h"

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    const usage_snapshot_t *snapshot;  // 尚未收到时为 NULL
    uint32_t age_s;                    // 距收到快照的秒数
    usage_ble_state_t link;
    int battery_pct;                   // -1 = 不可用
} usage_view_t;

// 创建并载入唯一的屏幕。
void usage_ui_create(void);
// 按页面重建内容(换页、收到新快照、每分钟刷新倒计时时调用)。
void usage_ui_render(usage_page_t page, const usage_view_t *view);
// 只刷新页脚状态与电量(每秒调用,开销小)。
void usage_ui_update_status(const usage_view_t *view);
