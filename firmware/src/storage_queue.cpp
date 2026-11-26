#include "storage_queue.h"

#include <ArduinoJson.h>
#include <LittleFS.h>
#include <esp_system.h>
#include <time.h>

#include "config.h"
#include "log.h"

String tsToIso8601(time_t t) {
    struct tm tmv;
    localtime_r(&t, &tmv);
    char buf[32];
    strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", &tmv);
    return String(buf) + "+08:00";
}

String tsToMonth(const String &iso) {
    if (iso.length() >= 7) return iso.substring(0, 7);
    return String("1970-01");
}

String makeRecordId(time_t t, uint32_t uptime_sec) {
    char buf[32];
    if (t > 1700000000) {
        struct tm tmv;
        localtime_r(&t, &tmv);
        strftime(buf, sizeof(buf), "%Y%m%d%H%M%S", &tmv);
    } else {
        // 未校时：用 1970-01-01 + uptime 秒，保证仍然唯一（record_id 只作去重键）
        uint32_t s = uptime_sec % 86400UL;
        snprintf(buf, sizeof(buf), "19700101%06lu", (unsigned long)s);
    }
    char rnd[8];
    snprintf(rnd, sizeof(rnd), "%04X", (unsigned)(esp_random() & 0xFFFF));
    return String(buf) + "-" + rnd;
}

String tsSourceName(uint8_t src) {
    switch (src) {
    case TS_SOURCE_NTP: return "ntp";
    case TS_SOURCE_BACKFILL: return "backfill";
    default: return "estimate";
    }
}

uint8_t tsSourceFromName(const String &name) {
    if (name == "ntp") return TS_SOURCE_NTP;
    if (name == "backfill") return TS_SOURCE_BACKFILL;
    return TS_SOURCE_ESTIMATE;
}

static inline float round2(float v) { return roundf(v * 100.0f) / 100.0f; }

String recordToJsonLine(const Record &r, bool internal) {
    JsonDocument doc;
    doc["record_id"] = r.record_id;
    doc["ts"] = r.ts;
    doc["ts_synced"] = r.ts_synced;
    doc["ts_source"] = tsSourceName(r.ts_source);
    doc["user_id"] = r.user_id;
    doc["source"] = r.source;
    doc["confidence"] = r.confidence;
    doc["weight_kg"] = round2(r.weight_kg);

    if (r.has_imp) {
        doc["imp_1"] = round2(r.imp_1);
        doc["imp_2"] = round2(r.imp_2);
    } else {
        doc["imp_1"] = nullptr;
        doc["imp_2"] = nullptr;
    }

    JsonArray adc = doc["adc"].to<JsonArray>();
    for (uint8_t i = 0; i < r.adc_count && i < 5; ++i) adc.add(r.adc[i]);

    doc["alg_type"] = r.alg_type;
    doc["rssi"] = r.rssi;
    doc["firmware"] = FW_VERSION;

    if (internal) {
        // 仅本地队列使用：断网离线测量时，等 NTP 校时后用这两个字段回推真实时间
        doc["_boot"] = r.boot_id;
        doc["_uptime_s"] = r.millis_at / 1000UL;
    }

    String out;
    serializeJson(doc, out);
    return out;
}

bool recordFromJsonLine(const String &line, Record &out) {
    if (!line.length()) return false;
    JsonDocument doc;
    if (deserializeJson(doc, line)) return false;
    if (!doc["record_id"].is<const char *>()) return false;

    out.record_id = doc["record_id"].as<String>();
    out.ts = doc["ts"] | "";
    out.ts_synced = doc["ts_synced"] | false;
    out.ts_source = tsSourceFromName(doc["ts_source"] | "ntp");
    out.user_id = doc["user_id"] | "unassigned";
    out.source = doc["source"] | "auto";
    out.confidence = doc["confidence"] | "low";
    out.weight_kg = doc["weight_kg"] | 0.0f;
    out.has_imp = !doc["imp_1"].isNull();
    out.imp_1 = doc["imp_1"] | 0.0f;
    out.imp_2 = doc["imp_2"] | 0.0f;
    out.adc_count = 0;
    JsonArray adc = doc["adc"].as<JsonArray>();
    for (JsonVariant v : adc) {
        if (out.adc_count >= 5) break;
        out.adc[out.adc_count++] = (uint16_t)v.as<unsigned int>();
    }
    out.alg_type = doc["alg_type"] | 0;
    out.rssi = (int8_t)(doc["rssi"] | -127);
    out.boot_id = doc["_boot"] | 0;
    out.millis_at = (uint32_t)(doc["_uptime_s"] | 0) * 1000UL;
    return true;
}

// ---------------------------------------------------------------------------
// 队列文件
// ---------------------------------------------------------------------------
bool StorageQueue::begin() {
    if (!LittleFS.begin(true)) {
        logPrintln("[FS] LittleFS mount failed");
        return false;
    }
    if (!LittleFS.exists(QUEUE_PATH)) {
        File f = LittleFS.open(QUEUE_PATH, "w");
        if (f) f.close();
    }
    logPrintf("[FS] LittleFS ok, queue=%u bytes\n", (unsigned)count());
    return true;
}

bool StorageQueue::append(const Record &r) {
    File f = LittleFS.open(QUEUE_PATH, "a");
    if (!f) return false;
    f.print(recordToJsonLine(r, true));
    f.print("\n");
    f.close();
    return true;
}

size_t StorageQueue::load(std::vector<Record> &out) {
    out.clear();
    File f = LittleFS.open(QUEUE_PATH, "r");
    if (!f) return 0;
    while (f.available()) {
        String line = f.readStringUntil('\n');
        line.trim();
        if (!line.length()) continue;
        Record r;
        if (recordFromJsonLine(line, r)) out.push_back(r);
    }
    f.close();
    return out.size();
}

bool StorageQueue::rewrite(const std::vector<Record> &recs) {
    File f = LittleFS.open("/queue.tmp", "w");
    if (!f) return false;
    for (const Record &r : recs) {
        f.print(recordToJsonLine(r, true));
        f.print("\n");
    }
    f.close();

    LittleFS.remove(QUEUE_PATH);
    if (LittleFS.rename("/queue.tmp", QUEUE_PATH)) return true;

    // 某些核心版本 rename 语义不同，退化为直接复制
    File src = LittleFS.open("/queue.tmp", "r");
    File dst = LittleFS.open(QUEUE_PATH, "w");
    if (!src || !dst) return false;
    while (src.available()) dst.write(src.read());
    src.close();
    dst.close();
    LittleFS.remove("/queue.tmp");
    return true;
}

bool StorageQueue::removeIds(const std::vector<String> &ids) {
    std::vector<Record> recs;
    load(recs);

    std::vector<Record> keep;
    keep.reserve(recs.size());
    for (const Record &r : recs) {
        bool hit = false;
        for (const String &id : ids) {
            if (r.record_id == id) {
                hit = true;
                break;
            }
        }
        if (!hit) keep.push_back(r);
    }
    return rewrite(keep);
}

size_t StorageQueue::count() {
    std::vector<Record> recs;
    return load(recs);
}
