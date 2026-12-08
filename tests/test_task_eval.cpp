// ============================================================
// 任务成功判定单元测试（不依赖 LLM / 工具链 / 网络）
//   编译：g++ -std=c++17 -O1 -static -Isrc -Iinclude tests/test_task_eval.cpp src/task_eval.cpp -o tests/test_task_eval.exe
//   运行：tests/test_task_eval.exe
// ============================================================
#include "task_eval.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

using namespace mwb;
namespace fs = std::filesystem;

static int passed = 0, failed = 0;

static void check(bool cond, const std::string& name, const std::string& extra = "") {
    if (cond) { ++passed; std::cout << "  [PASS] " << name << "\n"; }
    else {
        ++failed;
        std::cout << "  [FAIL] " << name;
        if (!extra.empty()) std::cout << " -> " << extra;
        std::cout << "\n";
    }
}

static void write_file(const std::string& path, const std::string& content = "x") {
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream f(path, std::ios::binary);
    f << content;
}

static Step step(int id, const std::string& tool, const std::string& status,
                 json data = json::object()) {
    Step s;
    s.id = id;
    s.tool = tool;
    s.title = tool;
    s.status = status;
    s.data = std::move(data);
    return s;
}

static Task base_task(const std::string& out) {
    fs::remove_all(out);
    fs::create_directories(out + "/build");
    fs::create_directories(out + "/work/Core/Src");
    for (const char* n : {"fw.elf", "fw.hex", "fw.bin", "fw.map"})
        write_file(out + "/build/" + n, n);
    write_file(out + "/project.zip", "zip");
    Task t;
    t.id = fs::path(out).filename().string();
    t.platform = "stm32";
    t.mcu = "STM32F103C8T6";
    t.project_mode = false;
    t.steps = {
        step(0, "firmware_codegen", "done"),
        step(1, "project_assemble", "done"),
        step(2, "compile_invoker", "done",
             json{{"success", true}, {"level", "artifacts"},
                  {"flash", {{"used", 2796}, {"limit", 65536}}},
                  {"ram", {{"used", 1584}, {"limit", 20480}}},
                  {"artifacts", json::array({
                       json{{"name", "fw.elf"}}, json{{"name", "fw.hex"}},
                       json{{"name", "fw.bin"}}, json{{"name", "fw.map"}}})}}),
        step(3, "file_writer", "done"),
    };
    return t;
}

