#pragma once
#include <string>
#include <vector>
#include <map>
#include <memory>
#include <cstdint>
#include "json.hpp"

namespace mwb {

using json = nlohmann::json;

// Truncate UTF-8 by bytes without splitting a character.
inline std::string utf8_prefix(const std::string& text, size_t limit) {
    if (text.size() <= limit) return text;
    while (limit > 0 && (static_cast<unsigned char>(text[limit]) & 0xc0) == 0x80) --limit;
    return text.substr(0, limit);
}

// 工具执行结果
struct ToolResult {
    bool ok = true;
    std::string error;
    std::string output;                                       // 文本结果（前端展示）
    std::vector<std::pair<std::string, std::string>> files;   // (文件名, 文件内容)
    json data;                                                // 附加结构化数据
};

// 工具抽象接口（技能插件化）
class Tool {
public:
    virtual ~Tool() = default;
    virtual std::string name() const = 0;
    virtual std::string description() const = 0;
    virtual ToolResult run(const json& args) = 0;
};

// 执行步骤（DAG 节点）
struct Step {
    int id = 0;
    std::string tool;            // 工具名（"require_parse" 为内核内置步骤）
    std::string title;           // 展示标题
    json args;
    std::vector<int> deps;       // 依赖的步骤 id（DAG 边）
    int layer = 0;               // 拓扑层（用于前端分层展示）
    std::string status = "pending";  // pending / running / done / failed / skipped
    std::string output;
    std::vector<std::pair<std::string, std::string>> files;
    json data;
};

// 事件（事件溯源：记录每一步做什么、结果如何，用于回放）
struct Event {
    long long ts = 0;            // 毫秒时间戳
    std::string type;            // plan / step_start / tool_call / step_done / step_fail / artifact
    int step_id = -1;
    std::string message;
    json payload;
};

// 任务（"一句话 -> 成品" 的执行载体）
struct Task {
    std::string id;
    std::string input;
    std::string platform;        // arduino / stm32 / esp32
    std::string mcu;             // 具体型号，如 STM32F103C8T6
    json spec;                   // 需求解析结果（外设、引脚、逻辑、参数）
    std::vector<Step> steps;     // DAG 节点
    std::vector<Event> events;   // 事件流
    std::string status = "running";
    std::string summary;
    bool need_confirm = false;   // 是否需要危险操作二次确认
    bool confirmed = false;      // 用户是否已确认
};

// 板卡信息查询（未知型号返回 null；实现在 tools.cpp）
json find_board(const std::string& mcu);

// 工具注册表（声明，实现在 tools.cpp）
class ToolRegistry {
public:
    ToolRegistry();
    void add(std::shared_ptr<Tool> t);
    Tool* get(const std::string& name);
    json list() const;
    std::vector<std::string> names() const;
private:
    std::map<std::string, std::shared_ptr<Tool>> tools_;
};

} // namespace mwb
