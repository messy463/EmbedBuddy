// ============================================================
// 外设组件引擎测试（组合 + 冲突检查 + 真实编译验证）
//   编译：g++ -std=c++17 -O1 -static -Isrc -Iinclude tests/test_periph.cpp src/periph.cpp src/build.cpp src/llm.cpp -o tests/test_periph.exe -lws2_32 -lwinhttp
//   运行：tests/test_periph.exe [--no-build]   （--no-build 只校验生成，不编译）
//
// 覆盖验收场景：
//   S1 GPIO 控制 LED 闪烁
//   S2 按键中断（EXTI）切换 LED 状态
//   S3 按键 + LED + USART1 状态输出组合工程
// 以及引脚/复用/中断/时钟冲突检查。
// ============================================================
#include "periph.h"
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

static std::string get_file(const GeneratedProject& p, const std::string& name) {
    auto it = p.files.find(name);
    return it == p.files.end() ? "" : it->second;
}

static bool build_project(const GeneratedProject& p, const std::string& task,
                          BuildResult& out) {
    SourceFiles files;
    for (const auto& kv : p.files) files[kv.first] = kv.second;
    BuildOptions opt;
    opt.task_id = task;
    opt.platform = "stm32";
    opt.mcu = "STM32F103C8T6";
    opt.max_fix_rounds = 2;
    BuildEngine engine;
    engine.set_repair(nullptr);   // 生成器有 bug 时应当直接暴露，而不是让 AI 掩盖
    out = engine.run(files, opt);
    return out.ok;
}

static bool has_error(const std::vector<PeriphIssue>& issues) {
    for (const auto& i : issues)
        if (i.severity == "error") return true;
    return false;
}

static std::string issue_codes(const std::vector<PeriphIssue>& issues) {
    std::string s;
    for (const auto& i : issues) {
        if (!s.empty()) s += ", ";
        s += i.code;
    }
    return s;
}

struct Scenario {
    std::string name;
    std::string input;
    json features;
    json params;
    std::string expect_logic;
    std::vector<std::string> expect_components;
    std::string task_id;
};

