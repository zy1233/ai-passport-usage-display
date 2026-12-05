// main/usage_ui.c —— 见 usage_ui.h。240x320 竖屏,四角有半径 30 的圆角遮罩,
// 内容保持在 12px 边距内。
//
// 字体:中文文字用 assets/fonts 里由 tools/gen_usage_fonts.py 生成的思源黑体子集
// (usage_cjk_14/20,含 ASCII,缺字回退到 Montserrat 以显示 LV_SYMBOL_* 图标);
// 大号数字、厂商名和模型名仍用 Montserrat。新增或修改任何中文字面量后都要重新生成字库,
// tests/test_usage_fonts.py 会检查覆盖。
#include "usage_ui.h"

#include "lvgl.h"

#include <stdio.h>

LV_FONT_DECLARE(usage_cjk_14);
LV_FONT_DECLARE(usage_cjk_20);

#define FONT_CJK      (&usage_cjk_14)
#define FONT_CJK_BIG  (&usage_cjk_20)

#define SCR_W 240

#define COLOR_BG      0x0F1115
#define COLOR_CARD    0x1A1D24
#define COLOR_TRACK   0x2A2F3A
#define COLOR_TEXT    0xECEFF4
#define COLOR_MUTED   0x8A93A6
#define COLOR_WARN    0xF2C94C

static const char *const PROVIDER_NAME[USAGE_PROVIDER_COUNT] = { "Claude", "Codex", "Gemini" };
static const char *const PROVIDER_TOOL[USAGE_PROVIDER_COUNT] = {
    "Claude Code", "Codex CLI", "Gemini / Antigravity",
};
static const uint32_t PROVIDER_COLOR[USAGE_PROVIDER_COUNT] = { 0xE07A5F, 0x3DBE8B, 0x5B8DEF };
static const char *const WEEKDAY[7] = { "一", "二", "三", "四", "五", "六", "日" };   // 0=周一

static lv_obj_t *s_scr;
static lv_obj_t *s_content;   // 换页时整体清空重建
static lv_obj_t *s_battery;
static lv_obj_t *s_footer;    // 仅总览页存在;其他页为 NULL

static lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h, uint32_t color, int radius) {
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_radius(obj, radius, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    return obj;
}

static lv_obj_t *text(lv_obj_t *parent, int x, int y, const char *str,
                      const lv_font_t *font, uint32_t color) {
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, str);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_obj_set_pos(label, x, y);
    return label;
}

// 在 [x, x+w) 内右对齐。
static lv_obj_t *text_right(lv_obj_t *parent, int x, int y, int w, const char *str,
                            const lv_font_t *font, uint32_t color) {
    lv_obj_t *label = text(parent, x, y, str, font, color);
    lv_obj_set_width(label, w);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_RIGHT, 0);
    return label;
}

