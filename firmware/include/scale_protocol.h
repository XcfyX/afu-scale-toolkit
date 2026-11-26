#pragma once

#include <Arduino.h>

// ---------------------------------------------------------------------------
// AFU-WL-TZ-A1 / Scale27 协议
//
// 上行通知固定 20 字节：
//   [0]      0xAC (帧头)
//   [1]      seq / flags，bit7 = 1 表示设备报错，整帧丢弃
//   [2..17]  16 字节业务负载
//   [18]     包类型 (0xD5=weight 0xD6=adc 0xD8=history 0xDF=setting)
//   [19]     (group << 5) | (checksum & 0x1F)，checksum = sum(byte[2..18]) & 0x1F
//
// 体重包 0xD5：u32 BE @ [2..5] = 编码后的体重
//   bit31      = 稳定标志
//   bit24..27  = dianji / supportHr / supportPh / supportZx
//   bit28      = 有温度
//   bit21..23  = lb division
//   bit18..20  = kg division
//   bit0..17   = 克数
//
// 阻抗包 0xD6：[2]=路数 count，[3]=保留，[4..] count 个 u16 BE 原始 ADC，
//   随后 1 字节 mode，mode==1 时紧跟一个 u32 BE 体重（与 0xD5 同格式）。
// ---------------------------------------------------------------------------

struct ScaleFrame {
    bool valid;
    uint8_t type;
    uint8_t seq;
    uint8_t group;
    uint8_t raw[20];
};

struct WeightSample {
    bool valid;
    float weight_kg;
    uint32_t grams; // 18 bit，最大 262143，必须用 32 位
    bool stable;
    uint8_t mode;
    uint8_t alg_type;
    uint8_t kg_division;
};

struct AdcSample {
    bool valid;
    uint8_t count;
    uint16_t raw[5];
    float imp[5];
    uint8_t imp_count;
    uint8_t mode;
    uint8_t alg_type;
    bool has_weight;
    WeightSample weight;
};

// 校验 + 拆帧；len 必须为 20
bool scale_parse_frame(const uint8_t *data, size_t len, ScaleFrame &out);

bool scale_decode_weight(const ScaleFrame &f, WeightSample &out);
bool scale_decode_adc(const ScaleFrame &f, AdcSample &out);

// 克 -> 目标单位，完全照搬参考实现 _gunit_general
float scale_gunit_kg(uint32_t grams, uint8_t division);
// 阻抗归一化（>=1500 的原始值需要按体重反解）
void scale_normalize_imp(const uint16_t *raw, uint8_t count, float weight_kg, float *out, uint8_t &out_count);

// 下行"时间 + 用户资料"握手帧（20 字节），不写这一帧秤不会出阻抗
size_t scale_build_profile_frame(uint8_t *out, size_t cap,
                                uint8_t device_type,
                                uint32_t epoch_sec,
                                int32_t tz_offset_sec,
                                uint8_t height_cm,
                                uint8_t age,
                                uint8_t sex, // 1=male 2=female
                                uint8_t unit);
