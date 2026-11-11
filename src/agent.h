#pragma once
#include "common.h"
#include <mutex>
#include <map>
#include <atomic>
#include <optional>
#include <thread>
#include <condition_variable>
#include <deque>

namespace mwb {

// 智能体内核：需求解析 -> DAG 规划 -> 拓扑调度 -> 事件溯源 -> 汇总
class Agent {
public:
    Agent();
    ~Agent();

    std::string submit(const std::string& input);
    bool confirm(const std::string& task_id);  // 危险操作二次确认后继续执行
    json status(const std::string& task_id);
    json llm_config() const;
    json tools() const;
    json memory();                            // 会话记忆（多轮上下文）
    json diagnose(const std::string& symptom); // 硬件故障诊断（同步，供 /api/debug）

private:
    void run(Task task);
    void understand(Task& task);   // 需求解析：识别 MCU/外设/逻辑/参数
    void plan(Task& task);         // LLM 规划优先，规则引擎降级
    bool build_llm_dag(Task& task, const json& dag);  // 用 LLM 输出的 DAG 构建步骤
    void build_fallback_dag(Task& task);              // 规则引擎硬编码 DAG 兜底
    void execute(Task& task);      // 拓扑层调度 + 事件记录
    void summarize(Task& task);    // 落盘日志与事件

    void emit(Task& task, const std::string& type, int step_id,
              const std::string& msg, const json& payload = json());
    void flush(const Task& t);
    bool is_dangerous(const std::string& input) const;  // 危险操作识别

    ToolRegistry tools_;
    std::mutex mtx_;
    std::map<std::string, Task> tasks_;
    std::vector<json> memory_;     // 会话记忆（任务摘要）
    std::atomic<int> seq_{0};
    std::mutex queue_mtx_;
    std::condition_variable queue_cv_;
    std::deque<Task> queue_;
    bool stopping_ = false;
    std::vector<std::thread> workers_;
    void enqueue(Task task);
};

} // namespace mwb
