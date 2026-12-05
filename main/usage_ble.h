// main/usage_ble.h —— 接收电脑端用量快照的 NimBLE GATT 外设。
//
// 服务 7a1e0001-5c3b-4b8e-9d55-2f3c6a9e41b0,特征 7a1e0002-…(仅 Write)。
// 电脑端 tools/ai_usage_feeder 按 usage_proto.h 的分片格式写入完整快照。
// 设备只做被动显示:不存储、不转发、不联网;快照只含聚合数字和模型名。
#pragma once

#include "esp_err.h"
#include "usage_proto.h"

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    USAGE_BLE_OFF = 0,
    USAGE_BLE_STARTING,
    USAGE_BLE_ADVERTISING,
    USAGE_BLE_CONNECTED,
    USAGE_BLE_FAILED,
} usage_ble_state_t;

// 初始化 NimBLE 并开始广播。只调用一次;失败时状态为 USAGE_BLE_FAILED。
esp_err_t usage_ble_start(void);
usage_ble_state_t usage_ble_state(void);

// 若有比 *seq 更新的快照则复制到 out、更新 *seq 和 *received_us(esp_timer 时间),
// 返回 true。任意任务可调用。
bool usage_ble_take_snapshot(usage_snapshot_t *out, uint32_t *seq, int64_t *received_us);
