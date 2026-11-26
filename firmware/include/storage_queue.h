#pragma once

#include <Arduino.h>
#include <vector>

#include "app_types.h"

// 时间与 ID 工具
String tsToIso8601(time_t t);
String tsToMonth(const String &iso);           // "YYYY-MM"
String makeRecordId(time_t t, uint32_t uptime_sec);
String tsSourceName(uint8_t src);
uint8_t tsSourceFromName(const String &name);

// internal=true 时额外写入 _boot / _uptime_s（只存在于本地队列，上传前会剔除）
String recordToJsonLine(const Record &r, bool internal = false);
bool recordFromJsonLine(const String &line, Record &out);

// LittleFS 持久化队列 /queue.jsonl
class StorageQueue {
public:
    bool begin();
    bool append(const Record &r);
    size_t load(std::vector<Record> &out);
    bool rewrite(const std::vector<Record> &recs);
    bool removeIds(const std::vector<String> &ids);
    size_t count();
};
