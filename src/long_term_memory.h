#pragma once

#include "common.h"
#include "memory.h"
#include <filesystem>
#include <functional>
#include <optional>

namespace mwb {

// 全局长期记忆：硬件/开发偏好 + 排错/编译经验。
// 原始 task_N/memory.json 只读保留，归并结果单独落盘。
class LongTermMemory {
public:
    using Merger = std::function<std::optional<json>(const json& records, const json& current)>;

    explicit LongTermMemory(std::filesystem::path root = "output");

    static int merge_interval();
    json status();
    json snapshot() const;
    json update(const json& body, int& status);
    json rollback(const json& body, int& status);
    json consolidate(bool force, int& status);
    json enabled_digest(size_t byte_limit) const;
    bool maybe_auto_merge();

    void set_merger_for_test(Merger merger);

private:
    std::filesystem::path root_;
    SessionMemory memory_;
    Merger merger_;

    json load() const;
    bool save(const json& record);
    json load_records() const;
    json rule_merge(const json& records, const json& current) const;
    json merge_locked(bool force);
};

} // namespace mwb
