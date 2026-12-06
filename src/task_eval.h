#pragma once
// ============================================================
// 任务成功判定（纯函数，便于单元测试）
// 固件/导入工程要求编译通过；显式 source_export 模式要求源码+README+ZIP
// 真实落盘，编译验证结论独立保存，不将源码交付冒充固件可烧录。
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