int main() {
    std::cout << "=== 任务成功判定测试 ===\n\n";
    const std::string dir = "output/test_verdict";
    std::error_code ec;

    // 1) 正常生成任务
    {
        Task t = base_task(dir);
        TaskVerdict v = evaluate_task_success(t, dir);
        check(v.ok, "全部步骤完成 + 产物存在 → 成功", v.reason);
    }
    // 2) skipped 不得成功
    {
        Task t = base_task(dir);
        t.steps[3].status = "skipped";
        TaskVerdict v = evaluate_task_success(t, dir);
        check(!v.ok, "存在 skipped 步骤 → 失败", v.reason);
        check(v.reason.find("被跳过") != std::string::npos, "失败原因包含 skipped 说明", v.reason);
    }
    // 3) pending 不得成功
    {
        Task t = base_task(dir);
        t.steps[3].status = "pending";
        TaskVerdict v = evaluate_task_success(t, dir);
        check(!v.ok, "存在 pending 步骤 → 失败", v.reason);
    }
    // 4) STM32 缺少编译步骤
    {
        Task t = base_task(dir);
        t.steps.erase(t.steps.begin() + 2);
        TaskVerdict v = evaluate_task_success(t, dir);
        check(!v.ok, "STM32 缺少 compile_invoker → 失败", v.reason);
        check(v.reason.find("compile_invoker") != std::string::npos, "原因指出缺少编译步骤", v.reason);
    }
    // 5) 编译失败
    {
        Task t = base_task(dir);
        t.steps[2].data = json{{"success", false}, {"level", "none"}, {"error", "syntax error"}};
        TaskVerdict v = evaluate_task_success(t, dir);
        check(!v.ok, "编译 success=false → 失败", v.reason);
        check(v.reason.find("编译未通过") != std::string::npos, "原因指出编译未通过", v.reason);
    }
    // 6) 等级不足（linked）
    {
        Task t = base_task(dir);
        t.steps[2].data = json{{"success", true}, {"level", "linked"},
                               {"artifacts", json::array()}};
        TaskVerdict v = evaluate_task_success(t, dir);
        check(!v.ok, "未达到 artifacts → 失败", v.reason);
        check(v.reason.find("产物等级") != std::string::npos, "原因指出产物等级", v.reason);
    }
    // 7) 产物文件缺失
    {
        Task t = base_task(dir);
        fs::remove(dir + "/build/fw.map");
        TaskVerdict v = evaluate_task_success(t, dir);
        check(!v.ok, "声明产物但文件不存在 → 失败", v.reason);
        check(v.reason.find("fw.map") != std::string::npos, "原因指出缺失产物名", v.reason);
    }
    // 8) 缺 ZIP
    {
        Task t = base_task(dir);
        fs::remove(dir + "/project.zip");
        TaskVerdict v = evaluate_task_success(t, dir);
        check(!v.ok, "缺少 project.zip → 失败", v.reason);
    }
    // 9) Arduino 语法级降级（允许 syntax，但必须完成）
    {
        fs::remove_all(dir);
        fs::create_directories(dir);
        write_file(dir + "/project.zip", "zip");
        Task t;
        t.platform = "arduino";
        t.mcu = "ATmega328P";
        t.steps = {
            step(0, "firmware_codegen", "done"),
            step(1, "project_assemble", "done"),
            step(2, "compile_invoker", "done",
                 json{{"success", true}, {"level", "syntax"}, {"real_build", false}}),
            step(3, "file_writer", "done"),
        };
        TaskVerdict v = evaluate_task_success(t, dir);
        check(v.ok, "Arduino 无真实工具链但语法检查通过 → 成功（如实降级）", v.reason);
    }
    // 10) 工程修改成功场景
    {
        Task t = base_task(dir);
        t.project_mode = true;
        t.steps = {
            step(0, "require_parse", "done"),
            step(1, "project_scan", "done"),
            step(2, "project_plan", "done"),
            step(3, "project_apply", "done"),
            step(4, "compile_invoker", "done",
                 json{{"success", true}, {"level", "artifacts"},
                      {"flash", {{"used", 2796}, {"limit", 65536}}},
                      {"ram", {{"used", 1584}, {"limit", 20480}}},
                      {"artifacts", json::array({
                           json{{"name", "fw.elf"}}, json{{"name", "fw.hex"}},
                           json{{"name", "fw.bin"}}, json{{"name", "fw.map"}}})}}),
            step(5, "project_export", "done"),
        };
        write_file(dir + "/work/Core/Src/main.c", "int main(void){return 0;}");
        write_file(dir + "/diff.patch", "--- a/x\n+++ b/x\n");
        write_file(dir + "/CHANGES.md", "# changes");
        write_file(dir + "/MODIFY_REPORT.md", "# report");
        t.spec = json{{"apply_result", {{"changed_files", json::array({"Core/Src/main.c"})}}}};
        TaskVerdict v = evaluate_task_success(t, dir);
        check(v.ok, "工程修改：步骤/产物/修改文件齐全 → 成功", v.reason);

        // 缺修改报告
        Task t2 = t;
        fs::remove(dir + "/MODIFY_REPORT.md");
        v = evaluate_task_success(t2, dir);
        check(!v.ok && v.reason.find("修改报告") != std::string::npos,
              "工程修改缺报告 → 失败", v.reason);
        write_file(dir + "/MODIFY_REPORT.md", "# report");

        // 修改后的文件不存在
        Task t3 = t;
        t3.spec = json{{"apply_result", {{"changed_files", json::array({"Core/Src/missing.c"})}}}};
        v = evaluate_task_success(t3, dir);
        check(!v.ok && v.reason.find("missing.c") != std::string::npos,
              "工程修改 changed_files 不存在 → 失败", v.reason);
    }
    // 11) 导出失败（project_export failed）
    {
        Task t = base_task(dir);
        t.project_mode = true;
        t.steps = {
            step(0, "require_parse", "done"),
            step(1, "project_scan", "done"),
            step(2, "project_plan", "done"),
            step(3, "project_apply", "done"),
            step(4, "compile_invoker", "done",
                 json{{"success", true}, {"level", "artifacts"},
                      {"flash", {{"used", 2796}, {"limit", 65536}}},
                      {"ram", {{"used", 1584}, {"limit", 20480}}},
                      {"artifacts", json::array({
                           json{{"name", "fw.elf"}}, json{{"name", "fw.hex"}},
                           json{{"name", "fw.bin"}}, json{{"name", "fw.map"}}})}}),
            step(5, "project_export", "failed"),
        };
        TaskVerdict v = evaluate_task_success(t, dir);
        check(!v.ok, "导出步骤 failed → 失败", v.reason);
    }

    // Source delivery is explicitly separate from firmware validation.
    {
        Task t = base_task(dir);
        t.spec["delivery"] = "source_export";
        t.steps[2].data = {{"success", false}, {"level", "none"}, {"error", "SPL SDK missing"}};
        t.steps[1].files = {{"Core/Src/main.c", "int main(void) { return 0; }"},
                            {"README.md", "# Keil integration"}};
        write_file(dir + "/project/Core/Src/main.c", t.steps[1].files[0].second);
        write_file(dir + "/project/README.md", t.steps[1].files[1].second);
        auto v = evaluate_task_success(t, dir);
        check(v.ok, "Source ZIP may be delivered while build success remains false", v.reason);
        t.steps[2].data["errors"]=1;
        v = evaluate_task_success(t, dir);
        check(!v.ok, "Known source compile/link errors must not become successful delivery", v.reason);
        t.steps[2].data["errors"]=0;
        t.spec["assigns"]=json::array({{{"name","led"},{"pin","PC13"}}});
        v=evaluate_task_success(t,dir);
        check(!v.ok && v.reason.find("图纸")!=std::string::npos,"Known hardware pins require actual diagram files",v.reason);
        for(const auto* name:{"wiring.svg","circuit.svg","wiring.md","hardware_connections.json"})write_file(dir+"/project/"+name,"hardware");
        v=evaluate_task_success(t,dir);
        check(v.ok,"Hardware delivery includes both diagrams and the connection table",v.reason);
        t.spec.erase("assigns");
        fs::remove(dir + "/project/README.md");
        v = evaluate_task_success(t, dir);
        check(!v.ok, "Source delivery requires an exported README.md", v.reason);
        t.spec.erase("delivery");
        v = evaluate_task_success(t, dir);
        check(!v.ok, "Legacy strict firmware mode still rejects unverified builds", v.reason);
    }
    fs::remove_all(dir, ec);
    std::cout << "\n结果: " << passed << " 通过, " << failed << " 失败\n";
    return failed ? 1 : 0;
}
