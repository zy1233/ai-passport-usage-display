// main/usage_ble.c —— 见 usage_ble.h。生命周期参考 demo_ble.c;本应用常驻 BLE,不做停止。
#include "usage_ble.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host/ble_gap.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#include <string.h>

static const char *TAG = "usage_ble";
static const char *DEVICE_NAME = "AI Usage Passport";

// 0.625 ms 单位:200~250 ms。电脑端扫描 10 s,足够发现;比默认快速广播省电。
#define ADV_ITVL_MIN 320
#define ADV_ITVL_MAX 400

// 7a1e0001-5c3b-4b8e-9d55-2f3c6a9e41b0 / 7a1e0002-…,NimBLE 要求小端字节序。
static const ble_uuid128_t SERVICE_UUID = BLE_UUID128_INIT(
    0xb0, 0x41, 0x9e, 0x6a, 0x3c, 0x2f, 0x55, 0x9d,
    0x8e, 0x4b, 0x3b, 0x5c, 0x01, 0x00, 0x1e, 0x7a);
static const ble_uuid128_t SNAPSHOT_UUID = BLE_UUID128_INIT(
    0xb0, 0x41, 0x9e, 0x6a, 0x3c, 0x2f, 0x55, 0x9d,
    0x8e, 0x4b, 0x3b, 0x5c, 0x02, 0x00, 0x1e, 0x7a);

static volatile usage_ble_state_t s_state;
static uint8_t s_addr_type;
static SemaphoreHandle_t s_lock;

// 以下仅在 NimBLE host 任务中访问。
static usage_reassembler_t s_rx;
static uint8_t s_write_buf[USAGE_FRAME_MAX_TOTAL];
static usage_snapshot_t s_decoded;

// 受 s_lock 保护。
static usage_snapshot_t s_latest;
static uint32_t s_latest_seq;
static int64_t s_latest_us;

static int gap_event(struct ble_gap_event *event, void *arg);

static int snapshot_access(uint16_t conn_handle, uint16_t attr_handle,
                           struct ble_gatt_access_ctxt *ctxt, void *arg) {
    (void)conn_handle;
    (void)attr_handle;
    (void)arg;
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_UNLIKELY;

    uint16_t len = 0;
    if (ble_hs_mbuf_to_flat(ctxt->om, s_write_buf, sizeof(s_write_buf), &len) != 0) {
        usage_reassembler_reset(&s_rx);
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    switch (usage_reassembler_push(&s_rx, s_write_buf, len)) {
    case USAGE_FRAME_PARTIAL:
        return 0;
    case USAGE_FRAME_ERROR:
        ESP_LOGW(TAG, "丢弃无效或乱序分片 (%u 字节)", (unsigned)len);
        return BLE_ATT_ERR_UNLIKELY;
    case USAGE_FRAME_COMPLETE:
        break;
    }
    if (!usage_snapshot_decode(s_rx.buf, s_rx.received, &s_decoded)) {
        ESP_LOGW(TAG, "快照校验失败 (%u 字节)", (unsigned)s_rx.received);
        return BLE_ATT_ERR_UNLIKELY;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    s_latest = s_decoded;
    s_latest_seq++;
    s_latest_us = esp_timer_get_time();
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "收到用量快照 #%u", (unsigned)s_latest_seq);
    return 0;
}

static const struct ble_gatt_svc_def SERVICES[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &SERVICE_UUID.u,
        .characteristics = (struct ble_gatt_chr_def[]) {
            {
                .uuid = &SNAPSHOT_UUID.u,
                .access_cb = snapshot_access,
                .flags = BLE_GATT_CHR_F_WRITE,
            },
            { 0 },
        },
    },
    { 0 },
};

