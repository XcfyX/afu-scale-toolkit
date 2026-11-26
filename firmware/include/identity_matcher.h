#pragma once

#include <Arduino.h>

struct MatchResult {
    String user_id;
    String source;     // "button" | "auto"
    String confidence; // "high" | "low"
};

// 读取 /profiles_cache.json，按 auto_match 区间做归属判定
class IdentityMatcher {
public:
    bool load();
    bool loaded() const { return _loaded; }
    uint8_t memberCount() const { return _count; }

    // 命中唯一成员 -> high；命中 0 个或多个 -> unassigned/low
    MatchResult match(float weight_kg, float imp1) const;

    // 取 owner 的年龄/性别/身高，用于给秤写握手帧
    bool ownerBody(uint8_t &height_cm, uint8_t &age, uint8_t &sex) const;
    bool memberBody(const String &user_id, uint8_t &height_cm, uint8_t &age, uint8_t &sex) const;

private:
    struct Rule {
        String id;
        bool use_weight = false;
        float w_min = 0, w_max = 0;
        bool use_imp = false;
        float imp_min = 0, imp_max = 0;
        int birth_year = 0;
        int height_cm = 0;
        int sex = 0; // 1=male 2=female
    };

    Rule _rules[8];
    uint8_t _count = 0;
    bool _loaded = false;

    const Rule *find(const String &id) const;
};
