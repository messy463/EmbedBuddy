#pragma once
#include "common.h"
#include <optional>

namespace mwb {

// LLM 客户端：通过 Windows WinHTTP 直连 OpenAI 兼容接口（DeepSeek/Qwen/GLM）
// 提供「需求解析」与「DAG 规划」两个能力，失败返回 nullopt（调用方降级）
class LlmClient {
public:
    static bool enabled();                                    // 是否已启用且已配置 key
    static json config_status();                              // 配置状态（供前端展示）
    static std::optional<json> understand(const std::string& input,
                                          const json& history = json::array());  // 需求解析（可带历史上下文）
    static std::optional<json> plan(const json& spec, const json& tools); // DAG 规划
    static std::optional<json> summarize_datasheet(const std::string& text); // 芯片手册总结
    static std::optional<json> summarize_code(const std::string& code);      // 代码讲解
    static std::optional<std::string> fix_code(const std::string& code,
                                               const std::string& errors);   // 编译报错修复（返回修复后代码）
    static std::optional<json> repair_build(const json& files,
                                            const json& diagnostics,
                                            const std::string& info);        // 编译诊断 → 结构化补丁计划
    static std::optional<json> plan_edits(const std::string& instruction,
                                          const std::string& context);     // 现有工程 → 跨文件修改计划
    static std::optional<json> generate_project(const json& spec, const std::string& platform,
                                                const std::string& mcu);   // 一句话 → 多文件完整工程
    static std::optional<json> diagnose(const std::string& symptom,
                                        const json& candidates);             // 硬件故障诊断（返回排查步骤树）
    static std::optional<json> explain_line(const std::string& code, int line_no); // 代码行级讲解
    static json get_config();                 // 返回当前配置（key 打码）
    static bool update_config(const json& cfg); // 更新并保存配置
    static json test_connection();            // 测试连接
private:
    static json load_config();
    static std::optional<json> chat(const std::string& system, const std::string& user);
    static std::optional<std::string> chat_raw(const std::string& system, const std::string& user);
    static std::optional<json> extract_json(const std::string& text);
};

} // namespace mwb