static int advertise(void) {
    struct ble_hs_adv_fields fields = { 0 };
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.uuids128 = (ble_uuid128_t *)&SERVICE_UUID;
    fields.num_uuids128 = 1;
    fields.uuids128_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) return rc;

    struct ble_hs_adv_fields rsp = { 0 };
    rsp.name = (const uint8_t *)DEVICE_NAME;
    rsp.name_len = strlen(DEVICE_NAME);
    rsp.name_is_complete = 1;
    rc = ble_gap_adv_rsp_set_fields(&rsp);
    if (rc != 0) return rc;

    struct ble_gap_adv_params params = { 0 };
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    params.itvl_min = ADV_ITVL_MIN;
    params.itvl_max = ADV_ITVL_MAX;
    rc = ble_gap_adv_start(s_addr_type, NULL, BLE_HS_FOREVER, &params, gap_event, NULL);
    if (rc == 0) s_state = USAGE_BLE_ADVERTISING;
    return rc;
}

static void restart_advertising(void) {
    int rc = advertise();
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGE(TAG, "重新广播失败: %d", rc);
        s_state = USAGE_BLE_FAILED;
    }
}

static int gap_event(struct ble_gap_event *event, void *arg) {
    (void)arg;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        usage_reassembler_reset(&s_rx);
        if (event->connect.status == 0) {
            s_state = USAGE_BLE_CONNECTED;
        } else {
            restart_advertising();
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        usage_reassembler_reset(&s_rx);
        restart_advertising();
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        if (s_state != USAGE_BLE_CONNECTED) restart_advertising();
        break;
    default:
        break;
    }
    return 0;
}

static void on_reset(int reason) {
    ESP_LOGE(TAG, "NimBLE host reset: %d", reason);
    s_state = USAGE_BLE_STARTING;   // host 会自行重新同步并回调 on_sync
}

static void on_sync(void) {
    int rc = ble_hs_util_ensure_addr(0);
    if (rc == 0) rc = ble_hs_id_infer_auto(0, &s_addr_type);
    if (rc == 0) rc = advertise();
    if (rc != 0) {
        ESP_LOGE(TAG, "开始广播失败: %d", rc);
        s_state = USAGE_BLE_FAILED;
    }
}

static void host_task(void *arg) {
    (void)arg;
    nimble_port_run();   // 本应用不停止 BLE;正常情况下不会返回
    ESP_LOGE(TAG, "NimBLE host 任务意外退出");
    s_state = USAGE_BLE_FAILED;
    vTaskDelete(NULL);
}

esp_err_t usage_ble_start(void) {
    if (s_lock) return ESP_ERR_INVALID_STATE;
    s_state = USAGE_BLE_STARTING;
    usage_reassembler_reset(&s_rx);
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) {
        s_state = USAGE_BLE_FAILED;
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble_port_init 失败: %s", esp_err_to_name(err));
        s_state = USAGE_BLE_FAILED;
        return err;
    }
    ble_svc_gap_init();
    ble_svc_gatt_init();
    int rc = ble_gatts_count_cfg(SERVICES);
    if (rc == 0) rc = ble_gatts_add_svcs(SERVICES);
    if (rc == 0) rc = ble_svc_gap_device_name_set(DEVICE_NAME);
    if (rc != 0) {
        ESP_LOGE(TAG, "GATT 服务注册失败: %d", rc);
        (void)nimble_port_deinit();
        s_state = USAGE_BLE_FAILED;
        return ESP_FAIL;
    }

    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sync_cb = on_sync;
    if (xTaskCreatePinnedToCore(host_task, "nimble_host", NIMBLE_HS_STACK_SIZE, NULL,
                                configMAX_PRIORITIES - 4, NULL, NIMBLE_CORE) != pdPASS) {
        (void)nimble_port_deinit();
        s_state = USAGE_BLE_FAILED;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

usage_ble_state_t usage_ble_state(void) {
    return s_state;
}

bool usage_ble_take_snapshot(usage_snapshot_t *out, uint32_t *seq, int64_t *received_us) {
    if (!s_lock) return false;
    bool fresh = false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_latest_seq != *seq) {
        *out = s_latest;
        *seq = s_latest_seq;
        *received_us = s_latest_us;
        fresh = true;
    }
    xSemaphoreGive(s_lock);
    return fresh;
}
