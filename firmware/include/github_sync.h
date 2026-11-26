#pragma once

#include <Arduino.h>
#include <vector>

#include "identity_matcher.h"
#include "storage_queue.h"

enum class SyncOutcome {
    Ok,        // 全部上传成功（或本地本来就没有待传记录）
    NoWifi,    // Wi-Fi 连不上 / 没网，记录留在本地队列
    AuthError, // 401 / 403，PAT 无效或无权限
    NetError,  // 其他网络或 API 错误
    Nothing,   // 队列为空，什么都没做
};

const char *syncOutcomeName(SyncOutcome o);

// 完整同步流程：开 Wi-Fi -> NTP -> 拉 profiles.json -> 按月追加 records/YYYY-MM.jsonl
// -> 清理已上传队列 -> 关 Wi-Fi
SyncOutcome github_sync(StorageQueue &queue, IdentityMatcher &matcher, uint16_t bootId, String &detail);

bool clockValid();
