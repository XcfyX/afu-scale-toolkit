#include "github_sync.h"

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <LittleFS.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <mbedtls/base64.h>
#include <time.h>

#include <map>

#include "config.h"
#include "log.h"

// 密钥文件不入库。没准备的话这里给一句能看懂的提示，而不是 "No such file"
#if __has_include("secrets.h")
#include "secrets.h"
#else
#error "缺少 firmware/include/secrets.h —— 先复制 secrets.example.h 再填 Wi-Fi 和 GitHub PAT"
#endif

bool clockValid() { return time(nullptr) > 1700000000; }

const char *syncOutcomeName(SyncOutcome o) {
    switch (o) {
    case SyncOutcome::Ok: return "ok";
    case SyncOutcome::NoWifi: return "no-wifi";
    case SyncOutcome::AuthError: return "auth-error";
    case SyncOutcome::NetError: return "net-error";
    default: return "nothing";
    }
}

// ---------------------------------------------------------------------------
// Base64
// ---------------------------------------------------------------------------
static String b64encode(const String &in) {
    if (!in.length()) return String();
    size_t need = 4 * ((in.length() + 2) / 3) + 8;
    unsigned char *buf = (unsigned char *)malloc(need);
    if (!buf) return String();
    size_t olen = 0;
    int rc = mbedtls_base64_encode(buf, need, &olen, (const unsigned char *)in.c_str(), in.length());
    String out;
    if (rc == 0) out = String((char *)buf, olen);
    free(buf);
    return out;
}

static String b64decode(const String &in) {
    if (!in.length()) return String();
    size_t need = (in.length() / 4 + 1) * 3 + 8;
    unsigned char *buf = (unsigned char *)malloc(need);
    if (!buf) return String();
    size_t olen = 0;
    int rc = mbedtls_base64_decode(buf, need, &olen, (const unsigned char *)in.c_str(), in.length());
    String out;
    if (rc == 0) {
        out.reserve(olen);
        for (size_t i = 0; i < olen; ++i) out += (char)buf[i];
    }
    free(buf);
    return out;
}

// ---------------------------------------------------------------------------
// HTTP
// ---------------------------------------------------------------------------
struct GhResp {
    int code = -1;
    String body;
};

static bool ghCall(const char *method, const String &path, const String &payload, GhResp &out) {
    WiFiClientSecure tls;
    tls.setInsecure(); // 固件不烧 CA，用 TLS 但不校验证书；数据是私有仓库 + PAT

    HTTPClient http;
    http.setTimeout(20000);
    http.setConnectTimeout(15000);

    String url = String(GH_API_BASE) + path;
    if (!http.begin(tls, url)) {
        out.code = -1;
        return false;
    }

    http.addHeader("Authorization", String("Bearer ") + GITHUB_PAT);
    http.addHeader("Accept", "application/vnd.github+json");
    http.addHeader("X-GitHub-Api-Version", "2022-11-28");
    http.addHeader("User-Agent", "afu-scale-bridge");

    if (strcmp(method, "GET") == 0) {
        out.code = http.GET();
    } else {
        http.addHeader("Content-Type", "application/json");
        out.code = http.PUT(payload);
    }

    if (out.code > 0) out.body = http.getString();
    http.end();

    logPrintf("[GH] %s %s -> %d (%u bytes)\n", method, path.c_str(), out.code, (unsigned)out.body.length());
    return out.code > 0;
}

// ---------------------------------------------------------------------------
// Wi-Fi / NTP
// ---------------------------------------------------------------------------
static bool wifiConnect() {
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

    uint32_t t0 = millis();
    while (WiFi.status() != WL_CONNECTED && (millis() - t0) < WIFI_CONNECT_TIMEOUT_MS) {
        delay(200);
    }
    bool ok = (WiFi.status() == WL_CONNECTED);
    logPrintf("[WIFI] %s ip=%s\n", ok ? "connected" : "failed", WiFi.localIP().toString().c_str());
    return ok;
}

static void wifiOff() {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
}

static bool ntpSync() {
    configTzTime("CST-8", "ntp.aliyun.com", "pool.ntp.org");
    uint32_t t0 = millis();
    while (!clockValid() && (millis() - t0) < NTP_WAIT_TIMEOUT_MS) {
        delay(200);
    }
    logPrintf("[NTP] %s\n", clockValid() ? "synced" : "timeout");
    return clockValid();
}

// ---------------------------------------------------------------------------
// profiles.json -> /profiles_cache.json
// ---------------------------------------------------------------------------
static bool fetchProfiles(IdentityMatcher &matcher) {
    String path = String("/repos/") + GITHUB_OWNER + "/" + GITHUB_REPO + "/contents/" + PROFILES_FILE + "?ref=" + GITHUB_BRANCH;

    GhResp r;
    if (!ghCall("GET", path, "", r)) return false;
    if (r.code != 200) return false;

    JsonDocument doc;
    if (deserializeJson(doc, r.body)) return false;

    String content = doc["content"].as<String>();
    content.replace("\n", "");
    content.replace("\r", "");
    String plain = b64decode(content);
    if (!plain.length()) return false;

    JsonDocument probe;
    if (deserializeJson(probe, plain)) return false;
    if (!probe["members"].is<JsonArray>()) {
        logPrintln("[GH] profiles.json invalid (no members)");
        return false;
    }

    File f = LittleFS.open(PROFILES_CACHE_PATH, "w");
    if (!f) return false;
    f.print(plain);
    f.close();

    matcher.load();
    logPrintln("[GH] profiles cache updated");
    return true;
}

