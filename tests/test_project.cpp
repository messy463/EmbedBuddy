// ============================================================
// 现有工程导入 / 代码理解 / 补丁 / Diff / 回滚安全 测试
//   编译：g++ -std=c++17 -O1 -static -Isrc -Iinclude tests/test_project.cpp src/project.cpp src/build.cpp src/llm.cpp -o tests/test_project.exe -lws2_32 -lwinhttp
//   运行：tests/test_project.exe
// ============================================================
#include "project.h"
#include "build.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

using namespace mwb;
namespace fs = std::filesystem;

static int passed = 0, failed = 0;

static void check(bool cond, const std::string& name, const std::string& extra = "") {
    if (cond) {
        ++passed;
        std::cout << "  [PASS] " << name << "\n";
    } else {
        ++failed;
        std::cout << "  [FAIL] " << name;
        if (!extra.empty()) std::cout << "  -> " << extra;
        std::cout << "\n";
    }
}

static std::string one_line(const std::string& s, size_t limit = 200) {
    std::string out;
    for (char c : s) {
        if (c == '\n' || c == '\r') { out += ' '; continue; }
        out += c;
        if (out.size() >= limit) break;
    }
    return out;
}

// 构造一个只含 store 条目的最小 ZIP（用于测试路径穿越拦截）
static void put16(std::string& s, uint16_t v) {
    s.push_back((char)(v & 0xFF));
    s.push_back((char)((v >> 8) & 0xFF));
}
static void put32(std::string& s, uint32_t v) {
    for (int i = 0; i < 4; ++i) s.push_back((char)((v >> (8 * i)) & 0xFF));
}

static std::string make_store_zip(const std::vector<std::pair<std::string, std::string>>& entries) {
    std::string zip;
    std::vector<uint32_t> offsets;
    for (const auto& [name, content] : entries) {
        offsets.push_back((uint32_t)zip.size());
        put32(zip, 0x04034b50);
        put16(zip, 20);
        put16(zip, 0x0800);
        put16(zip, 0);
        put16(zip, 0);
        put16(zip, 0x21);
        put32(zip, 0);   // crc 不校验（仅测试解析）
        put32(zip, (uint32_t)content.size());
        put32(zip, (uint32_t)content.size());
        put16(zip, (uint16_t)name.size());
        put16(zip, 0);
        zip += name;
        zip += content;
    }
    size_t cd = zip.size();
    for (size_t i = 0; i < entries.size(); ++i) {
        put32(zip, 0x02014b50);
        put16(zip, 20);
        put16(zip, 20);
        put16(zip, 0x0800);
        put16(zip, 0);
        put16(zip, 0);
        put16(zip, 0x21);
        put32(zip, 0);
        put32(zip, (uint32_t)entries[i].second.size());
        put32(zip, (uint32_t)entries[i].second.size());
        put16(zip, (uint16_t)entries[i].first.size());
        put16(zip, 0);
        put16(zip, 0);
        put16(zip, 0);
        put16(zip, 0);
        put32(zip, 0);
        put32(zip, offsets[i]);
        zip += entries[i].first;
    }
    size_t cd_size = zip.size() - cd;
    put32(zip, 0x06054b50);
    put16(zip, 0);
    put16(zip, 0);
    put16(zip, (uint16_t)entries.size());
    put16(zip, (uint16_t)entries.size());
    put32(zip, (uint32_t)cd_size);
    put32(zip, (uint32_t)cd);
    put16(zip, 0);
    return zip;
}

