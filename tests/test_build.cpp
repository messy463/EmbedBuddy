// ============================================================
// 构建引擎测试（真实执行，不是 mock）
//   编译：g++ -std=c++17 -O1 -static -Isrc -Iinclude tests/test_build.cpp src/build.cpp src/llm.cpp src/tools.cpp src/diagram.cpp src/periph.cpp src/project.cpp -o tests/test_build.exe -lwinhttp -lws2_32
//   运行：tests/test_build.exe            仅跑确定性用例（不调用大模型）
//         tests/test_build.exe --llm      额外跑「真实大模型修复」用例（需要 config.json 中的 key）
//
// 覆盖：
//   T1 工具链 / 固件包探测
//   T2 正确 STM32 工程 → 真实编译 + 链接 + ELF/HEX/BIN/MAP + 资源占用
//   T3 注入语法错误 → 诊断定位（文件/行号）→ 修复 → 重新编译通过
//   T4 缺少链接脚本/启动文件 → 明确失败（不伪造成功）
//   T5 工具链不存在 → 明确失败；降级语法检查也不允许冒充真实构建成功
//   T6 （--llm）真实调用大模型完成 编译失败→补丁→重新编译 闭环
// ============================================================
#include "build.h"
#include "common.h"
#include "llm.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

using namespace mwb;
namespace fs = std::filesystem;

static int passed = 0, failed = 0;

static std::string read_text(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return "";
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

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

static std::string one_line(const std::string& s, size_t limit = 160) {
    std::string out;
    for (char c : s) {
        if (c == '\n' || c == '\r') { out += ' '; continue; }
        out += c;
        if (out.size() >= limit) break;
    }
    return out;
}

// 与 firmware_codegen 生成结构一致的 STM32 LED 工程
static SourceFiles led_project() {
    SourceFiles f;
    f["src/main.c"] = R"SRC(#include "stm32f1xx_hal.h"

void SystemClock_Config(void);
void Error_Handler(void);

#define LED_PORT GPIOC
#define LED_PIN  GPIO_PIN_13

int main(void) {
    HAL_Init();
    SystemClock_Config();

    GPIO_InitTypeDef gpio = {0};
    __HAL_RCC_GPIOC_CLK_ENABLE();
    gpio.Pin = LED_PIN;
    gpio.Mode = GPIO_MODE_OUTPUT_PP;
    gpio.Pull = GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(LED_PORT, &gpio);

    while (1) {
        HAL_GPIO_TogglePin(LED_PORT, LED_PIN);
        HAL_Delay(500);
    }
}

void SystemClock_Config(void) {
    RCC_OscInitTypeDef osc = {0};
    RCC_ClkInitTypeDef clk = {0};
    osc.OscillatorType = RCC_OSCILLATORTYPE_HSE;
    osc.HSEState = RCC_HSE_ON;
    osc.HSEPredivValue = RCC_HSE_PREDIV_DIV1;
    osc.HSIState = RCC_HSI_ON;
    osc.PLL.PLLState = RCC_PLL_ON;
    osc.PLL.PLLSource = RCC_PLLSOURCE_HSE;
    osc.PLL.PLLMUL = RCC_PLL_MUL9;
    if (HAL_RCC_OscConfig(&osc) != HAL_OK) Error_Handler();
    clk.ClockType = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK | RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
    clk.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
    clk.AHBCLKDivider = RCC_SYSCLK_DIV1;
    clk.APB1CLKDivider = RCC_HCLK_DIV2;
    clk.APB2CLKDivider = RCC_HCLK_DIV1;
    if (HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_2) != HAL_OK) Error_Handler();
}

void Error_Handler(void) { __disable_irq(); while (1) {} }
)SRC";
    return f;
}

// 人为注入语法错误：函数调用参数之间缺少逗号
static SourceFiles broken_project() {
    SourceFiles f = led_project();
    std::string bad = "HAL_GPIO_TogglePin(LED_PORT, LED_PIN);";
    std::string wrong = "HAL_GPIO_TogglePin(LED_PORT LED_PIN);";
    size_t p = f["src/main.c"].find(bad);
    if (p != std::string::npos) f["src/main.c"].replace(p, bad.size(), wrong);
    return f;
}

