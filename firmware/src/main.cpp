#include <Arduino.h>
#include <LittleFS.h>
#include <WiFi.h>
#include <esp_random.h>
#include <math.h>
#include <time.h>

#include "app_types.h"
#include "ble_scale.h"
#include "config.h"
#include "log.h"
#include "github_sync.h"
#include "identity_matcher.h"
#include "led_button.h"
#include "storage_queue.h"

// ---------------------------------------------------------------------------
// 全局
// ---------------------------------------------------------------------------
static StatusLed led;
static BootButton button;
static StorageQueue queue;
static IdentityMatcher matcher;
static QueueHandle_t measQueue = nullptr;

static uint16_t bootId = 0;

enum AppState { ST_SCAN, ST_CONNECT, ST_COLLECT };
static AppState state = ST_SCAN;
static uint32_t collectStart = 0;

struct Pending {
    bool active = false;
    Record rec;
    uint32_t deadline = 0;
};
static Pending pending;

// 身份锁：-1 = auto，0 = owner，1 = member_b，2 = guest
static int8_t lockIdx = -1;
static uint32_t lockUntil = 0;
static const char *kLockIds[] = {"owner", "member_b", "guest"};
static const uint8_t kLockColors[3][3] = {
    {0, 90, 0},   // owner  绿
    {0, 0, 110},  // member_b 蓝
    {70, 0, 90},  // guest  紫
};

static uint32_t syncRetryAt = 0; // 只在失败后设置退避截止；成功即刻清零
static bool pendingUpload = false;

// ---------------------------------------------------------------------------
// 身份
// ---------------------------------------------------------------------------
static bool lockActive() {
    if (lockIdx < 0) return false;
    if ((int32_t)(millis() - lockUntil) >= 0) {
        lockIdx = -1;
        return false;
    }
    return true;
}

static void applyOwnerIdentity() {
    uint8_t h = 170, a = 30, s = 1; // 兜底值，同步到 profiles.json 后会被覆盖
    if (!matcher.ownerBody(h, a, s)) {
        logPrintln("[ID] owner profile not cached yet, using default 170cm/30y/male");
    }
    ble_scale_set_identity(h, a, s);
    logPrintf("[ID] handshake body: height=%u age=%u sex=%u\n", h, a, (unsigned)s);
}

static void handleButton() {
    lockIdx++;
    if (lockIdx > 2) {
        lockIdx = -1;
        lockUntil = 0;
        led.off();
        logPrintln("[BTN] identity lock -> AUTO");
        return;
    }
    lockUntil = millis() + IDENTITY_LOCK_MS;
    led.solid(kLockColors[lockIdx][0], kLockColors[lockIdx][1], kLockColors[lockIdx][2], LED_CONFIRM_MS);
    logPrintf("[BTN] identity lock -> %s (%lus)\n", kLockIds[lockIdx], (unsigned long)(IDENTITY_LOCK_MS / 1000));
}

// ---------------------------------------------------------------------------
// 落库
// ---------------------------------------------------------------------------
static void flushPending() {
    if (!pending.active) return;

    Record r = pending.rec;
    time_t now = time(nullptr);
    r.record_id = makeRecordId(clockValid() ? now : 0, millis() / 1000);

    if (!queue.append(r)) {
        logPrintln("[Q] append FAILED");
    } else {
        pendingUpload = true;
        logPrintf("[Q] queued %s user=%s weight=%.2f imp=%.0f/%.0f ts=%s\n",
                      r.record_id.c_str(), r.user_id.c_str(), r.weight_kg,
                      r.imp_1, r.imp_2, r.ts.length() ? r.ts.c_str() : "(offline)");
    }

    pending.active = false;
    pending.rec = Record();
}

