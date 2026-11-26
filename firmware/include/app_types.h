#pragma once

#include <Arduino.h>

// ---------------------------------------------------------------------------
// 一次完整测量的原始结果（纯 POD，可跨任务传队列）
// ---------------------------------------------------------------------------
struct Measurement {
    bool valid;
    float weight_kg;   // 已按秤端 division 规则换算
    uint32_t grams;    // 原始克数（最大 262143，别用 uint16_t，73.6kg 会被截断）
    bool stable;       // bit31
    uint8_t adc_count; // 阻抗路数（1~5）
    uint16_t adc[5];   // 原始 ADC
    float imp[5];      // normalize 后的阻抗（欧姆）
    uint8_t imp_count;
    uint8_t alg_type;
    int8_t rssi;
    uint32_t at_ms; // 采集时刻的 millis()
};

// ---------------------------------------------------------------------------
// 落库记录（与 records/YYYY-MM.jsonl 一行一一对应）
// ---------------------------------------------------------------------------
enum TsSource : uint8_t {
    TS_SOURCE_NTP = 0,      // 测量时时钟已校准
    TS_SOURCE_BACKFILL = 1, // 离线测量，上传前用 millis 差值回推
    TS_SOURCE_ESTIMATE = 2, // 跨重启无法回推，用上传时刻近似
};

struct Record {
    String record_id;
    String ts; // ISO8601，+08:00
    bool ts_synced;
    uint8_t ts_source;
    uint32_t millis_at;
    uint16_t boot_id;

    String user_id;   // owner / member_b / guest / unassigned
    String source;    // button / auto
    String confidence; // high / low

    float weight_kg;
    bool has_imp;
    float imp_1;
    float imp_2;
    uint16_t adc[5];
    uint8_t adc_count;
    uint8_t alg_type;
    int8_t rssi;
};
