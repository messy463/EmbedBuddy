#pragma once
// ============================================================
// 现有工程导入 · 确定性代码理解 · 跨文件补丁 · Diff
//
// 设计要点：
//  - 导入 = 复制到 output/<project>/input（原工程只读，不被直接修改）
//  - ZIP 解压前先校验条目名（拒绝绝对路径/盘符/..），解压后再次校验
//  - 代码理解为确定性解析（文件索引、include 依赖、函数/宏符号、外设使用），
//    作为大模型的上下文，而不是让模型凭空猜测
//  - 修改以最小补丁表示（find/replace + 新文件），应用前校验唯一性与范围
// ============================================================
#include "common.h"
#include <map>
#include <string>
#include <vector>

namespace mwb {

struct ProjectFileInfo {
    std::string path;       // 相对路径（正斜杠）
    std::string kind;       // source / header / asm / build / config / doc / other
    long long size = 0;
    int lines = 0;
    json to_json() const;
};

struct ProjectSymbol {
    std::string name;
    std::string kind;       // function / prototype / macro
    std::string file;
    int line = 0;
    std::string signature;
    json to_json() const;
};

struct ProjectIndex {
    std::string root;          // 工程目录（相对路径）
    std::string name;
    std::string mcu = "STM32F103C8T6";
    std::string platform = "stm32";
    std::string build_system;  // cmake / stm32cubeide / keil / makefile / platformio / unknown
    std::vector<ProjectFileInfo> files;
    std::vector<ProjectSymbol> symbols;
    json headers = json::object();          // 文件 -> 本地头文件列表
    json peripheral_usage = json::object(); // 外设 -> 使用文件列表
    std::vector<std::string> build_files;
    bool has_startup = false;
    bool has_linker = false;
    bool has_hal_conf = false;
    json to_json() const;
    std::string summary() const;
};

// ---------------- 导入 ----------------
// source: 本地目录或 ZIP 路径；dest_root: output/<project_id>
// 成功后工程位于 dest_root/input
bool import_project_files(const std::string& source, bool is_zip,
                          const std::string& dest_root,
                          std::string& error, json& info);

// ---------------- 扫描 / 读取 ----------------
ProjectIndex scan_project(const std::string& project_dir);
std::vector<std::string> list_project_files(const std::string& project_dir);
std::map<std::string, std::string> read_project_text(
    const std::string& project_dir,
    const std::vector<std::string>& only = {});
bool write_project_file(const std::string& project_dir, const std::string& rel,
                        const std::string& content, std::string& error);
bool copy_project_dir(const std::string& src, const std::string& dst, std::string& error);
bool project_path_ok(const std::string& rel);   // 相对路径安全检查（供文件接口使用）

// ---------------- 修改计划 ----------------
struct FilePatch {
    std::string file;
    std::string find;
    std::string replace;
    std::string reason;
};
struct NewFileSpec {
    std::string path;
    std::string content;
    std::string reason;
};
struct EditPlan {
    bool supported = true;
    std::string analysis;
    std::string reason;         // supported=false 时的限制说明
    std::string risk;
    std::vector<FilePatch> patches;
    std::vector<NewFileSpec> new_files;
    std::vector<std::string> files;
    json to_json() const;
    std::string summary() const;
    json apply_report = json::object();   // 应用结果
};

bool parse_edit_plan(const json& j, EditPlan& plan, std::string& error);
bool validate_edit_plan(const EditPlan& plan,
                        const std::map<std::string, std::string>& files,
                        std::string& error);
bool apply_edit_plan(std::map<std::string, std::string>& files, const EditPlan& plan,
                     std::string& error, json* report = nullptr);

// ---------------- Diff ----------------
std::string unified_diff(const std::string& path, const std::string& before,
                         const std::string& after);
std::string build_diff(const std::map<std::string, std::string>& before,
                       const std::map<std::string, std::string>& after);

// ---------------- 需求合理性（确定性拦截） ----------------
bool instruction_allowed(const std::string& instruction, const ProjectIndex& index,
                         std::string& reason);

// ---------------- 大模型上下文 ----------------
std::string project_context_for_llm(const ProjectIndex& index,
                                    const std::map<std::string, std::string>& files,
                                    size_t max_chars = 24000);

} // namespace mwb
