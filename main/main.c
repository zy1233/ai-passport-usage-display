// main/main.c —— AI 用量看板:在 AI Passport 上查看 Claude Code / Codex CLI / Gemini CLI
// 的本机用量概览。
//
// 数据流:电脑端 tools/ai_usage_feeder 只读取三个官方 CLI 在本机写下的会话日志,汇总成
// 聚合数字,通过 BLE 写入本设备(usage_ble.c)。设备不保存任何账号凭据,不访问任何 AI 服务。
//
// 按键(详见 usage_nav.h):UP/DOWN 翻页,OK 回总览,OK 长按关屏;暗屏时任意键点亮。
#include "bsp_battery.h"
#include "bsp_button.h"
#include "bsp_display.h"
#include "bsp_i2c.h"
#include "bsp_pins.h"
#include "key_guard.h"
#include "usage_ble.h"
#include "usage_nav.h"
#include "usage_ui.h"

#include "esp_log.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs_flash.h"

static const char *TAG = "ai_usage";

#define INPUT_QUEUE_DEPTH     8
#define TICK_MS               1000
#define BATTERY_PERIOD_MS     (30 * 1000)
#define REDRAW_PERIOD_MS      (60 * 1000)   // 倒计时与"x 分钟前"按分钟刷新
#define KEY_GUARD_MAX_US      (10LL * 1000 * 1000)

typedef struct {
    bsp_btn_t btn;
    bsp_btn_ev_t event;
} input_event_t;

static QueueHandle_t s_input_queue;
static volatile bool s_input_ready;
static key_guard_t s_key_guard;

// 以下只在 app_task 中访问。
static usage_nav_t s_nav;
static usage_snapshot_t s_snapshot;
static bool s_have_snapshot;
static uint32_t s_snapshot_seq;
static int64_t s_snapshot_us;
static int s_battery = -1;
static bool s_battery_ok;

static int64_t now_ms(void) {
    return esp_timer_get_time() / 1000;
}

static usage_view_t current_view(void) {
    usage_view_t view = {
        .snapshot = s_have_snapshot ? &s_snapshot : NULL,
        .age_s = s_have_snapshot
                     ? (uint32_t)((esp_timer_get_time() - s_snapshot_us) / 1000000)
                     : 0,
        .link = usage_ble_state(),
        .battery_pct = s_battery,
    };
    return view;
}

static void redraw(bool full) {
    if (s_nav.screen == USAGE_SCREEN_OFF) return;   // 关屏时不必刷新,点亮时会整页重绘
    const usage_view_t view = current_view();
    if (!bsp_lvgl_lock(500)) return;
    if (full) {
        usage_ui_render(s_nav.page, &view);
    } else {
        usage_ui_update_status(&view);
    }
    bsp_lvgl_unlock();
}

static void apply_nav(usage_nav_result_t r) {
    if (r.screen_changed) bsp_display_backlight(usage_nav_backlight(&s_nav));
    if (r.page_changed || (r.screen_changed && s_nav.screen == USAGE_SCREEN_ON)) redraw(true);
}

static bool map_key(const input_event_t *in, usage_key_t *key, usage_key_event_t *ev) {
    switch (in->btn) {
    case BSP_BTN_UP:   *key = USAGE_KEY_UP; break;
    case BSP_BTN_DOWN: *key = USAGE_KEY_DOWN; break;
    case BSP_BTN_OK:   *key = USAGE_KEY_OK; break;
    default:           return false;
    }
    // 只有单击/双击/长按表示用户意图;按下与抬起不处理。
    switch (in->event) {
    case BSP_BTN_CLICK:  *ev = USAGE_KEY_CLICK; return true;
    case BSP_BTN_DOUBLE: *ev = USAGE_KEY_DOUBLE; return true;
    case BSP_BTN_LONG:   *ev = USAGE_KEY_LONG; return true;
    default:             return false;
    }
}

