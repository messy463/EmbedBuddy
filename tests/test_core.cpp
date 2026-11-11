// MiniEmbedBuddy 核心单元测试：DAG 格式校验 / 依赖检查 / 循环依赖检测
// 编译：g++ -std=c++17 -Iinclude tests/test_core.cpp -o test_core.exe -static
#include "common.h"
#include "dag.h"
#include <iostream>
#include <algorithm>

using namespace mwb;

static int passed = 0, failed = 0;
static void check(bool cond, const std::string& name) {
    if (cond) { ++passed; std::cout << "  [PASS] " << name << "\n"; }
    else      { ++failed; std::cout << "  [FAIL] " << name << "\n"; }
}

// 构造一个「合法」的完整 DAG（与 fallback_dag 结构一致）
static std::vector<Step> make_valid_dag() {
    std::vector<Step> steps;
    int id = 0;
    auto add = [&](const std::string& tool, std::vector<int> deps = {}) {
        Step s; s.id = id++; s.tool = tool; s.deps = deps; steps.push_back(s);
    };
    add("require_parse");
    add("board_info_query");
    add("file_reader");
    add("pin_validate", {1});
    add("firmware_codegen", {3});
    add("hardware_doc_generator", {3});
    add("bom_generator", {3});
    add("compile_invoker", {4});
    add("project_assemble", {7, 5, 6});
    add("file_writer", {8});
    add("report_exporter", {9});
    return steps;
}

int main() {
    std::cout << "=== DAG 校验单元测试 ===\n";

    // 1. 合法 DAG 应通过
    {
        auto steps = make_valid_dag();
        check(validate_dag(steps), "合法 DAG 通过校验");
    }

    // 2. 循环依赖应被拒绝（project_assemble <-> file_writer 形成环）
    {
        auto steps = make_valid_dag();
        // file_writer(id=9) 已依赖 project_assemble(id=8)；再让 project_assemble 依赖 file_writer 形成环
        for (auto& s : steps)
            if (s.tool == "project_assemble") { s.deps.push_back(9); break; }
        check(!validate_dag(steps), "循环依赖被拒绝");
    }

    // 3. 自依赖应被拒绝
    {
        auto steps = make_valid_dag();
        for (auto& s : steps)
            if (s.tool == "pin_validate") { s.deps.push_back(3); break; }
        check(!validate_dag(steps), "自依赖被拒绝");
    }

    // 4. 依赖不存在的步骤 id 应被拒绝
    {
        auto steps = make_valid_dag();
        for (auto& s : steps)
            if (s.tool == "file_writer") { s.deps.push_back(999); break; }
        check(!validate_dag(steps), "依赖不存在的 id 被拒绝");
    }

    // 5. 缺少必需工具应被拒绝（删掉 bom_generator）
    {
        auto steps = make_valid_dag();
        steps.erase(std::remove_if(steps.begin(), steps.end(),
            [](const Step& s) { return s.tool == "bom_generator"; }), steps.end());
        check(!validate_dag(steps), "缺少必需工具被拒绝");
    }

    // 6. 必需依赖边缺失应被拒绝（project_assemble 不再依赖 compile_invoker）
    {
        auto steps = make_valid_dag();
        for (auto& s : steps)
            if (s.tool == "project_assemble") {
                s.deps.erase(std::remove(s.deps.begin(), s.deps.end(), 7), s.deps.end());
                break;
            }
        check(!validate_dag(steps), "缺失必需依赖边被拒绝");
    }

    std::cout << "\n=== 错误分类单元测试 ===\n";
    check(is_retryable_error("连接超时"), "临时错误（超时）可重试");
    check(is_retryable_error("网络错误"), "临时错误（网络）可重试");
    check(is_retryable_error("文件写入失败"), "临时错误（写入失败）可重试");
    check(!is_retryable_error("未识别的板卡型号: 树莓派"), "不可恢复错误（未识别）不重试");
    check(!is_retryable_error("不支持的 MCU"), "不可恢复错误（不支持）不重试");
    check(!is_retryable_error("参数非法"), "不可恢复错误（参数非法）不重试");
    check(!is_retryable_error("文件内容为空"), "不可恢复错误（内容为空）不重试");
    check(!is_retryable_error("当前固件模板尚未实现电机逻辑"), "不可恢复错误（尚未实现）不重试");

    std::cout << "\n结果: " << passed << " 通过, " << failed << " 失败\n";
    return failed == 0 ? 0 : 1;
}