int main(int argc, char** argv) {
    bool do_build = true;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--no-build") do_build = false;
    }

    std::cout << "=== MiniEmbedBuddy 外设组件引擎测试 ===\n\n";

    // ---------------- T1 组件库 / 平台能力 ----------------
    std::cout << "[T1] 组件库与平台适配\n";
    {
        auto ids = ComponentLibrary::instance().ids();
        check(ids.size() == 6, "组件库包含 6 个外设组件", std::to_string(ids.size()));
        for (const char* want : {"gpio_out", "gpio_in", "exti", "usart", "timer", "pwm"})
            check(ComponentLibrary::instance().find(want) != nullptr,
                  std::string("组件库注册: ") + want);
        PlatformBackend* b = find_platform("STM32F103C8T6");
        check(b != nullptr, "STM32F103C8T6 匹配 STM32F1 平台后端");
        check(find_platform("ESP32") == nullptr, "未实现的平台返回空（预留扩展点）");
        json caps = peripherals_json("STM32F103C8T6");
        check(caps.contains("capabilities") &&
              caps["capabilities"]["pins"].size() > 30, "平台能力表包含引脚清单");
        check(caps["capabilities"]["usart"].size() == 3, "平台能力表包含 3 个 USART");
        json plats = platform_list_json();
        check(plats.size() >= 4 && plats[0]["implemented"] == true,
              "平台列表包含已实现与预留平台");
    }

    // ---------------- T2 需求解析 ----------------
    std::cout << "\n[T2] 自然语言需求 → 组件组合\n";
    std::vector<Scenario> scenarios = {
        {"S1", "GPIO 控制 LED 闪烁，间隔 500ms", json::array({"led"}),
         json{{"period_ms", 500}}, "blink", {"gpio_out"}, "periph_s1"},
        {"S2", "使用 STM32F103 实现按键中断控制 LED，每次按下切换 LED 状态",
         json::array({"led", "key"}), json{{"period_ms", 500}},
         "exti_toggle", {"gpio_out", "gpio_in", "exti"}, "periph_s2"},
        {"S3", "使用 STM32F103 实现按键控制 LED，每次按下切换 LED 状态，并通过 USART1 输出当前状态。",
         json::array({"led", "key", "usart"}), json{{"period_ms", 500}, {"baudrate", 115200}},
         "exti_toggle_report", {"gpio_out", "gpio_in", "exti", "usart"}, "periph_s3"},
    };

    std::vector<GeneratedProject> projects;
    for (const auto& sc : scenarios) {
        std::cout << "  场景 " << sc.name << "\n";
        ComponentSpec spec;
        bool ok = build_component_spec("STM32F103C8T6", "stm32",
                                       sc.features, sc.params, sc.input, spec);
        check(ok, sc.name + " 识别为组件化需求");
        if (!ok) continue;
        check(spec.logic == sc.expect_logic, sc.name + " 逻辑类型正确",
              spec.logic + " != " + sc.expect_logic);
        std::vector<std::string> got;
        for (const auto& c : spec.components) got.push_back(c.id);
        bool match = got == sc.expect_components;
        check(match, sc.name + " 组件集合正确", [&] {
            std::string s;
            for (auto& g : got) { if (!s.empty()) s += "+"; s += g; }
            return s;
        }());

        PlatformBackend* b = find_platform(spec.mcu);
        std::vector<PeriphIssue> issues;
        bool assigned = b && b->assign(spec, issues);
        check(assigned && !has_error(issues), sc.name + " 引脚/资源分配无错误",
              issue_codes(issues));
        auto vissues = validate_component_spec(spec);
        check(!has_error(vissues), sc.name + " 独立校验通过", issue_codes(vissues));

        // 引脚不冲突（EXTI 与 gpio_in 共用同一物理引脚属于设计内复用）
        std::map<std::string, std::string> pin_owner;
        bool dup = false;
        for (const auto& c : spec.components) {
            if (c.id == "exti") continue;
            if (!c.pins.is_object()) continue;
            for (auto it = c.pins.begin(); it != c.pins.end(); ++it) {
                if (!it.value().is_string()) continue;
                std::string pin = it.value().get<std::string>();
                if (pin_owner.count(pin)) dup = true;
                pin_owner[pin] = c.id;
            }
        }
        check(!dup, sc.name + " 生成后引脚无重复占用");

        GeneratedProject proj = generate_from_spec(spec);
        check(proj.files.size() >= 5, sc.name + " 生成工程文件数 >= 5",
              std::to_string(proj.files.size()));
        check(get_file(proj, "Core/Src/main.c").find("MWB_Periph_Init") != std::string::npos,
              sc.name + " main.c 调用统一外设初始化");
        check(get_file(proj, "PROJECT.md").find("引脚分配") != std::string::npos,
              sc.name + " 生成配置说明 PROJECT.md");
        projects.push_back(proj);

        // 场景特征断言
        if (sc.name == "S2") {
            std::string periph = get_file(proj, "Core/Src/bsp_key.c");
            check(periph.find("EXTI_GetITStatus") != std::string::npos,
                  "S2 生成 SPL EXTI 状态处理");
            check(periph.find("EXTI9_5_IRQHandler") != std::string::npos,
                  "S2 按键 PB5 使用 EXTI9_5 中断向量");
            check(get_file(proj, "Core/Src/main.c").find("MWB_LED_Toggle") != std::string::npos,
                  "S2 应用逻辑包含 LED 翻转");
        }
        if (sc.name == "S3") {
            std::string mainc = get_file(proj, "Core/Src/main.c");
            std::string periph = get_file(proj, "Core/Src/bsp_usart.c");
            check(mainc.find("MWB_USART_Printf") != std::string::npos,
                  "S3 生成 USART 状态输出");
            check(mainc.find("LED = %s") != std::string::npos,
                  "S3 输出 LED 当前状态");
            check(periph.find("USART1_IRQHandler") != std::string::npos,
                  "S3 生成 USART1 中断处理");
            check(periph.find("USART_ReceiveData") != std::string::npos,
                  "S3 支持 SPL 串口接收中断");
            check(get_file(proj, "Core/Inc/mwb_config.h").find("MWB_UART_BAUD") !=
                      std::string::npos,
                  "S3 配置头包含波特率");
        }
    }

    // ---------------- T3 真实编译验证 ----------------
    std::cout << "\n[T3] 标准库 Arm 语法检查；Keil 链接另由 keil_spl_acceptance.ps1 验证\n";
    if (!do_build) {
        std::cout << "  [SKIP] --no-build\n";
    } else {
        Toolchain tc = detect_toolchain();
        if (!tc.arm_ok()) {
            std::cout << "  [SKIP] 缺少 Arm GNU Toolchain\n";
        } else {
            for (size_t i = 0; i < projects.size() && i < scenarios.size(); ++i) {
                BuildResult br;
                bool ok = build_project(projects[i], scenarios[i].task_id, br);
                std::cout << "        " << scenarios[i].name << ": ok=" << (ok ? "true" : "false")
                          << " level=" << verify_level_key(br.level)
                          << " flash=" << br.flash.value("used", 0LL)
                          << " ram=" << br.ram.value("used", 0LL)
                          << " artifacts=" << br.artifacts.size() << "\n";
                if (!ok) std::cout << "        失败原因: " << one_line(br.error) << "\n";
                (void)ok;
                if (!br.missing.empty()) {
                    std::cout << "  [SKIP] SPL 官方库未配置\n";
                    continue;
                }
                check(br.level >= VerifyLevel::syntax && br.errors == 0,
                      scenarios[i].name + " 使用真实 SPL 通过 Arm 验证", one_line(br.error));
                if (br.level == VerifyLevel::artifacts)
                    check(br.ok && br.real_build && br.artifacts.size()==4,
                          scenarios[i].name + " 完整链接产物必须真实存在");
                else check(!br.ok && !br.real_build && br.artifacts.empty(),
                           scenarios[i].name + " 语法检查不冒充编译链接/烧录产物");
            }
        }
    }

    // ---------------- T4 冲突检查 ----------------
    std::cout << "\n[T4] 引脚 / 复用 / 中断 / 时钟冲突检查\n";
    {
        auto make = [](json features, json params) {
            ComponentSpec s;
            build_component_spec("STM32F103C8T6", "stm32", features, params,
                                 "按键控制 LED，USART1 输出状态", s);
            return s;
        };
        // 1) 引脚冲突：按键指定到 LED 的 PC13
        {
            ComponentSpec s = make(json::array({"led", "key"}),
                                   json{{"pins", {{"key", "PC13"}}}});
            std::vector<PeriphIssue> issues;
            bool ok = assign_component_pins(s, issues);
            check(!ok && has_error(issues), "引脚冲突被拒绝");
            bool has_conflict = false;
            for (auto& i : issues)
                if (i.code == "PIN_CONFLICT" && !i.suggestion.empty()) has_conflict = true;
            check(has_conflict, "冲突原因与修改建议均已给出");
        }
        // 2) 非法引脚
        {
            ComponentSpec s = make(json::array({"led"}),
                                   json{{"pins", {{"led", "PZ9"}}}});
            std::vector<PeriphIssue> issues;
            bool ok = assign_component_pins(s, issues);
            check(!ok && has_error(issues), "非法引脚被拒绝");
            bool invalid = false;
            for (auto& i : issues) if (i.code == "PIN_INVALID") invalid = true;
            check(invalid, "非法引脚错误码正确");
        }
        // 3) SWD 保留引脚
        {
            ComponentSpec s = make(json::array({"led"}),
                                   json{{"pins", {{"led", "PA13"}}}});
            std::vector<PeriphIssue> issues;
            bool ok = assign_component_pins(s, issues);
            check(!ok, "SWD 调试引脚被拒绝");
            bool reserved = false;
            for (auto& i : issues) if (i.code == "PIN_RESERVED") reserved = true;
            check(reserved, "SWD 引脚错误码正确");
        }
        // 4) 串口复用错误：USART1 却指定 PA2/PA3
        {
            ComponentSpec s = make(json::array({"led", "usart"}),
                                   json{{"pins", {{"tx", "PA2"}, {"rx", "PA3"}}}});
            std::vector<PeriphIssue> issues;
            bool ok = assign_component_pins(s, issues);
            check(!ok, "USART 引脚与复用映射不符被拒绝");
            bool mux = false;
            for (auto& i : issues) if (i.code == "PIN_MUX") mux = true;
            check(mux, "复用错误码正确");
        }
        // 5) 定时器与 PWM 争用同一 TIM
        {
            ComponentSpec s;
            build_component_spec("STM32F103C8T6", "stm32",
                                 json::array({"led", "timer", "pwm"}),
                                 json{{"period_ms", 500}}, "定时器 + PWM 呼吸灯", s);
            for (auto& c : s.components) {
                if (c.id == "timer") c.params["instance"] = "TIM3";
                if (c.id == "pwm") c.params["instance"] = "TIM3";
            }
            std::vector<PeriphIssue> issues;
            bool ok = assign_component_pins(s, issues);
            check(!ok, "同一定时器被定时器与 PWM 同时占用被拒绝");
            bool conflict = false;
            for (auto& i : issues)
                if (i.code == "PERIPH_CONFLICT" && !i.suggestion.empty()) conflict = true;
            check(conflict, "外设冲突错误码与建议正确");
        }
        // 6) PWM 通道非法
        {
            ComponentSpec s;
            build_component_spec("STM32F103C8T6", "stm32",
                                 json::array({"pwm"}), json::object(), "PWM 呼吸灯", s);
            if (!s.components.empty()) s.components[0].params["channel"] = 9;
            std::vector<PeriphIssue> issues;
            bool ok = assign_component_pins(s, issues);
            check(!ok, "非法 PWM 通道被拒绝");
            bool mux = false;
            for (auto& i : issues) if (i.code == "PIN_MUX") mux = true;
            check(mux, "PWM 通道错误码正确");
        }
        // 7) 定时周期超出 16 位定时器能力
        {
            ComponentSpec s;
            build_component_spec("STM32F103C8T6", "stm32",
                                 json::array({"timer"}),
                                 json{{"period_ms", 120000}},
                                 "每 120000ms 定时一次", s);
            std::vector<PeriphIssue> issues;
            assign_component_pins(s, issues);
            check(has_error(issues), "超长定时周期被拒绝");
            bool bad = false;
            for (auto& i : issues)
                if (i.code == "PARAM_INVALID" || i.code == "CLOCK_CONFLICT") bad = true;
            check(bad, "定时参数错误码正确");
        }
        // 8) 引脚复用检查：USART 与 PWM 抢同一引脚
        {
            ComponentSpec s = make(json::array({"led", "usart", "pwm"}),
                                   json{{"pins", {{"pwm", "PA9"}}}});
            std::vector<PeriphIssue> issues;
            assign_component_pins(s, issues);
            check(has_error(issues), "PWM 与 USART 抢同一引脚被拒绝");
        }
    }

    // ---------------- T5 其他实例 / 多定时器组合 ----------------
    std::cout << "\n[T5] 其他外设实例与多定时器组合\n";
    {
        // USART2 + 波特率解析
        ComponentSpec s2;
        bool ok2 = build_component_spec(
            "STM32F103C8T6", "stm32", json::array({"usart"}),
            json::object(), "通过 USART2 输出状态，波特率 9600", s2);
        check(ok2 && s2.has("usart"), "识别 USART2 需求");
        std::vector<PeriphIssue> issues2;
        assign_component_pins(s2, issues2);
        const ComponentInstance* u = s2.find("usart");
        check(u && u->params.value("instance", "") == "USART2", "串口实例为 USART2",
              u ? u->params.value("instance", "") : "");
        check(u && u->pins.value("tx", "") == "PA2" && u->pins.value("rx", "") == "PA3",
              "USART2 引脚为 PA2/PA3");
        check(u && u->params.value("baudrate", 0) == 9600, "波特率解析为 9600",
              u ? std::to_string(u->params.value("baudrate", 0)) : "");

        // PWM 换到 TIM2 CH2（PA1）+ 基础定时器 TIM4 并存
        ComponentSpec sp;
        build_component_spec("STM32F103C8T6", "stm32",
                             json::array({"led", "timer", "pwm"}),
                             json{{"period_ms", 100}, {"pwm_freq_hz", 2000}, {"pwm_duty_pct", 30}},
                             "定时器 100ms + TIM2 CH2 PWM 2kHz", sp);
        for (auto& c : sp.components) {
            if (c.id == "pwm") { c.params["instance"] = "TIM2"; c.params["channel"] = 2; }
            if (c.id == "timer") c.params["instance"] = "TIM4";
        }
        std::vector<PeriphIssue> ip;
        bool oks = assign_component_pins(sp, ip);
        check(oks && !has_error(ip), "TIM4 定时 + TIM2_CH2 PWM 组合分配成功", issue_codes(ip));
        const ComponentInstance* pwm = sp.find("pwm");
        check(pwm && pwm->pins.value("pwm", "") == "PA1", "TIM2 CH2 映射到 PA1");
        check(pwm && pwm->params.value("freq_hz", 0) == 2000, "PWM 频率 2kHz 生效");
        GeneratedProject proj = generate_from_spec(sp);
        check(get_file(proj, "Core/Inc/mwb_config.h").find("TIM2") != std::string::npos,
              "配置头包含 TIM2 PWM 实例");
        if (do_build) {
            Toolchain tc = detect_toolchain();
            if (tc.arm_ok()) {
                BuildResult br;
                bool okb = build_project(proj, "periph_multi", br);
                std::cout << "        multi: ok=" << (okb ? "true" : "false")
                          << " level=" << verify_level_key(br.level)
                          << " flash=" << br.flash.value("used", 0LL) << "\n";
                (void)okb;
                if (br.missing.empty())
            check(br.level >= VerifyLevel::syntax && br.errors == 0,
                          "多定时器组合通过真实 SPL Arm 语法检查", one_line(br.error));
            }
        }
    }

    std::cout << "\n结果: " << passed << " 通过, " << failed << " 失败\n";
    return failed == 0 ? 0 : 1;
}
