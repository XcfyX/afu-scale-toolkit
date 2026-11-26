#pragma once

#include <Arduino.h>
#include <functional>

#include "app_types.h"
#include "config.h"

enum class BleConnectResult {
    Ok,
    NotFound,
    ConnectFail,
    ServiceMissing,
};

// 采集完成回调用的队列由外部注入（FreeRTOS Queue<Measurement>）
void ble_scale_begin(QueueHandle_t measurementQueue);
void ble_scale_set_identity(uint8_t heightCm, uint8_t age, uint8_t sex);

// 开始扫描（非阻塞）。只在需要时调用。
void ble_scale_scan_start();
void ble_scale_scan_stop();

// 是否有命中目标设备（含地址与 RSSI），供主循环决策
bool ble_scale_has_target();
int8_t ble_scale_target_rssi();
uint32_t ble_scale_target_age_ms(); // 首个候选出现至今的毫秒数（用于观察窗口）
void ble_scale_clear_target();

// 连接 -> 订阅 -> 下发时间/用户资料。阻塞，最长 BLE_CONNECT_TIMEOUT_MS。
BleConnectResult ble_scale_connect();

// 主动断开并进入冷却（该时长内不再连同一台）
// 测完断开用 15s 让秤休眠；空闲超时用短冷却快速重连
void ble_scale_disconnect(uint32_t cooldownMs = BLE_RECONNECT_COOLDOWN_MS);
bool ble_scale_in_cooldown();

bool ble_scale_connected();

// 最近一次收到通知的 millis()（0 表示本次连接还没收到任何帧）
uint32_t ble_scale_last_frame_ms();
