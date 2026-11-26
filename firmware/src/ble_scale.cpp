#include "ble_scale.h"

#include <NimBLEDevice.h>
#include <time.h>

#include "config.h"
#include "log.h"
#include "scale_protocol.h"

static QueueHandle_t s_queue = nullptr;

static NimBLEClient *s_client = nullptr;
static NimBLERemoteCharacteristic *s_notifyChr = nullptr;
static NimBLERemoteCharacteristic *s_writeChr = nullptr;

static volatile bool s_scanning = false;
static volatile bool s_found = false;
static volatile uint32_t s_foundAt = 0;
static volatile bool s_connected = false;
static NimBLEAddress s_targetAddr;
static int8_t s_targetRssi = -127;

static NimBLEAddress s_coolAddr;
static bool s_coolValid = false;
static uint32_t s_coolUntil = 0;

static uint8_t s_height = 174;
static uint8_t s_age = 22;
static uint8_t s_sex = 1;

static WeightSample s_lastWeight = {};
static bool s_haveStable = false;
static volatile uint32_t s_lastFrameMs = 0;
static uint16_t s_rawSeen = 0;

static void dumpHex(const uint8_t *d, size_t n) {
    char buf[48];
    size_t k = 0;
    for (size_t i = 0; i < n && k + 3 < sizeof(buf); ++i) {
        snprintf(buf + k, 3, "%02X", d[i]);
        k += 2;
    }
    buf[k] = 0;
    logPrintf("[RAW] %uB %s\n", (unsigned)n, buf);
}

// ---------------------------------------------------------------------------
// 编译时间兜底（拿到 NTP 之前写握手帧用，避免给秤写 1970 年）
// ---------------------------------------------------------------------------
static uint32_t build_epoch() {
    static uint32_t cached = 0;
    if (cached) return cached;

    static const char *months = "JanFebMarAprMayJunJulAugSepOctNovDec";
    char mon[8] = {0};
    int day = 1, year = 2024, hh = 0, mm = 0, ss = 0;
    sscanf(__DATE__, "%7s %d %d", mon, &day, &year);
    sscanf(__TIME__, "%d:%d:%d", &hh, &mm, &ss);

    int m = 0;
    const char *p = strstr(months, mon);
    if (p) m = (int)(p - months) / 3;

    struct tm t = {};
    t.tm_year = year - 1900;
    t.tm_mon = m;
    t.tm_mday = day;
    t.tm_hour = hh;
    t.tm_min = mm;
    t.tm_sec = ss;
    t.tm_isdst = 0;
    cached = (uint32_t)mktime(&t);
    return cached;
}

static uint32_t handshake_epoch() {
    time_t now = time(nullptr);
    if (now > 1700000000) return (uint32_t)now;
    return build_epoch() + (uint32_t)(millis() / 1000);
}

// ---------------------------------------------------------------------------
// 扫描回调（NimBLE-Arduino 2.x：NimBLEScanCallbacks）
// ---------------------------------------------------------------------------
class ScaleScanCallbacks : public NimBLEScanCallbacks {
public:
    void onResult(const NimBLEAdvertisedDevice *dev) override {
        if (dev == nullptr) return;
        std::string name;
        if (dev->haveName()) name = dev->getName();
        if (name.rfind(SCALE_NAME_PREFIX, 0) != 0) return;

        if (s_coolValid && (int32_t)(s_coolUntil - millis()) > 0) {
            if (dev->getAddress() == s_coolAddr) return; // 冷却期内不连同一台
        }

        int8_t rssi = (int8_t)dev->getRSSI();
        if (rssi < MIN_TARGET_RSSI) return; // 太弱，基本是隔壁的秤

        // 附近可能有多台同名秤：留 2.5 秒观察窗口，取信号最强的那台
        if (s_found && rssi <= s_targetRssi) return;

        s_targetAddr = dev->getAddress();
        s_targetRssi = rssi;
        s_found = true;
        s_foundAt = millis();
        logPrintf("[SCAN] candidate %s rssi=%d (best so far)\n", s_targetAddr.toString().c_str(), (int)rssi);
    }
};

