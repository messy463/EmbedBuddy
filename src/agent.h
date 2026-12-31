#pragma once
#include "common.h"
#include "memory.h"
#include "context_manager.h"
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

    std::string submit(const std::string& input, const json& conversation = json::array(),
                       const std::string& llm_key = std::string());    // ---- 现有工程导入与修改 ----
    std::string import_project(const std::string& source, bool is_zip, json& info);
    json project_info(const std::string& project_id);
    std::string submit_project(const std::string& project_id, const std::string& instruction,
                               const std::string& llm_key = std::string());
    bool revert_project(const std::string& task_id);   // 撤销修改（恢复导入快照）
    json workspace();                                  // 工作区：任务列表 + 已导入工程
    json project_files(const std::string& project_id); // 工程文件列表（优先 work 副本）
    std::string project_file(const std::string& project_id, const std::string& rel,
                             const std::string& base, bool& ok, std::string& err);
    json task_files(const std::string& task_id);       // 任务工作副本文件列表（Studio 用）
    std::string task_file(const std::string& task_id, const std::string& rel,
                          bool& ok, std::string& err);
    bool confirm(const std::string& task_id);  // 危险操作二次确认后继续执行
    bool cancel(const std::string& task_id);   // 取消任务（异步安全）
    json status(const std::string& task_id);
    json llm_config() const;
    json tools() const;
    json memory();                            // 会话记忆（多轮上下文）
    json diagnose(const std::string& symptom); // 硬件故障诊断（同步，供 /api/debug）

private:
    std::string next_task_id();      // 分配不与磁盘现有任务冲突的 ID
    std::string next_project_id();   // 分配不与磁盘现有工程冲突的 ID
    void run(Task task);
    void build_project_dag(Task& task);   // 工程修改任务步骤
    void understand(Task& task);   // 需求解析：识别 MCU/外设/逻辑/参数
    void plan(Task& task);         // LLM 规划优先，规则引擎降级
    bool build_llm_dag(Task& task, const json& dag);  // 用 LLM 输出的 DAG 构建步骤
    void build_fallback_dag(Task& task);              // 规则引擎硬编码 DAG 兜底
    void execute(Task& task);      // 反馈闭环循环调度（观察结果→重试/重规划→继续）
    void summarize(Task& task);    // 落盘日志与事件

    // ---- 反馈闭环与自动错误处理 ----
    Step* find_runnable_step(Task& task);      // 找依赖已满足的待执行步骤
    bool has_runnable_step(Task& task);
    void run_step(Task& task, Step& step, json& ctx);   // 执行单步（含有限重试）
    void inject_args(Task& task, Step& step, json& ctx);// 运行时注入工具参数
    void update_ctx(Step& step, json& ctx, const ToolResult& r); // 更新执行上下文
    bool classify_retryable(const std::string& tool, const std::string& err) const; // 错误分类
    bool replan(Task& task);                    // 重新规划（LLM 优先，规则兜底）
    bool skip_blocked_steps(Task& task);        // 规则兜底：跳过被失败阻塞的步骤
    bool merge_replan(Task& task, const json& dag); // 合并 LLM 重规划结果
    json build_replan_context(const Task& task); // 构建重规划上下文（当前状态）
    void mark_remaining_skipped(Task& task, const std::string& reason);
    bool is_cancelled(const Task& task) const;  // 轮询取消标志

    void emit(Task& task, const std::string& type, int step_id,
              const std::string& msg, const json& payload = json());
    void emit_tool_events(Task& task, Step& step, const json& data);  // 工具上报的构建事件
    void flush(const Task& t);
    bool is_dangerous(const std::string& input) const;  // 危险操作识别

    ToolRegistry tools_;
    std::mutex mtx_;
    std::map<std::string, Task> tasks_;
    std::map<std::string, json> projects_;   // project_id -> 工程元信息
    std::atomic<int> proj_seq_{0};
    SessionMemory memory_;
    ContextManager context_;
    std::atomic<int> seq_{0};
    std::mutex id_mtx_;          // 任务/工程 ID 分配串行化，避免多实例 ID 冲突
    std::mutex queue_mtx_;
    std::condition_variable queue_cv_;
    std::deque<Task> queue_;
    bool stopping_ = false;
    std::vector<std::thread> workers_;
    void enqueue(Task task);
};

} // namespace mwb