static void ingest(const Measurement &m) {
    if (!m.valid) return;
    if (m.weight_kg < MIN_VALID_WEIGHT_KG) {
        logPrintf("[FLT] drop noise %.2f kg\n", m.weight_kg);
        return;
    }

    MatchResult id;
    if (lockActive()) {
        id.user_id = kLockIds[lockIdx];
        id.source = "button";
        id.confidence = "high";
    } else {
        float imp1 = (m.imp_count > 0) ? m.imp[0] : 0.0f;
        id = matcher.match(m.weight_kg, imp1);
    }

    Record r;
    bool synced = clockValid();
    r.ts_synced = synced;
    r.ts = synced ? tsToIso8601(time(nullptr)) : "";
    r.ts_source = synced ? TS_SOURCE_NTP : TS_SOURCE_ESTIMATE;
    r.millis_at = m.at_ms;
    r.boot_id = bootId;
    r.user_id = id.user_id;
    r.source = id.source;
    r.confidence = id.confidence;
    r.weight_kg = m.weight_kg;
    r.has_imp = m.imp_count > 0;
    r.imp_1 = m.imp_count > 0 ? m.imp[0] : 0.0f;
    r.imp_2 = m.imp_count > 1 ? m.imp[1] : 0.0f;
    memcpy(r.adc, m.adc, sizeof(r.adc));
    r.adc_count = m.adc_count;
    r.alg_type = m.alg_type;
    r.rssi = m.rssi;

    logPrintf("[MEAS] %.2f kg imp=%.0f/%.0f -> %s (%s/%s)\n", r.weight_kg, r.imp_1, r.imp_2,
                  r.user_id.c_str(), r.source.c_str(), r.confidence.c_str());

    if (pending.active) {
        bool sameKnown = (pending.rec.user_id == r.user_id) && r.user_id != "unassigned";
        bool bothAuto = (pending.rec.source == "auto" && r.source == "auto");
        bool close = fabsf(pending.rec.weight_kg - r.weight_kg) < MERGE_WEIGHT_DELTA_KG;

        if (sameKnown || (bothAuto && close)) {
            logPrintln("[WIN] same person within 60s -> overwrite, timer reset");
        } else {
            logPrintln("[WIN] different person -> flush previous");
            flushPending();
        }
    }

    pending.rec = r;
    pending.active = true;
    pending.deadline = millis() + SILENT_WINDOW_MS;
}

// ---------------------------------------------------------------------------
// 采集 / 同步
// ---------------------------------------------------------------------------
static void handleMeasurements() {
    if (!measQueue) return;
    Measurement m;
    while (xQueueReceive(measQueue, &m, 0) == pdTRUE) {
        ingest(m);
        // 拿到有效帧立刻断开，防抢连、也让秤尽快休眠
        ble_scale_disconnect();
        led.off();
        state = ST_SCAN;
    }
}

static void handleBle() {
    switch (state) {
    case ST_SCAN:
        if (ble_scale_in_cooldown()) return;
        ble_scale_scan_start();
        // 观察 2.5 秒，等更强的候选冒出来再连，避免连到隔壁那台秤
        if (ble_scale_has_target() && ble_scale_target_age_ms() > 2500) {
            logPrintf("[APP] target rssi=%d, connecting\n", (int)ble_scale_target_rssi());
            state = ST_CONNECT;
        }
        break;

    case ST_CONNECT: {
        led.breath(150, 150, 150, 0); // 白色呼吸：连接 + 读取中
        BleConnectResult r = ble_scale_connect();
        if (r == BleConnectResult::Ok) {
            state = ST_COLLECT;
            collectStart = millis();
            logPrintln("[APP] connected, waiting for stable weight + impedance ...");
        } else {
            led.off();
            ble_scale_disconnect();
            state = ST_SCAN;
            delay(800);
        }
        break;
    }

    case ST_COLLECT: {
        // 有帧进来就续命，只有连续 20 秒没数据才放弃
        uint32_t last = ble_scale_last_frame_ms();
        uint32_t ref = (last > collectStart) ? last : collectStart;
        if (millis() - ref > BLE_READ_TIMEOUT_MS) {
            logPrintln("[APP] collect timeout (no frame for 20s), back to scan");
            ble_scale_disconnect(3000); // 空闲超时只歇 3 秒，快速重连免得错过上秤
            led.off();
            state = ST_SCAN;
        }
        break;
    }
    }
}

