// No-key coursework templates: match the five prompt classes and generate firmware
// plus diagram inputs from the same assigns the pipeline draws.
//   g++ -std=c++17 -O1 -Isrc -Iinclude tests/test_coursework.cpp src/periph.cpp src/diagram.cpp -o tests/test_coursework
#include "coursework.h"
#include "diagram.h"
#include "periph.h"

#include <iostream>
#include <string>
#include <utility>

using namespace mwb;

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

static const char* kind_name(CourseworkKind kind) {
    switch (kind) {
    case CourseworkKind::KeyHold: return "key_hold";
    case CourseworkKind::KeyToggle: return "key_toggle";
    case CourseworkKind::Buzzer: return "buzzer_drive";
    case CourseworkKind::UsartPeriodic: return "usart_periodic";
    case CourseworkKind::DhtPrint: return "dht_print";
    default: return "none";
    }
}

static void expect_kind(const std::string& input, CourseworkKind kind, const std::string& platform) {
    const auto hit = match_coursework(input);
    check(hit.kind == kind && hit.platform == platform, input,
          std::string(kind_name(hit.kind)) + " / " + hit.platform);
}

static std::string file_of(const GeneratedProject& project, const std::string& name) {
    auto it = project.files.find(name);
    return it == project.files.end() ? "" : it->second;
}

static json codefiles_of(const GeneratedProject& project) {
    json files = json::array();
    for (const auto& f : project.files)
        files.push_back({{"name", f.first}, {"content", f.second}});
    return files;
}

static bool assign_has(const json& assigns, const std::string& pin) {
    for (const auto& a : assigns)
        if (a.value("pin", "") == pin) return true;
    return false;
}

static GeneratedProject stm32_component(const std::string& input, const CourseworkHit& hit) {
    json params = {{"period_ms", hit.period_ms}, {"baudrate", hit.baud}};
    if (!hit.payload.empty()) params["text"] = hit.payload;
    ComponentSpec spec;
    if (!build_component_spec(hit.mcu, "stm32", hit.features, params, input, spec))
        return {};
    auto* backend = find_platform(spec.mcu);
    std::vector<PeriphIssue> issues;
    if (!backend || !backend->assign(spec, issues)) return {};
    for (const auto& issue : issues)
        if (issue.severity == "error") return {};
    return generate_from_spec(spec);
}

static GeneratedProject stm32_legacy(const CourseworkHit& hit) {
    json spec = {{"logic", hit.logic},
                 {"params", {{"period_ms", hit.period_ms}, {"baudrate", hit.baud}, {"text", hit.payload}}},
                 {"assigns", coursework_assigns(hit)}};
    return generate_stm32_spl_template(spec);
}

static json board_for(const std::string& platform) {
    if (platform == "arduino") return {{"name", "Arduino Uno"}, {"mcu", "ATmega328P"}, {"voltage", "5V"}};
    if (platform == "esp32") return {{"name", "ESP32 DevKit"}, {"mcu", "ESP32"}, {"voltage", "3.3V"}};
    return {{"name", "STM32F103C8T6 Blue Pill"}, {"mcu", "STM32F103C8T6"}, {"voltage", "3.3V"}};
}

static void check_diagrams(const std::string& label, const json& proposed, const json& codefiles,
                           const json& board, const std::string& pin) {
    const auto hardware = resolve_hardware_connections(proposed, codefiles, board, json::object());
    const auto assigns = hardware.value("assigns", json::array());
    check(assign_has(assigns, pin), label + " resolved pin " + pin);
    const auto diagrams = generate_diagrams(assigns, board, json::object());
    check(!diagrams.first.empty() && diagrams.first.find(pin) != std::string::npos,
          label + " wiring.svg contains " + pin);
    check(!diagrams.second.empty() && diagrams.second.find(pin) != std::string::npos,
          label + " circuit.svg contains " + pin);
    std::string wiring = "# 硬件接线说明\n";
    for (const auto& a : assigns)
        wiring += a.value("name", "") + " " + a.value("pin", "") + " " + a.value("device_pin", "") + "\n";
    check(wiring.find(pin) != std::string::npos, label + " wiring.md contains " + pin);
}

