#pragma once

#include "common.h"
#include "memory.h"
#include "long_term_memory.h"
#include <filesystem>
#include <functional>
#include <optional>

namespace mwb {

struct ContextBudget {
    int round_limit = 8;     // 已启用记忆超过该轮次则触发滚动压缩
    int keep_recent = 4;     // 压缩后仍保留原文的最近条数
    size_t byte_limit = 12000;
    size_t token_limit = 3000;
};

struct ContextEntities {
    json mcus = json::array();
    json pins = json::array();
    json peripherals = json::array();
    json errors = json::array();
    json to_json() const;
    static ContextEntities from_json(const json& j);
    static ContextEntities extract(const json& records);
    void merge(const ContextEntities& other);
    bool contains_all(const ContextEntities& required) const;
};

// 组装给 Agent / LLM 的历史上下文，并在超预算时把较早记忆压成滚动摘要。
// 原始 task_N/memory.json 与聊天记录只读保留，压缩结果单独落盘。
class ContextManager {
public:
    using Compressor = std::function<std::optional<std::string>(const std::string&)>;

    explicit ContextManager(std::filesystem::path root = "output");

    static ContextBudget load_budget();
    static size_t estimate_tokens(const std::string& text);
    static std::string rule_compress(const json& records, const ContextEntities& entities);

    json status();                                   // 预算、摘要、覆盖范围
    json assemble_for_understand(const json& query = json::object());
    json assemble_for_codegen(const json& query = json::object());
    json assemble_for_repair(const json& query = json::object());
    json recall(const json& query);                  // 相关性召回明细，供演示与日志
    json update_summary(const json& body, int& status);
    json rollback_summary(const json& body, int& status);
    json consolidate(const json& body, int& status); // 手动整理滚动摘要与长期记忆
    bool maybe_compact();

    void set_compressor_for_test(Compressor compressor);
    LongTermMemory& long_term() { return long_term_; }

private:
    std::filesystem::path root_;
    SessionMemory memory_;
    LongTermMemory long_term_;
    Compressor compressor_;

    json load_enabled() const;
    json load_summary() const;
    bool save_summary(const json& record);
    json compact_locked(const json& enabled, const ContextBudget& budget);
    json assemble_locked(bool compact, const json& query = json::object(),
                         const std::string& purpose = "understand");
    json recall_locked(const json& query, const std::string& purpose);
};

} // namespace mwb