static ScaleScanCallbacks s_scanCb;

// ---------------------------------------------------------------------------
// Notify 回调：解析 -> 组一次完整测量 -> 投递队列
// ---------------------------------------------------------------------------
static void on_notify(NimBLERemoteCharacteristic *, uint8_t *data, size_t len, bool) {
    s_lastFrameMs = millis();

    if (len < 20) return;

    ScaleFrame f;
    if (!scale_parse_frame(data, len, f)) {
        if (s_rawSeen < 5) {
            s_rawSeen++;
            logPrintf("[RAW] rejected: ");
            dumpHex(data, len);
        }
        return;
    }

    // 只给体重包 / 阻抗包打原始帧，历史包不占额度
    if ((f.type == 0xD5 || f.type == 0xD6) && s_rawSeen < 60) {
        s_rawSeen++;
        dumpHex(data, len);
    }

    if (f.type == 0xD5) {
        WeightSample w;
        if (!scale_decode_weight(f, w)) return;
        s_lastWeight = w;
        if (w.stable && w.weight_kg >= MIN_VALID_WEIGHT_KG) s_haveStable = true;
        logPrintf("[W] %.2f kg stable=%d grams=%u div=%u\n", w.weight_kg, (int)w.stable, w.grams, w.kg_division);
        return;
    }

    if (f.type != 0xD6) return;

    AdcSample a;
    if (!scale_decode_adc(f, a)) return;

    float weight = a.has_weight ? a.weight.weight_kg : s_lastWeight.weight_kg;
    bool stable = (a.has_weight && a.weight.stable) || s_haveStable;

    uint8_t good = 0;
    for (uint8_t i = 0; i < a.imp_count; ++i) {
        if (a.imp[i] >= 100.0f && a.imp[i] <= 3000.0f) good++;
    }

    logPrintf("[BLE] ADC count=%u imp=", a.count);
    for (uint8_t i = 0; i < a.imp_count; ++i) logPrintf("%.1f ", a.imp[i]);
    logPrintf("weight=%.2f stable=%d\n", weight, (int)stable);

    if (!stable || good == 0) return;
    if (weight < MIN_VALID_WEIGHT_KG) return;

    Measurement m = {};
    m.valid = true;
    m.weight_kg = weight;
    m.grams = a.has_weight ? a.weight.grams : s_lastWeight.grams;
    m.stable = true;
    m.adc_count = a.count;
    memcpy(m.adc, a.raw, sizeof(m.adc));
    m.imp_count = a.imp_count;
    memcpy(m.imp, a.imp, sizeof(m.imp));
    m.alg_type = a.alg_type;
    m.rssi = s_targetRssi;
    m.at_ms = millis();

    if (s_queue) xQueueSend(s_queue, &m, 0);
}

// ---------------------------------------------------------------------------
// 对外接口
// ---------------------------------------------------------------------------
void ble_scale_begin(QueueHandle_t measurementQueue) {
    s_queue = measurementQueue;
    NimBLEDevice::init("AFU-Bridge");
    NimBLEDevice::setPower(ESP_PWR_LVL_P9);

    NimBLEScan *scan = NimBLEDevice::getScan();
    scan->setScanCallbacks(&s_scanCb, false);
    scan->setActiveScan(true);
    scan->setInterval(80);
    scan->setWindow(60);
}

void ble_scale_set_identity(uint8_t heightCm, uint8_t age, uint8_t sex) {
    s_height = heightCm;
    s_age = age;
    s_sex = sex;
}

void ble_scale_scan_start() {
    if (s_scanning) return;
    NimBLEScan *scan = NimBLEDevice::getScan();
    if (scan->isScanning()) {
        s_scanning = true;
        return;
    }
    scan->clearResults();
    scan->start(0, false); // 0 = 一直扫，直到我们手动 stop
    s_scanning = true;
}