int main() {
    std::cout << "=== MiniEmbedBuddy 现有工程导入/理解/修改 测试 ===\n\n";
    std::error_code ec;
    fs::create_directories("output", ec);

    // ---------------- T1 工程理解 ----------------
    std::cout << "[T1] 工程扫描与代码理解\n";
    ProjectIndex idx = scan_project("data/sample_project");
    check(idx.mcu == "STM32F103C8T6", "识别 MCU", idx.mcu);
    check(idx.build_system == "cmake", "识别构建体系", idx.build_system);
    check(idx.files.size() >= 6, "文件索引完整", std::to_string(idx.files.size()));
    bool has_main = false, has_led = false;
    for (const auto& f : idx.files) {
        if (f.path == "Core/Src/main.c") has_main = true;
        if (f.path == "Core/Inc/led.h") has_led = true;
    }
    check(has_main && has_led, "索引到源码与头文件");
    bool sym_ok = false;
    for (const auto& s : idx.symbols)
        if (s.name == "LED_Toggle" && s.file == "Core/Src/led.c" && s.line > 0) sym_ok = true;
    check(sym_ok, "函数符号定位（名称/文件/行号）");
    check(idx.headers.contains("Core/Src/main.c"), "识别 include 依赖");
    if (idx.headers.contains("Core/Src/main.c")) {
        auto arr = idx.headers["Core/Src/main.c"];
        bool h1 = false, h2 = false;
        for (auto& h : arr) {
            if (h == "Core/Inc/main.h") h1 = true;
            if (h == "Core/Inc/led.h") h2 = true;
        }
        check(h1 && h2, "头文件依赖解析（含目录搜索）");
    }
    bool gpio = false;
    for (auto it = idx.peripheral_usage.begin(); it != idx.peripheral_usage.end(); ++it)
        if (it.key().rfind("GPIO", 0) == 0) gpio = true;
    check(gpio, "识别外设使用（GPIO）");

    // ---------------- T2 目录导入 ----------------
    std::cout << "\n[T2] 目录导入（复制到授权工作目录）\n";
    fs::remove_all("output/test_proj", ec);
    std::string err;
    json info;
    bool ok = import_project_files("data/sample_project", false, "output/test_proj", err, info);
    check(ok, "目录导入成功", err);
    check(fs::exists("output/test_proj/input/Core/Src/main.c"), "工程已复制到 input/");
    check(fs::exists("data/sample_project/Core/Src/main.c"), "原始工程仍在（只读导入）");
    {
        const std::string source = "output/test_proj_local/本地工程";
        const std::string snapshot = "output/test_proj_local/snapshot";
        const std::string file = "Src/驱动.c";
        const std::string body = "int board_ready(void) { return 1; }\n";
        check(write_project_file(source, file, body, err), "写入中文文件名");
        check(import_project_files(source, false, snapshot, err, info), "从中文工程目录创建任务快照", err);
        const auto copied = read_project_text(snapshot + "/input");
        check(copied.count(file) && copied.at(file) == body, "中文源码在快照中的文件名与内容一致");
    }

    // ---------------- T3 ZIP 安全 ----------------
    std::cout << "\n[T3] ZIP 导入与路径穿越防护\n";
    {
        std::string zip = make_store_zip({{"good.c", "int a;\n"}});
        std::ofstream f("output/test_ok.zip", std::ios::binary);
        f.write(zip.data(), (std::streamsize)zip.size());
        f.close();
        json zi;
        std::string e2;
        bool zok = import_project_files("output/test_ok.zip", true, "output/test_zipok", e2, zi);
        check(zok, "合法 ZIP 导入成功", e2);
    }
    {
        std::string zip = make_store_zip({{"../evil.c", "int evil;\n"}, {"ok.c", "int ok;\n"}});
        std::ofstream f("output/test_bad.zip", std::ios::binary);
        f.write(zip.data(), (std::streamsize)zip.size());
        f.close();
        json zi;
        std::string e2;
        bool zok = import_project_files("output/test_bad.zip", true, "output/test_bad", e2, zi);
        check(!zok, "路径穿越 ZIP 被拒绝");
        check(e2.find("不安全") != std::string::npos || e2.find("穿越") != std::string::npos,
              "拒绝原因明确", e2);
        check(!fs::exists("output/test_bad/input/evil.c"), "越界文件未落盘");
    }

    // ---------------- T4 Diff ----------------
    std::cout << "\n[T4] 统一 Diff 生成\n";
    {
        std::string d = unified_diff("Core/Src/main.c",
                                     "int a;\nint b;\nint c;\n",
                                     "int a;\nint bee;\nint c;\n");
        check(d.find("--- a/Core/Src/main.c") != std::string::npos, "Diff 头正确");
        check(d.find("-int b;") != std::string::npos && d.find("+int bee;") != std::string::npos,
              "包含增删行");
        check(d.find(" int a;") != std::string::npos, "保留上下文行");
        check(unified_diff("x.c", "same\n", "same\n").empty(), "相同内容不产生 Diff");
    }

    // ---------------- T5 修改计划校验与应用 ----------------
    std::cout << "\n[T5] 最小补丁校验与应用\n";
    auto files = read_project_text("data/sample_project");
    check(!files.empty(), "读取工程源码", std::to_string(files.size()));
    EditPlan plan;
    plan.supported = true;
    plan.analysis = "测试：新增按键状态输出模块";
    plan.patches.push_back(FilePatch{
        "Core/Src/main.c",
        "#include \"led.h\"",
        "#include \"led.h\"\n#include \"app_status.h\"",
        "引入新模块"});
    plan.new_files.push_back(NewFileSpec{
        "Core/Inc/app_status.h",
        "#ifndef __APP_STATUS_H\n#define __APP_STATUS_H\nvoid App_Status_Init(void);\n#endif\n",
        "新增状态模块头文件"});
    plan.files = {"Core/Src/main.c", "Core/Inc/app_status.h"};
    check(validate_edit_plan(plan, files, err), "计划校验通过", err);
    auto after = files;
    json report;
    check(apply_edit_plan(after, plan, err, &report), "补丁应用成功", err);
    check(after.size() == files.size() + 1, "新增文件已加入");
    check(after["Core/Src/main.c"].find("app_status.h") != std::string::npos,
          "main.c 仅插入新 include");
    check(after["Core/Src/led.c"] == files["Core/Src/led.c"], "无关文件内容未变");
    check(report.value("patch_count", 0) == 1, "变更报告记录补丁数");

    {
        EditPlan bad;
        bad.patches.push_back(FilePatch{"Core/Src/main.c", "不存在的片段", "x", ""});
        check(!validate_edit_plan(bad, files, err), "不存在的片段被拒绝");
    }
    {
        EditPlan bad;
        std::string whole = files["Core/Src/led.c"];
        bad.patches.push_back(FilePatch{"Core/Src/led.c", whole, "replaced", ""});
        check(!validate_edit_plan(bad, files, err), "整文件重写被拒绝");
    }
    {
        EditPlan bad;
        bad.new_files.push_back(NewFileSpec{"../evil.h", "x", ""});
        check(!validate_edit_plan(bad, files, err), "非法新文件路径被拒绝");
    }
    {
        EditPlan bad;
        bad.patches.push_back(FilePatch{"Core/Src/main.c", "", "x", ""});
        check(!validate_edit_plan(bad, files, err), "空 find 片段被拒绝");
    }

    // ---------------- T5b 路径安全（Windows 特殊路径 / ADS / 保留名） ----------------
    std::cout << "\n[T5b] 导入路径安全\n";
    check(project_path_ok("Core/Src/main.c"), "普通相对路径允许");
    check(!project_path_ok("../config.json"), ".. 穿越拒绝");
    check(!project_path_ok("C:/Windows/win.ini"), "盘符绝对路径拒绝");
    check(!project_path_ok("\\\\server\\share\\x.c"), "UNC 路径拒绝");
    check(!project_path_ok("CON"), "Windows 保留名 CON 拒绝");
    check(!project_path_ok("aux.c"), "Windows 保留名 aux.c 拒绝");
    check(!project_path_ok("COM1.txt"), "Windows 保留名 COM1.txt 拒绝");
    check(!project_path_ok("a:b.c"), "NTFS 备用数据流（冒号）拒绝");
    check(!project_path_ok("trailing."), "尾部点拒绝");
    check(!project_path_ok("trailing "), "尾部空格拒绝");
    check(!project_path_ok("a//b.c"), "空路径段拒绝");
    check(!project_path_ok("bad<name>.c"), "Windows 非法字符拒绝");

    // ---------------- T5c 多补丁重叠 / 原子失败 ----------------
    std::cout << "\n[T5c] 多补丁冲突与原子回滚\n";
    {
        std::map<std::string, std::string> m = {{"a.c", "A C\n"}};
        EditPlan p;
        p.supported = true;
        p.patches = {
            FilePatch{"a.c", "A", "C", ""},
            FilePatch{"a.c", "C", "X", ""}};
        std::string e;
        check(validate_edit_plan(p, m, e), "非重叠补丁初始校验通过", e);
        auto before = m;
        check(!apply_edit_plan(m, p, e), "顺序应用互相干扰时应用失败", e);
        check(m == before, "应用失败后原文件未被部分修改");
        check(e.find("不唯一") != std::string::npos ||
              e.find("覆盖") != std::string::npos ||
              e.find("干扰") != std::string::npos,
              "失败原因说明补丁互相干扰", e);
    }
    {
        std::map<std::string, std::string> m = {{"b.c", "int value = 1;\n"}};
        EditPlan p;
        p.supported = true;
        p.patches = {
            FilePatch{"b.c", "value = 1;", "value = 2;", ""},
            FilePatch{"b.c", "1;", "3;", ""}};
        std::string e;
        check(!validate_edit_plan(p, m, e), "重叠补丁被拒绝");
        check(e.find("重叠") != std::string::npos, "失败原因指出重叠", e);
        auto before = m;
        check(!apply_edit_plan(m, p, e), "重叠补丁应用失败");
        check(m == before, "重叠补丁失败后文件未变");
    }
    {
        std::map<std::string, std::string> m = {{"c.c", "int a;\n"}};
        EditPlan p;
        p.supported = true;
        p.new_files = {
            NewFileSpec{"Core/Inc/dup.h", "#ifndef X\n#define X\n#endif\n", ""},
            NewFileSpec{"Core/Inc/dup.h", "#ifndef Y\n#define Y\n#endif\n", ""}};
        std::string e;
        check(!validate_edit_plan(p, m, e), "重复新增文件路径被拒绝");
    }

    // ---------------- T6 不合理需求拦截 ----------------
    std::cout << "\n[T6] 不合理需求拦截\n";
    {
        std::string reason;
        check(!instruction_allowed("把工程改成 ESP32 并删除所有文件", idx, reason),
              "换平台/删除工程被拒绝");
        check(!reason.empty(), "给出限制原因", reason);
        check(!instruction_allowed("把代码烧录到板子上", idx, reason), "烧录请求被拒绝");
        check(!instruction_allowed("好", idx, reason), "过短需求被拒绝");
        check(instruction_allowed("增加按键控制 LED 并通过串口输出状态", idx, reason),
              "合理需求被允许");
    }

    // ---------------- T7 修改后工程真实编译 ----------------
    std::cout << "\n[T7] 修改后工程真实编译\n";
    {
        Toolchain tc = detect_toolchain();
        FirmwarePackage fw = find_cubef1("STM32F103C8T6");
        if (!tc.arm_ok() || !fw.valid()) {
            std::cout << "  [SKIP] 缺少 Arm GNU Toolchain 或 STM32CubeF1\n";
        } else {
            // 让新增头文件被引用，保证参与编译
            auto build_files = after;
            build_files["Core/Src/main.c"] =
                "#include \"app_status.h\"\n" + build_files["Core/Src/main.c"];
            build_files["Core/Src/app_status.c"] =
                "#include \"app_status.h\"\nvoid App_Status_Init(void) { }\n";
            SourceFiles sf(build_files.begin(), build_files.end());
            BuildOptions opt;
            opt.task_id = "test_proj_build";
            opt.platform = "stm32";
            opt.mcu = "STM32F103C8T6";
            opt.strategy_override = "arm-direct";
            BuildEngine engine;
            engine.set_repair(nullptr);
            BuildResult br = engine.run(sf, opt);
            std::cout << "        ok=" << (br.ok ? "true" : "false")
                      << " level=" << verify_level_key(br.level)
                      << " flash=" << br.flash.value("used", 0LL)
                      << " ram=" << br.ram.value("used", 0LL) << "\n";
            check(br.ok, "修改后工程编译通过", one_line(br.error));
            check(br.level == VerifyLevel::artifacts, "达到产物等级",
                  verify_level_key(br.level));
        }
    }

    std::cout << "\n结果: " << passed << " 通过, " << failed << " 失败\n";
    return failed == 0 ? 0 : 1;
}