static void progress(lv_obj_t *parent, int x, int y, int w, int pct, uint32_t color) {
    lv_obj_t *bar = lv_bar_create(parent);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(bar, x, y);
    lv_obj_set_size(bar, w, 6);
    lv_bar_set_range(bar, 0, 100);
    lv_bar_set_value(bar, pct, LV_ANIM_OFF);
    lv_obj_set_style_radius(bar, 3, LV_PART_MAIN);
    lv_obj_set_style_radius(bar, 3, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(bar, lv_color_hex(COLOR_TRACK), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(bar, lv_color_hex(pct >= 80 ? COLOR_WARN : color),
                              LV_PART_INDICATOR);
}

// 7 天柱状图,底边在 base_y;今天(最右)用实色,其余半透明。
static void day_bars(lv_obj_t *parent, int x, int base_y, int bar_w, int gap, int max_h,
                     const usage_provider_t *u, uint32_t color) {
    int heights[USAGE_DAYS];
    usage_bar_heights(u->daily_ktok, max_h, heights);
    for (unsigned i = 0; i < USAGE_DAYS; i++) {
        const int bx = x + (int)i * (bar_w + gap);
        box(parent, bx, base_y - 1, bar_w, 1, COLOR_TRACK, 0);   // 零值也留一条基线
        if (heights[i] > 0) {
            lv_obj_t *bar = box(parent, bx, base_y - heights[i], bar_w, heights[i], color, 1);
            if (i != USAGE_DAYS - 1) lv_obj_set_style_bg_opa(bar, LV_OPA_50, 0);
        }
    }
}

static bool provider_ready(const usage_view_t *view, int id) {
    return view->snapshot && view->snapshot->providers[id].present &&
           (view->snapshot->providers[id].flags & USAGE_FLAG_HAS_DATA);
}

// 限额百分比只在重置时刻之前可信;elapsed 为快照生成后的经过时间。
// 输出窗口长度文字(如"5小时")、重置说明(如"2小时13分后重置")与百分比;
// 已过重置时刻时 *expired 为 true,百分比不再显示。
static bool limit_info(const usage_provider_t *u, bool primary, uint32_t elapsed,
                       char win[USAGE_TEXT_MAX], char *reset, size_t reset_size,
                       int *pct, bool *expired) {
    const uint8_t flag = primary ? USAGE_FLAG_PRIMARY_LIMIT : USAGE_FLAG_SECONDARY_LIMIT;
    if (!(u->flags & flag)) return false;
    const uint32_t reset_s = primary ? u->primary_reset_s : u->secondary_reset_s;
    usage_format_window(primary ? u->primary_window_min : u->secondary_window_min,
                        win, USAGE_TEXT_MAX);
    *expired = !usage_limit_still_valid(reset_s, elapsed);
    if (*expired) {
        *pct = 0;
        snprintf(reset, reset_size, "已重置待同步");
        return true;
    }
    *pct = primary ? u->primary_used_pct : u->secondary_used_pct;
    char left[USAGE_TEXT_MAX];
    usage_format_duration(reset_s - elapsed, left, sizeof(left));
    snprintf(reset, reset_size, "%s后重置", left);
    return true;
}

static void header(const char *title, const lv_font_t *font, uint32_t color) {
    text(s_content, 26, 12, title, font, color);
    s_battery = text_right(s_content, 120, 18, 94, "", &lv_font_montserrat_14, COLOR_MUTED);
}

// ---- 总览 --------------------------------------------------------------------

static void overview_card(int id, int y, const usage_view_t *view) {
    const uint32_t color = PROVIDER_COLOR[id];
    lv_obj_t *card = box(s_content, 12, y, 216, 78, COLOR_CARD, 12);
    box(card, 0, 15, 4, 48, color, 2);
    text(card, 14, 6, PROVIDER_NAME[id], &lv_font_montserrat_14, color);

    if (!provider_ready(view, id)) {
        text(card, 14, 23, "--", &lv_font_montserrat_28, COLOR_MUTED);
        text(card, 14, 54, view->snapshot ? "电脑上未找到" : "等待同步",
             FONT_CJK, COLOR_MUTED);
        return;
    }
    const usage_provider_t *u = &view->snapshot->providers[id];
    char big[16], week[16], line[96];   // "7天 " + week + 3 个空格 + 窗口文字 + "限额 100%" 的上界
    usage_format_tokens(u->today_total, big, sizeof(big));
    lv_obj_t *value = text(card, 14, 23, big, &lv_font_montserrat_28, COLOR_TEXT);
    lv_obj_t *today = lv_label_create(card);
    lv_label_set_text(today, "今日");
    lv_obj_set_style_text_font(today, FONT_CJK, 0);
    lv_obj_set_style_text_color(today, lv_color_hex(COLOR_MUTED), 0);
    lv_obj_align_to(today, value, LV_ALIGN_OUT_RIGHT_BOTTOM, 5, -3);

    usage_format_tokens(u->week_total, week, sizeof(week));
    char win[USAGE_TEXT_MAX], reset[48];
    int pct = 0;
    bool expired = false;
    if (limit_info(u, true, view->age_s, win, reset, sizeof(reset), &pct, &expired)) {
        if (expired) {
            snprintf(line, sizeof(line), "7天 %s   %s限额已重置", week, win);
        } else {
            snprintf(line, sizeof(line), "7天 %s   %s限额 %d%%", week, win, pct);
        }
    } else {
        snprintf(line, sizeof(line), "7天 %s   %u 个会话", week, (unsigned)u->sessions_today);
    }
    text(card, 14, 54, line, FONT_CJK, COLOR_MUTED);
    day_bars(card, 146, 46, 6, 3, 34, u, color);
}

static void footer_text(const usage_view_t *view, char *out, size_t size, uint32_t *color) {
    *color = COLOR_MUTED;
    if (view->link == USAGE_BLE_FAILED) {
        snprintf(out, size, LV_SYMBOL_WARNING " 蓝牙异常");
        *color = COLOR_WARN;
        return;
    }
    if (view->link == USAGE_BLE_CONNECTED) {
        snprintf(out, size, LV_SYMBOL_BLUETOOTH " 正在接收...");
        return;
    }
    if (!view->snapshot) {
        snprintf(out, size, LV_SYMBOL_BLUETOOTH " 请运行 ai_usage_feeder");
        return;
    }
    char ago[USAGE_TEXT_MAX];
    usage_format_ago(view->age_s, ago, sizeof(ago));
    snprintf(out, size, LV_SYMBOL_REFRESH " %s同步", ago);
    if (view->age_s >= 2u * 3600u) *color = COLOR_WARN;   // 电脑端可能已停止
}

static void render_overview(const usage_view_t *view) {
    header("AI 用量", FONT_CJK_BIG, COLOR_TEXT);
    for (int id = 0; id < (int)USAGE_PROVIDER_COUNT; id++) {
        overview_card(id, 44 + id * 82, view);
    }
    s_footer = lv_label_create(s_content);
    lv_obj_set_width(s_footer, SCR_W);
    lv_obj_set_pos(s_footer, 0, 291);
    lv_obj_set_style_text_align(s_footer, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_footer, FONT_CJK, 0);
}

// ---- 详情 --------------------------------------------------------------------

static void page_dots(usage_page_t page) {
    const int count = (int)USAGE_PAGE_COUNT;
    const int x0 = (SCR_W - (count * 6 + (count - 1) * 6)) / 2;
    for (int i = 0; i < count; i++) {
        box(s_content, x0 + i * 12, 304, 6, 6, i == (int)page ? COLOR_TEXT : COLOR_TRACK, 3);
    }
}

static void render_detail(usage_page_t page, const usage_view_t *view) {
    const int id = usage_nav_provider(page);
    const uint32_t color = PROVIDER_COLOR[id];
    header(PROVIDER_NAME[id], &lv_font_montserrat_20, color);
    page_dots(page);

    if (!provider_ready(view, id)) {
        text(s_content, 20, 70, "--", &lv_font_montserrat_28, COLOR_MUTED);
        char msg[96];
        if (view->snapshot) {
            snprintf(msg, sizeof(msg), "电脑上没有找到\n%s 的记录。", PROVIDER_TOOL[id]);
        } else {
            snprintf(msg, sizeof(msg), "等待电脑发送\n用量数据。");
        }
        text(s_content, 20, 110, msg, FONT_CJK, COLOR_MUTED);
        return;
    }

    const usage_provider_t *u = &view->snapshot->providers[id];
    char buf[48], a[16], b[16];

    text(s_content, 20, 42, "今日", FONT_CJK, COLOR_MUTED);
    usage_format_tokens(u->today_total, buf, sizeof(buf));
    text(s_content, 20, 61, buf, &lv_font_montserrat_28, COLOR_TEXT);
    snprintf(buf, sizeof(buf), "%u 个会话", (unsigned)u->sessions_today);
    text_right(s_content, 110, 70, 110, buf, FONT_CJK, COLOR_MUTED);

    usage_format_tokens(u->today_input, a, sizeof(a));
    usage_format_tokens(u->today_output, b, sizeof(b));
    snprintf(buf, sizeof(buf), "输入 %s", a);
    text(s_content, 20, 96, buf, FONT_CJK, COLOR_TEXT);
    snprintf(buf, sizeof(buf), "输出 %s", b);
    text(s_content, 124, 96, buf, FONT_CJK, COLOR_TEXT);
    if (u->model[0]) text(s_content, 20, 120, u->model, &lv_font_montserrat_12, COLOR_MUTED);

    // 7 天柱状图:7 x 18px + 6 x 11px = 192px,居中。
    usage_format_tokens(u->week_total, a, sizeof(a));
    snprintf(buf, sizeof(buf), "近 7 天  %s", a);
    text(s_content, 20, 138, buf, FONT_CJK, COLOR_MUTED);
    day_bars(s_content, 24, 212, 18, 11, 50, u, color);
    const int today_wd = usage_local_weekday(view->snapshot->generated_unix,
                                             view->snapshot->utc_offset_min);
    for (int i = 0; i < (int)USAGE_DAYS; i++) {
        const int wd = (today_wd - ((int)USAGE_DAYS - 1 - i) + 14) % 7;
        lv_obj_t *label = text(s_content, 24 + i * 29, 214, WEEKDAY[wd], FONT_CJK,
                               i == (int)USAGE_DAYS - 1 ? color : COLOR_MUTED);
        lv_obj_set_width(label, 18);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    }

    // 限额:只显示 CLI 自己在本机记录的快照(目前只有 Codex 会写)。
    int y = 238;
    bool any_limit = false;
    for (int primary = 1; primary >= 0; primary--) {
        char win[USAGE_TEXT_MAX], label[48], reset[48];
        int pct = 0;
        bool expired = false;
        if (!limit_info(u, primary, view->age_s, win, reset, sizeof(reset), &pct, &expired)) {
            continue;
        }
        any_limit = true;
        if (expired) {
            snprintf(label, sizeof(label), "%s --", win);
        } else {
            snprintf(label, sizeof(label), "%s %d%%", win, pct);
        }
        text(s_content, 20, y, label, FONT_CJK, COLOR_TEXT);
        text_right(s_content, 100, y, 120, reset, FONT_CJK, COLOR_MUTED);
        progress(s_content, 20, y + 21, 200, pct, color);
        y += 31;
    }
    if (!any_limit) {
        text(s_content, 20, 244, id == USAGE_PROVIDER_CODEX
                 ? "Codex CLI 近期没有\n限额记录。"
                 : "本地记录中没有\n套餐限额。",
             FONT_CJK, COLOR_MUTED);
    }
}

// ---- 公共接口 ----------------------------------------------------------------

void usage_ui_create(void) {
    s_scr = lv_obj_create(NULL);
    lv_obj_remove_flag(s_scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s_scr, lv_color_hex(COLOR_BG), 0);
    lv_obj_set_style_bg_opa(s_scr, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_scr, 0, 0);
    lv_obj_set_style_pad_all(s_scr, 0, 0);

    s_content = lv_obj_create(s_scr);
    lv_obj_remove_flag(s_content, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(s_content, 0, 0);
    lv_obj_set_size(s_content, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_opa(s_content, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_content, 0, 0);
    lv_obj_set_style_pad_all(s_content, 0, 0);
    lv_obj_set_style_radius(s_content, 0, 0);
    lv_screen_load(s_scr);
}

void usage_ui_render(usage_page_t page, const usage_view_t *view) {
    lv_obj_clean(s_content);
    s_footer = NULL;
    s_battery = NULL;
    if (page == USAGE_PAGE_OVERVIEW) {
        render_overview(view);
    } else {
        render_detail(page, view);
    }
    usage_ui_update_status(view);
}

void usage_ui_update_status(const usage_view_t *view) {
    if (s_battery) {
        if (view->battery_pct < 0) {
            lv_label_set_text(s_battery, "");
        } else {
            const int p = view->battery_pct;
            const char *icon = p >= 80 ? LV_SYMBOL_BATTERY_FULL
                             : p >= 55 ? LV_SYMBOL_BATTERY_3
                             : p >= 30 ? LV_SYMBOL_BATTERY_2
                             : p >= 10 ? LV_SYMBOL_BATTERY_1
                                       : LV_SYMBOL_BATTERY_EMPTY;
            char buf[24];
            snprintf(buf, sizeof(buf), "%s %d%%", icon, p);
            lv_label_set_text(s_battery, buf);
        }
    }
    if (s_footer) {
        char buf[64];
        uint32_t color;
        footer_text(view, buf, sizeof(buf), &color);
        lv_label_set_text(s_footer, buf);
        lv_obj_set_style_text_color(s_footer, lv_color_hex(color), 0);
    }
}