static BuildOptions mk_opt(const std::string& id, int fix_rounds = 3) {
    BuildOptions o;
    o.task_id = id;
    o.platform = "stm32";
    o.mcu = "STM32F103C8T6";
    o.workdir = "output/" + id + "/build";
    o.max_fix_rounds = fix_rounds;
    o.per_cmd_timeout_ms = 60000;
    o.total_timeout_ms = 180000;
    return o;
}

static void print_result(const BuildResult& r) {
    std::cout << "        策略=" << r.strategy
              << " 等级=" << verify_level_key(r.level)
              << " ok=" << (r.ok ? "true" : "false")
              << " 尝试=" << r.attempts
              << " 修复轮次=" << r.fix_rounds
              << " 错误=" << r.errors
              << " 警告=" << r.warnings
              << " 耗时=" << r.duration_ms << "ms\n";
    if (!r.artifacts.empty()) {
        std::cout << "        产物: ";
        for (auto& a : r.artifacts)
            std::cout << a.value("name", "") << "(" << a.value("size", 0LL) << "B) ";
        std::cout << "\n";
    }
    if (r.flash.contains("used"))
        std::cout << "        Flash=" << r.flash.value("used", 0LL) << "B/"
                  << r.flash.value("limit", 0LL) << "B  RAM="
                  << r.ram.value("used", 0LL) << "B/" << r.ram.value("limit", 0LL) << "B\n";
    if (!r.error.empty()) std::cout << "        失败原因: " << one_line(r.error, 220) << "\n";
    if (!r.diagnostics.empty()) {
        std::cout << "        诊断首条: ";
        const auto& d = r.diagnostics.front();
        std::cout << d.file << ":" << d.line << " [" << d.severity << "] " << one_line(d.message, 140) << "\n";
    }
}

// 确定性修复：补上缺失的逗号（模拟 AI 的补丁效果，用于无网络场景）
static bool fix_comma(SourceFiles& files, const std::vector<Diagnostic>& diags,
                      int round, std::string& summary) {
    (void)diags;
    auto it = files.find("src/main.c");
    if (it == files.end()) return false;
    const std::string bad = "HAL_GPIO_TogglePin(LED_PORT LED_PIN);";
    size_t p = it->second.find(bad);
    if (p == std::string::npos) { summary = "未找到待修复片段"; return false; }
    it->second.replace(p, bad.size(), "HAL_GPIO_TogglePin(LED_PORT, LED_PIN);");
    summary = "第 " + std::to_string(round) + " 轮：补全 HAL_GPIO_TogglePin 缺失逗号（测试用确定性修复）";
    return true;
}

