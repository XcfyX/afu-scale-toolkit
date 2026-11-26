#include "identity_matcher.h"

#include <ArduinoJson.h>
#include <LittleFS.h>
#include <time.h>

#include "config.h"
#include "log.h"

static uint8_t sex_code(const char *s) {
    if (!s) return 0;
    String v(s);
    v.toLowerCase();
    if (v == "male" || v == "m" || v == "man" || v == "1" || v == "男") return 1;
    if (v == "female" || v == "f" || v == "woman" || v == "2" || v == "女") return 2;
    return 0;
}

bool IdentityMatcher::load() {
    _count = 0;
    _loaded = false;

    File f = LittleFS.open(PROFILES_CACHE_PATH, "r");
    if (!f) return false;

    JsonDocument doc;
    DeserializationError err = deserializeJson(doc, f);
    f.close();
    if (err) {
        logPrintf("[ID] profiles cache parse error: %s\n", err.c_str());
        return false;
    }

    JsonArray members = doc["members"].as<JsonArray>();
    for (JsonObject m : members) {
        if (_count >= 8) break;
        Rule &r = _rules[_count];

        const char *id = m["user_id"] | "";
        if (!strlen(id)) continue;
        r.id = id;

        JsonObject am = m["auto_match"].as<JsonObject>();
        if (!am.isNull()) {
            if (!am["weight_min"].isNull() && !am["weight_max"].isNull()) {
                r.use_weight = true;
                r.w_min = am["weight_min"].as<float>();
                r.w_max = am["weight_max"].as<float>();
            }
            if (!am["imp1_min"].isNull() && !am["imp1_max"].isNull()) {
                r.use_imp = true;
                r.imp_min = am["imp1_min"].as<float>();
                r.imp_max = am["imp1_max"].as<float>();
            }
        }

        r.birth_year = m["birth_year"] | 0;
        r.height_cm = m["height_cm"] | 0;
        r.sex = sex_code(m["sex"] | "");
        _count++;
    }

    _loaded = _count > 0;
    logPrintf("[ID] profiles loaded: %u member(s)\n", _count);
    return _loaded;
}

MatchResult IdentityMatcher::match(float weight_kg, float imp1) const {
    MatchResult res;
    res.source = "auto";

    if (!_loaded) {
        res.user_id = "unassigned";
        res.confidence = "low";
        return res;
    }

    int hits = 0;
    const Rule *hit = nullptr;

    for (uint8_t i = 0; i < _count; ++i) {
        const Rule &r = _rules[i];
        bool ok = true;
        if (r.use_weight) ok = ok && (weight_kg >= r.w_min && weight_kg <= r.w_max);
        if (ok && r.use_imp) ok = ok && (imp1 >= r.imp_min && imp1 <= r.imp_max);
        if (ok) {
            hits++;
            hit = &r;
        }
    }

    if (hits == 1) {
        res.user_id = hit->id;
        res.confidence = "high";
    } else {
        res.user_id = "unassigned";
        res.confidence = "low";
    }
    return res;
}

const IdentityMatcher::Rule *IdentityMatcher::find(const String &id) const {
    for (uint8_t i = 0; i < _count; ++i) {
        if (_rules[i].id == id) return &_rules[i];
    }
    return nullptr;
}

bool IdentityMatcher::ownerBody(uint8_t &height_cm, uint8_t &age, uint8_t &sex) const {
    return memberBody("owner", height_cm, age, sex);
}

bool IdentityMatcher::memberBody(const String &user_id, uint8_t &height_cm, uint8_t &age, uint8_t &sex) const {
    const Rule *r = find(user_id);
    if (!r || r->height_cm <= 0) return false;

    height_cm = (uint8_t)r->height_cm;
    sex = (uint8_t)(r->sex ? r->sex : 1);

    if (r->birth_year > 1900) {
        time_t now = time(nullptr);
        struct tm tmv;
        localtime_r(&now, &tmv);
        int y = (now > 1700000000) ? (tmv.tm_year + 1900) : 2026;
        int a = y - r->birth_year;
        if (a < 5) a = 5;
        if (a > 120) a = 120;
        age = (uint8_t)a;
    } else {
        age = 25;
    }
    return true;
}
