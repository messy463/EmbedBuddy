#pragma once
#include "common.h"
#include <mutex>
#include <vector>
#include <atomic>

namespace mwb {

// 个人项目学习库：持久化到 library.json，支持新建/查询/删除/从任务保存
class Library {
public:
    Library();
    json list() const;                      // 列出所有条目（摘要）
    json create(const json& entry);         // 新建条目，返回带 id 的完整条目
    json get(const std::string& id) const;  // 查看单个条目
    bool remove(const std::string& id);     // 删除条目
    json save_from_task(const json& task);  // 从任务状态 JSON 保存为学习库条目
private:
    void load();
    void persist() const;
    mutable std::mutex mtx_;
    std::vector<json> items_;
    std::atomic<int> seq_{0};
};

} // namespace mwb