int main(int argc, char** argv) {
    bool live_llm = false;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--llm") live_llm = true;
    }

    std::cout << "=== MiniEmbedBuddy 构建引擎测试 ===\n\n";

    // ---------------- T1 工具链 / 固件包 ----------------
    std::cout << "[T1] 工具链与固件包探测\n";
    Toolchain tc = detect_toolchain();
    FirmwarePackage fw = find_cubef1("STM32F103C8T6");
    std::cout << "        arm gcc : " << (tc.arm_gcc.empty() ? "(未找到)" : tc.arm_gcc) << "\n";
    std::cout << "        version : " << tc.arm_version << "\n";
    std::cout << "        objcopy : " << (tc.arm_objcopy.empty() ? "(未找到)" : "ok") << "\n";
    std::cout << "        host cc : " << tc.host_cc << "\n";
    std::cout << "        cmake   : " << (tc.cmake.empty() ? "(未找到)" : tc.cmake) << "\n";
    std::cout << "        make    : " << (tc.make.empty() ? "(未找到)" : tc.make) << "\n";
    std::cout << "        CubeF1  : " << (fw.root.empty() ? "(未找到)" : fw.root) << "\n";
    check(tc.arm_ok(), "检测到 Arm GNU Toolchain");
    check(!tc.arm_version.empty(), "能读取编译器版本");
    check(!tc.arm_objcopy.empty(), "检测到 arm-none-eabi-objcopy");
    check(fw.valid(), "检测到完整 STM32CubeF1 固件包", fw.missing.empty() ? "" : fw.missing.front());
    check(fw.linker.find("STM32F103XB_FLASH.ld") != std::string::npos, "定位到链接脚本");
    check(fw.startup.find("startup_stm32f103xb.s") != std::string::npos, "定位到启动文件");

    check(utf8_sanitize(std::string("\xff\xfe" "ok")) == "??ok", "非法 UTF-8 被清洗");
    {
        std::string fake = "C:/x/src/main.c:12:5: error: expected ';' before '}' token\n"
                           "undefined reference to `HAL_Init'\n";
        auto ds = parse_diagnostics(fake, "");
        check(ds.size() >= 2, "诊断解析：识别编译错误与链接错误");
        bool found = false;
        for (auto& d : ds)
            if (d.file == "C:/x/src/main.c" && d.line == 12 && d.severity == "error") found = true;
        check(found, "诊断解析：文件与行号正确");
    }
    {
        const std::string log =
            "C:/tools/ld.exe: C:/lib/libc.a(close.o): warning: _close is not implemented\n"
            "(.text._write+0x10): warning: _write is not implemented\n"
            " warning: fw.elf has a LOAD segment with RWX permissions\n"
            "C:/tools/ld.exe: C:/lib/libc.a(close.o): note: garbage collection may discard this code\n"
            "C:/tools/ld.exe: error: unrecognized option\n"
            " warning: fw.elf has a LOAD segment with RWX permissions\n";
        const auto ds = parse_diagnostics(log, "");
        int warnings = 0, notes = 0, errors = 0;
        for (const auto& d : ds) {
            warnings += d.severity == "warning";
            notes += d.severity == "note";
            errors += d.severity == "error";
        }
        check(warnings == 3 && notes == 1 && errors == 1 && ds.size() == 5,
              "诊断解析：保留链接器警告与提示等级，去除重复行");
    }

    if (!tc.arm_ok() || !fw.valid()) {
        std::cout << "\n[SKIP] 缺少 Arm GNU Toolchain 或 STM32CubeF1，后续真实构建用例不执行\n";
        std::cout << "\n结果: " << passed << " 通过, " << failed << " 失败\n";
        return failed == 0 ? 0 : 1;
    }

    // ---------------- T2 正确工程真实编译 ----------------
    std::cout << "\n[T2] 正确 STM32 工程 → 真实编译/链接/产物\n";
    {
        BuildEngine engine;
        BuildOptions o = mk_opt("test_build_ok");
        BuildResult r = engine.run(led_project(), o);
        print_result(r);
        check(r.ok, "构建判定为成功", one_line(r.error));
        check(r.level == VerifyLevel::artifacts, "验证等级达到 artifacts（ELF/HEX/BIN/MAP）",
              verify_level_key(r.level));
        check(r.artifacts.size() >= 3, "产物数量 >= 3");
        bool elf = false, hex = false, bin = false, map = false;
        for (auto& a : r.artifacts) {
            std::string n = a.value("name", "");
            if (n == "fw.elf") elf = a.value("size", 0LL) > 0;
            if (n == "fw.hex") hex = a.value("size", 0LL) > 0;
            if (n == "fw.bin") bin = a.value("size", 0LL) > 0;
            if (n == "fw.map") map = a.value("size", 0LL) > 0;
        }
        check(elf && hex && bin && map, "ELF/HEX/BIN/MAP 均已生成且非空");
        check(r.flash.value("used", 0LL) > 0, "读取到 Flash 使用量",
              std::to_string(r.flash.value("used", 0LL)));
        check(r.ram.value("used", 0LL) > 0, "读取到 RAM 使用量",
              std::to_string(r.ram.value("used", 0LL)));
        check(fs::exists("output/test_build_ok/build/build_report.md"), "生成验证报告（Markdown）");
        check(fs::exists("output/test_build_ok/build/build_log.txt"), "生成完整构建日志");
        check(r.scaffold.count("startup_stm32f103xb.s") == 1, "输出启动文件脚手架");
        check(r.scaffold.count("STM32F103XB_FLASH.ld") == 1, "输出链接脚本脚手架");
        std::string md = read_text("output/test_build_ok/build/build_report.md");
        check(md.find("烧录") != std::string::npos && md.find("未执行") != std::string::npos,
              "报告中如实标注烧录/真机验证未执行");
    }

    // ---------------- T3 语法错误 → 定位 → 修复 → 重新编译 ----------------
    std::cout << "\n[T3] 注入语法错误 → 诊断定位 → 修复 → 重新编译\n";
    {
        BuildEngine engine;
        engine.set_repair(nullptr);   // 先验证「失败必须如实报告」
        BuildOptions o = mk_opt("test_build_fail");
        BuildResult bad = engine.run(broken_project(), o);
        print_result(bad);
        check(!bad.ok, "错误代码构建必须失败（不允许伪成功）");
        check(bad.errors > 0, "统计到编译错误");
        bool located = false;
        for (auto& d : bad.diagnostics)
            if (d.file.find("main.c") != std::string::npos && d.line > 0 &&
                (d.severity == "error" || d.severity == "fatal")) located = true;
        check(located, "错误被定位到文件与行号");
        check(bad.level < VerifyLevel::linked, "失败时验证等级不高于 compiled",
              verify_level_key(bad.level));

        BuildEngine repair_engine;
        repair_engine.set_repair(fix_comma);
        BuildOptions o2 = mk_opt("test_build_repair", 3);
        BuildResult fixed = repair_engine.run(broken_project(), o2);
        print_result(fixed);
        check(fixed.fix_rounds >= 1, "执行了至少 1 轮自动修复");
        check(fixed.attempts >= 2, "修复后重新编译");
        check(fixed.ok, "修复后构建成功", one_line(fixed.error));
        check(fixed.level == VerifyLevel::artifacts, "修复后达到 artifacts 等级");
    }

    // ---------------- T4 缺少链接脚本 / 启动文件 ----------------
    std::cout << "\n[T4] 工程缺少链接文件 → 明确失败\n";
    {
        std::error_code ec;
        fs::create_directories("output/_empty_fw_pkg", ec);
        BuildEngine engine;
        engine.set_repair(nullptr);
        BuildOptions o = mk_opt("test_missing_ld");
        o.cubefw_dir = fs::absolute("output/_empty_fw_pkg", ec).generic_string();
        BuildResult r = engine.run(led_project(), o);
        print_result(r);
        check(!r.ok, "缺少链接脚本时必须失败");
        check(!r.missing.empty(), "列出缺失项");
        bool mentions = r.error.find("链接脚本") != std::string::npos ||
                        r.error.find("启动文件") != std::string::npos;
        check(mentions, "失败原因指明缺少链接脚本/启动文件", one_line(r.error));
        check(r.level == VerifyLevel::none, "验证等级为 none");
    }

    // ---------------- T5 工具链不存在 ----------------
    std::cout << "\n[T5] 工具链不存在 → 明确失败\n";
    {
        BuildEngine engine;
        engine.set_repair(nullptr);
        BuildOptions o = mk_opt("test_no_tc");
        o.toolchain_dir = "Z:/no-such-arm-toolchain";
        o.allow_syntax_fallback = false;
        BuildResult r = engine.run(led_project(), o);
        print_result(r);
        check(!r.ok, "无工具链时构建失败");
        check(r.level == VerifyLevel::none, "验证等级为 none");
        bool mentions = r.error.find("工具链") != std::string::npos ||
                        r.error.find("Arm GNU") != std::string::npos ||
                        r.error.find("toolchain") != std::string::npos;
        check(mentions, "失败原因指明工具链缺失", one_line(r.error));
        check(!r.missing.empty(), "缺失项列表非空");

        // 允许降级语法检查时：可以做语法检查，但绝不允许标记为真实构建成功
        BuildOptions o2 = mk_opt("test_no_tc_degraded");
        o2.toolchain_dir = "Z:/no-such-arm-toolchain";
        o2.allow_syntax_fallback = true;
        o2.require_real_build = true;
        BuildResult r2 = engine.run(led_project(), o2);
        print_result(r2);
        check(r2.level == VerifyLevel::syntax, "降级路径只到语法检查等级",
              verify_level_key(r2.level));
        check(!r2.real_build || r2.level < VerifyLevel::linked, "降级路径不声称真实构建通过");
        check(!r2.ok, "STM32 要求真实构建时，降级结果不能判定为成功");
        bool honest = r2.error.find("语法检查") != std::string::npos ||
                      r2.error.find("真实") != std::string::npos;
        check(honest, "失败原因说明仅完成语法检查", one_line(r2.error));
    }

    // ---------------- T7 构建分析工具 ----------------
    std::cout << "\n[T7] 构建分析工具（build_error_analyze）\n";
    {
        ToolRegistry reg;
        check(reg.names().size() == 16, "工具注册表含 16 个工具",
              std::to_string(reg.names().size()));
        Tool* an = reg.get("build_error_analyze");
        check(an != nullptr, "build_error_analyze 已注册");
        check(reg.get("project_scan") != nullptr && reg.get("project_apply") != nullptr,
              "工程修改工具已注册");
        if (an) {
            ToolResult ar = an->run(json{{"task_id", "test_build_fail"}, {"use_llm", false}});
            check(ar.ok, "分析工具可解析失败构建日志", one_line(ar.error));
            check(ar.data.value("errors", 0) > 0, "分析出编译错误数",
                  std::to_string(ar.data.value("errors", 0)));
            check(ar.data.contains("diagnostics") && ar.data["diagnostics"].size() > 0,
                  "返回结构化诊断列表");
        }
    }

    // ---------------- T8 外部构建方式（CMake 策略） ----------------
    std::cout << "\n[T8] 外部构建方式（CMake 策略，验证工具链探测与调用）\n";
    {
        Toolchain tc2 = detect_toolchain();
        if (tc2.cmake.empty() || tc2.ninja.empty()) {
            std::cout << "        [SKIP] 未安装 cmake/ninja\n";
        } else {
            SourceFiles files;
            files["CMakeLists.txt"] =
                "cmake_minimum_required(VERSION 3.20)\n"
                "project(mwb_probe C)\n"
                "add_library(mwb_probe STATIC lib.c)\n";
            files["lib.c"] = "int mwb_add(int a, int b) { return a + b; }\n";
            BuildEngine engine;
            BuildOptions o = mk_opt("test_build_cmake");
            o.strategy_override = "cmake";
            BuildResult r = engine.run(files, o);
            print_result(r);
            check(r.strategy == "cmake", "选择 CMake 构建策略", r.strategy);
            check(r.ok, "CMake 构建成功（arm-none-eabi-gcc 工具链文件生效）", one_line(r.error));
            check(r.level == VerifyLevel::compiled, "CMake 静态库构建只标记为 compiled（未声称链接固件）",
                  verify_level_key(r.level));
            check(r.artifacts.empty(), "未把 CMake 探测产物误当固件产物");
        }
    }

    // ---------------- T6 真实大模型修复（可选） ----------------
    if (live_llm) {
        std::cout << "\n[T6] 真实大模型修复闭环（--llm）\n";
        if (!LlmClient::enabled()) {
            std::cout << "        [SKIP] 大模型未启用\n";
        } else {
            BuildEngine engine;   // 默认 repair_ = llm_repair
            BuildOptions o = mk_opt("test_build_llm", 3);
            BuildResult r = engine.run(broken_project(), o);
            print_result(r);
            for (auto& a : r.attempt_log)
                std::cout << "        attempt " << a.index << " " << a.action
                          << " ok=" << a.ok << " note=" << one_line(a.note, 160) << "\n";
            check(r.fix_rounds >= 1, "大模型完成至少 1 轮修复");
            check(r.ok, "大模型修复后构建成功", one_line(r.error));
            check(r.level == VerifyLevel::artifacts, "大模型修复后达到 artifacts 等级");
        }
    }

    std::cout << "\n结果: " << passed << " 通过, " << failed << " 失败\n";
    return failed == 0 ? 0 : 1;
}
