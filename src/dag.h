#pragma once
#include "common.h"
#include <set>
#include <algorithm>
#include <vector>

namespace mwb {
// 错误分类：判断工具错误是否可重试（临时性错误可重试，参数/配置类错误不可恢复）
inline bool is_retryable_error(const std::string& err) {
    static const std::vector<std::string> unrecoverable = {
        "未识别", "不支持", "无法识别", "参数", "非法", "为空", "不存在",
        "需要", "尚未实现", "缺少", "必须", "禁止"
    };
    for (const auto& k : unrecoverable)
        if (err.find(k) != std::string::npos) return false;
    return true;   // 默认：临时性错误可重试
}

// Validate the LLM plan before executing any side effects.
inline bool validate_dag(std::vector<Step>& steps) {
    std::map<int, size_t> ids;
    std::map<std::string, int> tools;
    for (size_t i = 0; i < steps.size(); ++i) {
        if (!ids.emplace(steps[i].id, i).second || !tools.emplace(steps[i].tool, steps[i].id).second) return false;
    }
    const std::vector<std::pair<std::string, std::string>> edges = {
        {"pin_validate", "board_info_query"}, {"firmware_codegen", "pin_validate"},
        {"hardware_doc_generator", "pin_validate"}, {"bom_generator", "pin_validate"},
        {"compile_invoker", "firmware_codegen"},
        {"project_assemble", "compile_invoker"},
        {"project_assemble", "hardware_doc_generator"},
        {"project_assemble", "bom_generator"},
        {"file_writer", "project_assemble"},
        {"report_exporter", "file_writer"}
    };
    for (const auto& edge : edges) {
        if (!tools.count(edge.first) || !tools.count(edge.second)) return false;
        auto& deps = steps[ids.at(tools.at(edge.first))].deps;
        if (std::find(deps.begin(), deps.end(), tools.at(edge.second)) == deps.end()) return false;
    }
    std::set<int> done;
    while (done.size() < steps.size()) {
        bool progress = false;
        for (auto& step : steps) {
            if (done.count(step.id)) continue;
            int layer = 0;
            bool ready = true;
            for (int dep : step.deps) {
                if (!ids.count(dep) || dep == step.id) return false;
                if (!done.count(dep)) { ready = false; break; }
                layer = std::max(layer, steps[ids.at(dep)].layer + 1);
            }
            if (ready) { step.layer = layer; done.insert(step.id); progress = true; }
        }
        if (!progress) return false;
    }
    return true;
}
}
