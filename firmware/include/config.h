#pragma once

#include <Arduino.h>

// ---------------------------------------------------------------------------
// 固件版本
// ---------------------------------------------------------------------------
#define FW_VERSION "1.0.0"

// ---------------------------------------------------------------------------
// 板载硬件
// ---------------------------------------------------------------------------
// 板载 WS2812：ESP32-S3-DevKitC-1 v1.0/v1.1 官方板为 GPIO48；
// 部分批次（尤其是第三方面板）用的是 GPIO38，若灯不亮改这里。
#ifndef RGB_LED_PIN
#define RGB_LED_PIN 48
#endif

// 板载 BOOT 键（上电时被 strapping 使用，运行期可当普通按键）
#define BOOT_BUTTON_PIN 0

// ---------------------------------------------------------------------------
// 沃莱体脂秤（AFU-WL-TZ-A1）BLE 常量
//   来源：github.com/Mzdyl/ant-afu-welland-scale（cli.py / advertising.py）
// ---------------------------------------------------------------------------
#define SCALE_NAME_PREFIX "AFU-WL"
#define SCALE_SERVICE_UUID "0000ffb0-0000-1000-8000-00805f9b34fb"
#define SCALE_WRITE_UUID "0000ffb1-0000-1000-8000-00805f9b34fb"
#define SCALE_NOTIFY_UUID "0000ffb2-0000-1000-8000-00805f9b34fb"

// 协议里的 device_type = subtype | 0x20（subtype 固定 7，connect 模式）
#define SCALE_DEVICE_TYPE_DEFAULT 0x27

// ---------------------------------------------------------------------------
// 时序参数
// ---------------------------------------------------------------------------
static const uint32_t BLE_READ_TIMEOUT_MS = 20000;      // 单次采集超时
static const uint32_t BLE_CONNECT_TIMEOUT_MS = 12000;   // 连接超时
static const uint32_t BLE_RECONNECT_COOLDOWN_MS = 15000; // 断开后同一台秤冷却
static const uint32_t SILENT_WINDOW_MS = 60000;         // 60 秒静默合并窗口
static const uint32_t SYNC_RETRY_MS = 60UL * 60UL * 1000UL; // 同步失败 60 分钟后重试
static const uint32_t IDENTITY_LOCK_MS = 60000;         // 按键身份锁 60 秒
static const uint32_t BUTTON_DEBOUNCE_MS = 50;
static const uint32_t LED_CONFIRM_MS = 5000;            // 身份颜色提示 5 秒
static const uint32_t WIFI_CONNECT_TIMEOUT_MS = 15000;
static const uint32_t NTP_WAIT_TIMEOUT_MS = 8000;

// ---------------------------------------------------------------------------
// 业务阈值
// ---------------------------------------------------------------------------
static const float MIN_VALID_WEIGHT_KG = 35.0f; // 低于此值视为抱物/宠物/误触
static const float MERGE_WEIGHT_DELTA_KG = 1.5f; // 静默窗口内视为同一人的体重差

// 只连信号强于该值的秤：附近可能有多台同名 AFU-WL，太弱的直接忽略
static const int8_t MIN_TARGET_RSSI = -70;

// ---------------------------------------------------------------------------
// 本地文件
// ---------------------------------------------------------------------------
#define QUEUE_PATH "/queue.jsonl"
#define PROFILES_CACHE_PATH "/profiles_cache.json"

// ---------------------------------------------------------------------------
// 仓库约定
// ---------------------------------------------------------------------------
#define RECORDS_DIR "records"
#define PROFILES_FILE "profiles.json"
#define GH_API_BASE "https://api.github.com"