static void app_task(void *arg) {
    (void)arg;
    int64_t last_battery = -BATTERY_PERIOD_MS;
    int64_t last_redraw = now_ms();
    for (;;) {
        input_event_t in;
        if (xQueueReceive(s_input_queue, &in, pdMS_TO_TICKS(TICK_MS)) == pdTRUE) {
            usage_key_t key;
            usage_key_event_t ev;
            if (map_key(&in, &key, &ev)) apply_nav(usage_nav_key(&s_nav, key, ev, now_ms()));
        }

        const int64_t t = now_ms();
        bool full = false;
        if (s_battery_ok && t - last_battery >= BATTERY_PERIOD_MS) {
            last_battery = t;
            s_battery = bsp_battery_soc();
        }
        if (usage_ble_take_snapshot(&s_snapshot, &s_snapshot_seq, &s_snapshot_us)) {
            s_have_snapshot = true;
            full = true;
        }
        if (t - last_redraw >= REDRAW_PERIOD_MS) full = true;
        if (full) last_redraw = t;
        apply_nav(usage_nav_tick(&s_nav, t));
        redraw(full);
    }
}

// 按键回调运行在共享的 esp_timer 任务里:只入队,立即返回。
static void on_key(bsp_btn_t btn, bsp_btn_ev_t ev, void *user) {
    (void)user;
    // 先消费唤醒守卫再检查就绪:松手事件可能早于就绪到达,丢掉它会让守卫吞掉下一次按键。
    const bool was_armed = s_key_guard.armed;
    if (key_guard_consume(&s_key_guard, ev == BSP_BTN_RELEASE, esp_timer_get_time())) {
        if (was_armed && !s_key_guard.armed) ESP_LOGI(TAG, "唤醒键已松手,按键恢复响应");
        return;
    }
    if (!s_input_ready || !s_input_queue) return;
    const input_event_t input = { .btn = btn, .event = ev };
    (void)xQueueSend(s_input_queue, &input, 0);
}

void app_main(void) {
    ESP_LOGI(TAG, "AI Usage 看板启动");
    const uint32_t wake_causes = esp_sleep_get_wakeup_causes();
    if (wake_causes & (1u << ESP_SLEEP_WAKEUP_GPIO)) {
        key_guard_arm(&s_key_guard, esp_timer_get_time(), KEY_GUARD_MAX_US);
    }

    bsp_i2c_init();
    if (bsp_display_init() != ESP_OK || !bsp_lvgl_init()) {
        ESP_LOGE(TAG, "显示/LVGL 初始化失败 (MOSI=%d SCLK=%d CS=%d DC=%d BL=%d)",
                 BSP_LCD_MOSI, BSP_LCD_SCLK, BSP_LCD_CS, BSP_LCD_DC, BSP_LCD_BL);
        return;
    }

    // BLE 控制器用 NVS 保存 RF 校准;失败时不擦除分区(可能有用户数据),仍尝试启动 BLE。
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) ESP_LOGW(TAG, "NVS 初始化失败: %s;未自动擦除", esp_err_to_name(err));

    s_battery_ok = bsp_battery_init() == ESP_OK;
    if (!s_battery_ok) ESP_LOGW(TAG, "电量计不可用,右上角不显示电量");

    usage_nav_init(&s_nav, now_ms());
    if (bsp_lvgl_lock(1000)) {
        usage_ui_create();
        const usage_view_t view = current_view();
        usage_ui_render(s_nav.page, &view);
        bsp_lvgl_unlock();
    }
    bsp_display_backlight(usage_nav_backlight(&s_nav));

    s_input_queue = xQueueCreate(INPUT_QUEUE_DEPTH, sizeof(input_event_t));
    if (!s_input_queue ||
        xTaskCreate(app_task, "ai_usage", 4096, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "应用任务创建失败");
        return;
    }

    err = bsp_button_init(on_key, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "按键初始化失败: %s", esp_err_to_name(err));
    } else if (s_key_guard.armed) {
        // 唤醒键可能在按键驱动启动前就已松手(不会再有 release 事件),按实际电平撤防。
        key_guard_sync_released(&s_key_guard,
                                bsp_button_read_mv() >= BSP_BTN_MV_RELEASED_MIN);
    }
    s_input_ready = true;

    err = usage_ble_start();
    if (err != ESP_OK) ESP_LOGE(TAG, "BLE 启动失败: %s", esp_err_to_name(err));
    ESP_LOGI(TAG, "就绪:等待电脑端 ai_usage_feeder 写入用量快照");
}