// ---------------------------------------------------------------------------
// 单月文件追加
// ---------------------------------------------------------------------------
static int uploadMonth(const String &month, const std::vector<Record> &recs, String &detail) {
    String path = String("/repos/") + GITHUB_OWNER + "/" + GITHUB_REPO + "/contents/" + RECORDS_DIR + "/" + month + ".jsonl";

    for (int attempt = 0; attempt < 3; ++attempt) {
        GhResp get;
        if (!ghCall("GET", path + "?ref=" + GITHUB_BRANCH, "", get)) return -1;

        String sha;
        String existing;

        if (get.code == 200) {
            JsonDocument doc;
            if (deserializeJson(doc, get.body)) return -2;
            sha = doc["sha"].as<String>();
            String content = doc["content"].as<String>();
            // 关键：先去掉 base64 里的所有换行，再解码
            content.replace("\n", "");
            content.replace("\r", "");
            existing = b64decode(content);
            if (existing.length() && !existing.endsWith("\n")) existing += "\n";
        } else if (get.code == 404) {
            // 跨月首次写入
            existing = "";
        } else if (get.code == 401 || get.code == 403) {
            detail = "GET " + String(get.code);
            return -3;
        } else {
            detail = "GET " + String(get.code);
            return get.code;
        }

        String merged = existing;
        for (const Record &r : recs) {
            merged += recordToJsonLine(r, false);
            merged += "\n";
        }

        JsonDocument body;
        body["message"] = String("scale: append ") + recs.size() + " record(s) to " + month + ".jsonl";
        body["content"] = b64encode(merged);
        body["branch"] = GITHUB_BRANCH;
        if (sha.length()) body["sha"] = sha;

        String payload;
        serializeJson(body, payload);

        GhResp put;
        if (!ghCall("PUT", path, payload, put)) return -1;
        if (put.code == 200 || put.code == 201) return put.code;

        if (put.code == 409 || put.code == 422) {
            detail = "sha conflict, retry";
            delay(800);
            continue; // 重新 GET 拿最新 sha
        }
        if (put.code == 401 || put.code == 403) {
            detail = "PUT " + String(put.code);
            return -3;
        }

        detail = "PUT " + String(put.code);
        return put.code;
    }

    detail = "sha conflict after 3 tries";
    return -4;
}

// ---------------------------------------------------------------------------
// 主流程
// ---------------------------------------------------------------------------
SyncOutcome github_sync(StorageQueue &queue, IdentityMatcher &matcher, uint16_t bootId, String &detail) {
    std::vector<Record> recs;
    if (queue.load(recs) == 0) {
        detail = "queue empty";
        return SyncOutcome::Nothing;
    }

    if (!wifiConnect()) {
        detail = "wifi failed";
        return SyncOutcome::NoWifi;
    }

    bool ntp = ntpSync();
    fetchProfiles(matcher);

    // ---- 离线记录时间回推 ----
    time_t nowT = (time_t)time(nullptr);
    uint32_t nowMs = millis();
    int backfilled = 0, estimated = 0;

    for (Record &r : recs) {
        if (r.ts_synced) continue;
        if (ntp) {
            if (r.boot_id == bootId) {
                // 同一次上电：用 millis 差值回推，误差在秒级
                uint32_t delta = (nowMs > r.millis_at) ? (nowMs - r.millis_at) / 1000UL : 0;
                time_t t = nowT - (time_t)delta;
                r.ts = tsToIso8601(t);
                r.ts_source = TS_SOURCE_BACKFILL;
                backfilled++;
            } else {
                // 跨重启：millis 基准已丢失，只能用上传时刻近似
                r.ts = tsToIso8601(nowT);
                r.ts_source = TS_SOURCE_ESTIMATE;
                estimated++;
            }
        } else {
            r.ts = tsToIso8601(nowT);
            r.ts_source = TS_SOURCE_ESTIMATE;
            estimated++;
        }
    }

    // ---- 按月份分组 ----
    std::map<String, std::vector<Record>> groups;
    for (const Record &r : recs) {
        groups[tsToMonth(r.ts)].push_back(r);
    }

    SyncOutcome outcome = SyncOutcome::Ok;
    std::vector<String> done;

    for (auto &kv : groups) {
        String d;
        int code = uploadMonth(kv.first, kv.second, d);
        if (code == 200 || code == 201) {
            for (const Record &r : kv.second) done.push_back(r.record_id);
            logPrintf("[GH] %s: +%u ok (%d)\n", kv.first.c_str(), (unsigned)kv.second.size(), code);
        } else {
            logPrintf("[GH] %s failed: %s\n", kv.first.c_str(), d.c_str());
            detail = d;
            if (code == -3) {
                outcome = SyncOutcome::AuthError;
                break;
            }
            outcome = SyncOutcome::NetError;
        }
    }

    if (!done.empty()) {
        queue.removeIds(done);
        logPrintf("[GH] uploaded %u, queue left %u\n", (unsigned)done.size(), (unsigned)queue.count());
    }

    detail = String("ntp=") + (ntp ? "1" : "0") + " up=" + String(done.size()) + " backfill=" + String(backfilled) +
             " est=" + String(estimated) + " " + detail;

    wifiOff();
    delay(100);
    return outcome;
}
