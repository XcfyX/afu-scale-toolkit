#include "scale_protocol.h"

#include <math.h>

// ---------------------------------------------------------------------------
// 与参考实现 protocol.py 完全一致的取整辅助
//   def _get_int(value): return int(value+1) if int(value*10) % 10 >= 9 else int(value)
// ---------------------------------------------------------------------------
static int py_get_int(double v) {
    int whole = (int)v;
    int tens = (int)(v * 10.0) % 10;
    if (tens < 0) tens += 10;
    return (tens >= 9) ? (whole + 1) : whole;
}

static inline uint16_t be16(const uint8_t *p) { return ((uint16_t)p[0] << 8) | p[1]; }

static inline uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

float scale_gunit_kg(uint32_t grams, uint8_t division) {
    double value = (double)grams / 1000.0;

    switch (division) {
    case 0: {
        int scaled = (int)((py_get_int(value * 1000.0) + 5) / 10.0);
        return (float)(scaled / 100.0);
    }
    case 1: {
        int raw = py_get_int(value * 1000.0);
        if (raw % 10 == 9) raw += 10;
        int scaled = (int)(raw / 10.0);
        if (scaled % 2) scaled += 1;
        return (float)(scaled / 100.0);
    }
    case 2: {
        int raw = (int)((py_get_int(value * 1000.0) + 20) / 10.0);
        int scaled = (raw % 10 >= 5) ? ((raw / 10) * 10 + 5) : ((raw / 10) * 10);
        return (float)(scaled / 100.0);
    }
    case 3: {
        int scaled = (int)((py_get_int(value * 100.0) + 5) / 10.0);
        return (float)(scaled / 10.0);
    }
    case 4: {
        int raw = py_get_int(value * 100.0);
        if (raw % 10 == 9) raw += 10;
        int scaled = (int)(raw / 10.0);
        if (scaled % 2) scaled += 1;
        return (float)(scaled / 10.0);
    }
    default: {
        // division 5..7 参考实现走 round(value, precision)，precision 由 division 决定
        double mul = (division <= 2) ? 100.0 : 10.0;
        return (float)(round(value * mul) / mul);
    }
    }
}

bool scale_parse_frame(const uint8_t *data, size_t len, ScaleFrame &out) {
    out.valid = false;
    if (len < 20) return false;

    const uint8_t *n = data;
    if (n[0] != 0xAC) return false;      // 帧头
    if (n[1] & 0x80) return false;       // 设备报错帧

    uint8_t sum = 0;
    for (int i = 2; i <= 18; ++i) sum += n[i];
    if ((sum & 0x1F) != (n[19] & 0x1F)) return false;

    out.valid = true;
    out.type = n[18];
    out.seq = n[1];
    out.group = (n[19] & 0xE0) >> 5;
    memcpy(out.raw, n, 20);
    return true;
}

// 参考实现把 20 字节通知重组成 18 字节 payload：payload[0]=seq，payload[1..16]=帧体，
// payload[17]=group（checksum 字节的高 3 位）。照这个模型解码才能和参考实现逐字节一致。
static inline void frame_payload(const ScaleFrame &f, uint8_t payload[18]) {
    payload[0] = f.raw[1];
    for (int i = 0; i < 16; ++i) payload[1 + i] = f.raw[2 + i];
    payload[17] = f.group;
}

bool scale_decode_weight(const ScaleFrame &f, WeightSample &out) {
    if (!f.valid || f.type != 0xD5) return false;

    uint8_t p[18];
    frame_payload(f, p);

    uint32_t encoded = be32(p + 1);
    out.grams = (uint32_t)(encoded & 0x3FFFF);
    out.kg_division = (uint8_t)((encoded >> 18) & 0x07);
    out.weight_kg = scale_gunit_kg(out.grams, out.kg_division);
    out.stable = (encoded >> 31) & 0x01;
    out.mode = p[5];
    out.alg_type = p[16];
    out.valid = true;
    return true;
}