int main() {
    std::cout << "=== coursework template match ===\n";
    expect_kind("按键按下时点亮 LED，松开熄灭", CourseworkKind::KeyHold, "stm32");
    expect_kind("STM32F103C8T6 按钮按下点亮，松开熄灭", CourseworkKind::KeyHold, "stm32");
    expect_kind("Arduino 按键按下时点亮 LED，松开熄灭", CourseworkKind::KeyHold, "arduino");
    expect_kind("ESP32 按键按住点亮LED，松开熄灭", CourseworkKind::KeyHold, "esp32");
    expect_kind("press the button to light the LED and release to turn it off", CourseworkKind::KeyHold, "stm32");

    expect_kind("按下点亮，再按熄灭", CourseworkKind::KeyToggle, "stm32");
    expect_kind("按键按下点亮，再按一下熄灭", CourseworkKind::KeyToggle, "stm32");
    expect_kind("STM32 按键按下翻转LED", CourseworkKind::KeyToggle, "stm32");
    expect_kind("Arduino 按键切换 LED", CourseworkKind::KeyToggle, "arduino");
    expect_kind("press again to toggle the LED", CourseworkKind::KeyToggle, "stm32");

    expect_kind("stm32生成蜂鸣器驱动", CourseworkKind::Buzzer, "stm32");
    expect_kind("STM32F103C8T6 蜂鸣器驱动", CourseworkKind::Buzzer, "stm32");
    expect_kind("Arduino 蜂鸣器驱动", CourseworkKind::Buzzer, "arduino");
    expect_kind("ESP32 有源蜂鸣器", CourseworkKind::Buzzer, "esp32");
    expect_kind("stm32 buzzer driver", CourseworkKind::Buzzer, "stm32");

    expect_kind("串口每秒发送 hello", CourseworkKind::UsartPeriodic, "stm32");
    expect_kind("STM32 USART每秒发送 hello", CourseworkKind::UsartPeriodic, "stm32");
    expect_kind("Arduino 串口每秒打印 hello", CourseworkKind::UsartPeriodic, "arduino");
    expect_kind("ESP32 串口每1秒发送 hi", CourseworkKind::UsartPeriodic, "esp32");

    expect_kind("DHT11 串口打印", CourseworkKind::DhtPrint, "stm32");
    expect_kind("STM32 DHT11读取并通过串口打印温湿度", CourseworkKind::DhtPrint, "stm32");
    expect_kind("Arduino DHT11 串口打印温度", CourseworkKind::DhtPrint, "arduino");
    expect_kind("DHT11 serial print", CourseworkKind::DhtPrint, "stm32");

    const char* stay_custom[] = {
        "STM32F103C8T6生成DHT11独立驱动",
        "STM32按键驱动",
        "STM32 USART1收到A点亮LED，收到B熄灭LED",
        "STM32 LED每100ms闪烁，USART1每1s发送状态",
        "STM32 PA1 LED每500ms闪烁",
        "STM32温湿度采集，通过USART1输出",
        "STM32 MPU6050 I2C采样",
        "Arduino D6 LED每500ms闪烁",
        "Arduino Uno串口接收命令控制LED",
        "STM32 LED常亮",
        "STM32F407VGT6 按键按下时点亮 LED，松开熄灭",
        "STM32 DHT11温湿度高于35度开启蜂鸣器报警",
        "STM32按键中断控制LED，每次按下翻转，通过USART1输出当前状态",
    };
    for (const char* text : stay_custom)
        expect_kind(text, CourseworkKind::None, "stm32");

    auto hello = match_coursework("串口每秒发送 hello");
    check(hello.period_ms == 1000 && hello.payload == "hello", "periodic hello is 1000 ms");
    auto hi = match_coursework("ESP32 串口每1秒发送 hi");
    check(hi.period_ms == 1000 && hi.payload == "hi" && hi.platform == "esp32", "ESP32 payload hi");

    std::cout << "\n=== STM32 firmware and diagrams ===\n";
    const json stm_board = board_for("stm32");
    {
        const std::string input = "按键按下时点亮 LED，松开熄灭";
        const auto hit = match_coursework(input);
        json params = {{"period_ms", hit.period_ms}, {"baudrate", hit.baud}};
        ComponentSpec spec;
        const bool built = build_component_spec(hit.mcu, "stm32", hit.features, params, input, spec);
        check(built && spec.logic == "key_hold", "hold logic key_hold", spec.logic);
        bool exti = false;
        for (const auto& c : spec.components) exti = exti || c.id == "exti";
        check(!exti, "hold polls the button instead of a rising-edge interrupt");
        const auto project = stm32_component(input, hit);
        const auto periph = file_of(project, "Core/Src/mwb_periph.c");
        const auto config = file_of(project, "Core/Inc/mwb_config.h");
        check(periph.find("MWB_LED_Write(MWB_KEY_Level())") != std::string::npos, "hold writes LED from key level");
        check(periph.find("MWB_LED_Toggle") == std::string::npos, "hold does not toggle in the peripheral loop");
        check(config.find("MWB_LED_ACTIVE_LOW 1U") != std::string::npos, "PC13 stays active-low");
        check(file_of(project, "README.md").find("未烧录") != std::string::npos, "hold readme does not claim flashing");
        auto* backend = find_platform("STM32F103C8T6");
        std::vector<PeriphIssue> issues;
        backend->assign(spec, issues);
        const auto led_assigns = assigns_from_spec(spec);
        check_diagrams("hold", led_assigns, codefiles_of(project), stm_board, "PC13");
        check_diagrams("hold key", led_assigns, codefiles_of(project), stm_board, "PB5");
        const auto resolved = resolve_hardware_connections(led_assigns, codefiles_of(project), stm_board, json::object());
        bool saw_pc13 = false;
        for (const auto& a : resolved.value("assigns", json::array())) {
            if (a.value("pin", "") != "PC13") continue;
            const auto name = a.value("name", "");
            if (name != "LED" && name != "led") continue;
            saw_pc13 = true;
            const auto desc = a.value("desc", "");
            check(a.value("active_low", false) == true, "hold PC13 assign active_low");
            check(a.value("device_pin", "") == "K", "hold PC13 wiring role is cathode");
            check(desc.find("低电平点亮") != std::string::npos, "hold wiring.md text is active-low");
            check(desc.find("高电平点亮") == std::string::npos, "hold wiring.md text is not high-active");
        }
        check(saw_pc13, "hold resolved a PC13 LED assign");
        const auto circuit = generate_diagrams(resolved.value("assigns", json::array()), stm_board).second;
        check(circuit.find("低电平点亮；K接GPIO") != std::string::npos, "hold circuit.svg draws active-low LED");
        check(circuit.find("高电平点亮") == std::string::npos, "hold circuit.svg does not label the LED high-active");
    }
    {
        const std::string input = "按下点亮，再按熄灭";
        const auto hit = match_coursework(input);
        const auto project = stm32_component(input, hit);
        ComponentSpec spec;
        json params = {{"period_ms", hit.period_ms}};
        build_component_spec(hit.mcu, "stm32", hit.features, params, input, spec);
        check(spec.logic == "exti_toggle", "toggle stays exti_toggle", spec.logic);
        check(file_of(project, "Core/Src/main.c").find("MWB_LED_Toggle") != std::string::npos, "toggle flips the LED");
        check_diagrams("toggle", assigns_from_spec(spec), codefiles_of(project), stm_board, "PC13");
    }
    {
        const auto hit = match_coursework("stm32生成蜂鸣器驱动");
        const auto project = stm32_legacy(hit);
        const auto main = file_of(project, "Core/Src/main.c");
        check(!project.files.empty(), "buzzer project is non-empty");
        check(file_of(project, "Core/Src/bsp_buzzer.c").find("MWB_Buzzer_Write") != std::string::npos,
              "standalone buzzer driver");
        check(main.find("MWB_Buzzer_Write") != std::string::npos && main.find("DHT11") == std::string::npos,
              "buzzer demo is not the DHT alarm");
        check(file_of(project, "README.md").find("未烧录") != std::string::npos, "buzzer readme does not claim flashing");
        const auto assigns = coursework_assigns(hit);
        check(assign_has(assigns, "PB1"), "buzzer assign PB1");
        check_diagrams("buzzer", assigns, codefiles_of(project), stm_board, "PB1");
    }
    {
        const std::string input = "串口每秒发送 hello";
        const auto hit = match_coursework(input);
        const auto project = stm32_component(input, hit);
        ComponentSpec spec;
        json params = {{"period_ms", hit.period_ms}, {"text", hit.payload}, {"baudrate", hit.baud}};
        build_component_spec(hit.mcu, "stm32", hit.features, params, input, spec);
        check(spec.logic == "usart_periodic", "periodic usart logic", spec.logic);
        check(spec.params.value("period_ms", 0) == 1000, "periodic usart period");
        const auto main = file_of(project, "Core/Src/main.c");
        const auto config = file_of(project, "Core/Inc/mwb_config.h");
        check(main.find("hello") != std::string::npos, "usart sends hello");
        check(config.find("MWB_PERIOD_MS 1000U") != std::string::npos, "usart period macro is 1 s");
        check(main.find("TryRead") == std::string::npos, "periodic send is not the echo loop");
        auto* backend = find_platform("STM32F103C8T6");
        std::vector<PeriphIssue> issues;
        backend->assign(spec, issues);
        check_diagrams("usart", assigns_from_spec(spec), codefiles_of(project), stm_board, "PA9");
    }
    {
        const auto hit = match_coursework("DHT11 串口打印");
        const auto project = stm32_legacy(hit);
        const auto main = file_of(project, "Core/Src/main.c");
        check(file_of(project, "Core/Src/bsp_dht11.c").find("MWB_DHT11_Read") != std::string::npos, "DHT11 driver");
        check(main.find("MWB_USART_Printf") != std::string::npos && main.find("MWB_Buzzer_Write") == std::string::npos,
              "DHT11 prints on USART without a buzzer");
        const auto assigns = coursework_assigns(hit);
        check(assign_has(assigns, "PB0") && assign_has(assigns, "PA9"), "DHT11 and USART assigns");
        check_diagrams("dht", assigns, codefiles_of(project), stm_board, "PB0");
        check_diagrams("dht usart", assigns, codefiles_of(project), stm_board, "PA9");
    }

    std::cout << "\n=== Arduino / ESP32 sketches ===\n";
    auto sketch_for = [](const std::string& input) {
        const auto hit = match_coursework(input);
        json spec = {{"logic", hit.logic}, {"platform", hit.platform},
                     {"params", {{"period_ms", hit.period_ms}, {"baudrate", hit.baud}, {"text", hit.payload}}},
                     {"assigns", coursework_assigns(hit)}};
        return std::make_pair(hit, arduino_sketch(spec));
    };
    {
        auto [hit, code] = sketch_for("Arduino 按键按下时点亮 LED，松开熄灭");
        check(code.find("digitalRead(KEY_PIN) == HIGH ? HIGH : LOW") != std::string::npos, "Arduino hold follows the pin");
        check(code.find("led_on = !led_on") == std::string::npos, "Arduino hold is not a toggle");
        check(code.find("未") == std::string::npos || code.find("not flashed") != std::string::npos,
              "Arduino sketch does not claim flashing");
        json files = json::array({{{"name", "src/main.ino"}, {"content", code}}});
        check_diagrams("arduino hold", coursework_assigns(hit), files, board_for("arduino"), "D13");
    }
    {
        auto [hit, code] = sketch_for("Arduino 蜂鸣器驱动");
        check(code.find("BUZZER_PIN") != std::string::npos && code.find("digitalWrite(BUZZER_PIN, HIGH)") != std::string::npos,
              "Arduino buzzer drives its pin");
        check_diagrams("arduino buzzer", coursework_assigns(hit), json::array({{{"name", "src/main.ino"}, {"content", code}}}),
                       board_for("arduino"), "D3");
    }
    {
        auto [hit, code] = sketch_for("Arduino 串口每秒打印 hello");
        check(code.find("Serial.println(\"hello\")") != std::string::npos && code.find("delay(1000)") != std::string::npos,
              "Arduino serial prints hello every second");
        check_diagrams("arduino serial", coursework_assigns(hit), json::array(), board_for("arduino"), "D1");
    }
    {
        auto [hit, code] = sketch_for("Arduino DHT11 串口打印温度");
        check(code.find("readTemperature") != std::string::npos && code.find("Serial.print") != std::string::npos,
              "Arduino DHT11 prints the reading");
        check(code.find("BUZZER") == std::string::npos, "Arduino DHT11 print has no buzzer");
        check_diagrams("arduino dht", coursework_assigns(hit), json::array(), board_for("arduino"), "D2");
    }
    {
        auto [hit, code] = sketch_for("ESP32 按键按住点亮LED，松开熄灭");
        check(code.find("LED_PIN = 2") != std::string::npos && code.find("KEY_PIN = 18") != std::string::npos,
              "ESP32 hold uses the existing onboard and key pins");
        json files = json::array({{{"name", "src/main.ino"}, {"content", code}}});
        check_diagrams("esp32 hold", coursework_assigns(hit), files, board_for("esp32"), "GPIO2");
    }

    std::cout << "\n" << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