void ble_scale_scan_stop() {
    NimBLEScan *scan = NimBLEDevice::getScan();
    if (scan->isScanning()) scan->stop();
    s_scanning = false;
}

bool ble_scale_has_target() { return s_found; }
int8_t ble_scale_target_rssi() { return s_targetRssi; }
uint32_t ble_scale_target_age_ms() { return s_found ? (millis() - s_foundAt) : 0; }
void ble_scale_clear_target() { s_found = false; }

bool ble_scale_connected() { return s_connected; }

uint32_t ble_scale_last_frame_ms() { return s_lastFrameMs; }

BleConnectResult ble_scale_connect() {
    ble_scale_scan_stop();
    delay(60);

    if (!s_client) {
        s_client = NimBLEDevice::createClient();
        s_client->setConnectTimeout(BLE_CONNECT_TIMEOUT_MS);
    }

    logPrintf("[BLE] connecting %s ...\n", s_targetAddr.toString().c_str());
    if (!s_client->connect(s_targetAddr)) {
        logPrintln("[BLE] connect failed");
        return BleConnectResult::ConnectFail;
    }
    s_connected = true;

    NimBLERemoteService *svc = s_client->getService(NimBLEUUID(SCALE_SERVICE_UUID));
    if (!svc) {
        delay(300);
        svc = s_client->getService(NimBLEUUID(SCALE_SERVICE_UUID));
    }
    if (!svc) {
        logPrintln("[BLE] service FFB0 missing");
        ble_scale_disconnect();
        return BleConnectResult::ServiceMissing;
    }

    s_notifyChr = svc->getCharacteristic(NimBLEUUID(SCALE_NOTIFY_UUID));
    s_writeChr = svc->getCharacteristic(NimBLEUUID(SCALE_WRITE_UUID));
    if (!s_notifyChr) {
        logPrintln("[BLE] notify FFB2 missing");
        ble_scale_disconnect();
        return BleConnectResult::ServiceMissing;
    }

    if (!s_notifyChr->subscribe(true, on_notify)) {
        logPrintln("[BLE] subscribe failed");
        ble_scale_disconnect();
        return BleConnectResult::ServiceMissing;
    }
    logPrintln("[BLE] notify subscribed (FFB2)");

    s_lastWeight = {};
    s_haveStable = false;
    s_lastFrameMs = millis();
    s_rawSeen = 0;

    // 关键：下发「时间 + 用户资料」帧，否则秤不会做阻抗测量
    if (s_writeChr) {
        uint8_t frame[20];
        int32_t tz = 8 * 3600; // CST-8
        size_t n = scale_build_profile_frame(frame, sizeof(frame), SCALE_DEVICE_TYPE_DEFAULT,
                                             handshake_epoch(), tz, s_height, s_age, s_sex, 0);
        if (n) {
            s_writeChr->writeValue(frame, n, false);
            logPrintf("[BLE] profile frame sent: ");
            for (size_t i = 0; i < n; ++i) logPrintf("%02X", frame[i]);
            logPrintln();
        }
    } else {
        logPrintln("[BLE] write FFB1 missing, skip profile handshake");
    }

    return BleConnectResult::Ok;
}

void ble_scale_disconnect(uint32_t cooldownMs) {
    if (s_client && s_client->isConnected()) {
        if (s_notifyChr) s_notifyChr->unsubscribe();
        s_client->disconnect();
    }
    s_connected = false;
    s_notifyChr = nullptr;
    s_writeChr = nullptr;

    s_coolAddr = s_targetAddr;
    s_coolValid = true;
    s_coolUntil = millis() + cooldownMs;
    s_found = false;
}

bool ble_scale_in_cooldown() {
    if (!s_coolValid) return false;
    if ((int32_t)(s_coolUntil - millis()) > 0) return true;
    s_coolValid = false;
    return false;
}