void scale_normalize_imp(const uint16_t *raw, uint8_t count, float weight_kg, float *out, uint8_t &out_count) {
    if (count > 5) count = 5;
    out_count = count;

    if (count == 5) {
        // 五路电极：参考实现的固定重排 [4,0,1,2,3]
        const uint8_t order[5] = {4, 0, 1, 2, 3};
        for (uint8_t i = 0; i < 5; ++i) out[i] = roundf((float)raw[order[i]] * 100.0f) / 100.0f;
        return;
    }

    for (uint8_t i = 0; i < count; ++i) {
        double v = (double)raw[i];
        // 参考实现：>=1500 的原始值是被编码过的，需要用体重反解
        if (v >= 1500.0 && weight_kg > 0.0f) {
            v = (((v - 1000.0) + ((double)weight_kg * 10.0) * -0.4) / 0.6) / 10.0;
        }
        out[i] = roundf((float)v * 100.0f) / 100.0f;
    }
}

bool scale_decode_adc(const ScaleFrame &f, AdcSample &out) {
    if (!f.valid || f.type != 0xD6) return false;

    uint8_t p[18];
    frame_payload(f, p);

    if (p[0] & 0x80) return false;

    uint8_t count = p[1];
    if (count == 0 || count > 5) return false;

    size_t off = 3; // p[2] 是保留字节，参考实现 offset=3
    for (uint8_t i = 0; i < count; ++i) {
        if (off + 2 > 18) return false;
        out.raw[i] = be16(p + off);
        off += 2;
    }

    out.count = count;
    out.mode = p[off];
    off += 1;

    out.has_weight = false;
    out.imp_count = 0;
    if (out.mode == 1) {
        if (off + 4 > 18) return false;
        uint32_t encoded = be32(p + off);
        out.weight.grams = (uint32_t)(encoded & 0x3FFFF);
        out.weight.kg_division = (uint8_t)((encoded >> 18) & 0x07);
        out.weight.weight_kg = scale_gunit_kg(out.weight.grams, out.weight.kg_division);
        out.weight.stable = (encoded >> 31) & 0x01;
        out.weight.valid = true;
        out.has_weight = true;
    }

    out.alg_type = p[16];
    if (out.has_weight) {
        // 参考实现只在拿到体重时才归一化阻抗（>=1500 需要体重反解）
        scale_normalize_imp(out.raw, out.count, out.weight.weight_kg, out.imp, out.imp_count);
    } else {
        out.imp_count = 0;
    }
    out.valid = true;
    return true;
}

size_t scale_build_profile_frame(uint8_t *out, size_t cap,
                                 uint8_t device_type,
                                 uint32_t epoch_sec,
                                 int32_t tz_offset_sec,
                                 uint8_t height_cm,
                                 uint8_t age,
                                 uint8_t sex,
                                 uint8_t unit) {
    if (cap < 20) return 0;

    uint8_t p[20] = {0};
    p[0] = 0xAC;
    p[1] = device_type;
    p[2] = (epoch_sec >> 24) & 0xFF;
    p[3] = (epoch_sec >> 16) & 0xFF;
    p[4] = (epoch_sec >> 8) & 0xFF;
    p[5] = epoch_sec & 0xFF;
    p[6] = (uint8_t)((tz_offset_sec / 900) & 0xFF); // UTC 偏移，单位 15 分钟
    p[7] = unit;                                     // 0=kg
    p[8] = 1;                                        // user_index
    p[9] = height_cm;
    p[10] = 0; // 预设体重高字节
    p[11] = 0;
    p[12] = age;
    p[13] = (sex == 1) ? 1 : 2;
    p[14] = 0; // 目标体重
    p[15] = 0;
    p[16] = 0x03; // 功能位：bit0 体脂/阻抗测量，bit1 保留
    p[17] = 0x00;
    p[18] = 0xD0;

    uint8_t sum = 0;
    for (int i = 2; i <= 18; ++i) sum += p[i];
    p[19] = sum;

    memcpy(out, p, 20);
    return 20;
}
