#pragma once
// ============================================================
// 任务成功判定（纯函数，便于单元测试）
// 只有所有步骤完成、关键产物真实存在、编译/导出均成功时才返回 ok。
// ============================================================
#include "common.h"

namespace mwb {

struct TaskVerdict {
    bool ok = false;
    std::string reason;   // 失败原因（面向用户，可包含多个分号分隔项）
};

// output_dir: 形如 output/task_12
TaskVerdict evaluate_task_success(const Task& task, const std::string& output_dir);

} // namespace mwb