static void maybeSync() {
    if (pending.active) return;
    if (state != ST_SCAN) return;
    if (!pendingUpload) return;

    // 只有失败才退避 60 分钟；成功的记录不该拖累下一条
    if ((int32_t)(millis() - syncRetryAt) < 0) return;

    ble_scale_scan_stop();
    led.breath(0, 0, 140, 0); // 联网中

    String detail;
    SyncOutcome o = github_sync(queue, matcher, bootId, detail);

    logPrintf("[SYNC] %s | %s\n", syncOutcomeName(o), detail.c_str());

    switch (o) {
    case SyncOutcome::Ok:
    case SyncOutcome::Nothing:
        syncRetryAt = 0;            // 成功：下一条记录立刻就能传
        led.solid(0, 120, 0, 2000); // 绿色长亮 2 秒
        pendingUpload = false;
        applyOwnerIdentity();
        break;
    case SyncOutcome::NoWifi:
        syncRetryAt = millis() + SYNC_RETRY_MS;
        led.blink(130, 100, 0, 2, 350, 300); // 黄色闪 2 次：记录已安全写进本地队列
        break;
    case SyncOutcome::AuthError:
        syncRetryAt = millis() + SYNC_RETRY_MS;
        led.blink(130, 0, 0, 3, 350, 300); // 红色闪 3 次
        break;
    default:
        syncRetryAt = millis() + SYNC_RETRY_MS;
        led.blink(130, 40, 0, 2, 350, 300);
        break;
    }

    state = ST_SCAN;
    ble_scale_scan_start();
}

// ---------------------------------------------------------------------------
void setup() {
    logBegin(115200);
    delay(400);

    logPrintln();
    logPrintln("==========================================");
    logPrintln(" AFU-WL-TZ-A1 -> GitHub private repo bridge");
    logPrintf(" firmware %s\n", FW_VERSION);
    logPrintf(" chip %s  psram %u bytes\n", ESP.getChipModel(), (unsigned)ESP.getPsramSize());
    logPrintln("==========================================");

    led.begin();

    // 开机自检：先来一记最大亮度白闪（确认灯是否真的存在），再走 R→G→B→白
    led.solid(255, 255, 255, 5000); delay(500);
    led.solid(80, 0, 0, 5000);      delay(200);
    led.solid(0, 80, 0, 5000);      delay(200);
    led.solid(0, 0, 80, 5000);      delay(200);
    led.solid(60, 60, 60, 5000);    delay(200);
    led.off();

    button.begin();

    // 平时射频只留 BLE，Wi-Fi 彻底关掉
    WiFi.mode(WIFI_OFF);
    WiFi.disconnect(true);

    bootId = (uint16_t)(esp_random() & 0xFFFF);

    queue.begin();
    matcher.load();

    measQueue = xQueueCreate(8, sizeof(Measurement));
    ble_scale_begin(measQueue);

    applyOwnerIdentity();

    pendingUpload = (queue.count() > 0);
    logPrintf("[APP] boot=%04X queued=%u\n", bootId, (unsigned)queue.count());

    led.blink(0, 0, 140, 1, 300, 100);
    state = ST_SCAN;
    ble_scale_scan_start();
}

void loop() {
    led.tick();

    // 待机心跳：扫描/空闲时灯是全灭的，看不出设备死活，这里每 4 秒给一次很暗的蓝闪
    static uint32_t lastAlivePulse = 0;
    if (state == ST_SCAN && !led.busy() && millis() - lastAlivePulse > 4000) {
        lastAlivePulse = millis();
        led.solid(0, 0, 16, 120);
    }

    // 心跳：确认固件真的在跑（UART0 / USB 都能看到）
    static uint32_t lastBeat = 0;
    if (millis() - lastBeat > 10000) {
        lastBeat = millis();
        logPrintf("[HB] up=%lus state=%d heap=%u psram=%u\n", (unsigned long)(millis() / 1000), (int)state,
                  (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram());
    }

    button.tick();
    if (button.consumePress()) handleButton();

    if (pending.active && (int32_t)(millis() - pending.deadline) >= 0) flushPending();

    handleMeasurements();
    maybeSync();
    handleBle();

    delay(5);
}
