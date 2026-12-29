// Arduino 多板型 / 模板生成 / 语法检查 / 图纸与 BOM 回归
// 编译：g++ -std=c++17 -O1 -pthread -Isrc -Iinclude tests/test_arduino.cpp
//   src/tools.cpp src/diagram.cpp src/build.cpp src/llm.cpp src/periph.cpp src/project.cpp -o tests/test_arduino
#include "arduino_boards.h"
#include "arduino_gen.h"
#include "build.h"
#include "common.h"
#include "diagram.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <string>

using namespace mwb;
namespace fs = std::filesystem;

static int passed = 0, failed = 0;
static void check(bool cond, const std::string& name, const std::string& extra = "") {
    if (cond) { ++passed; std::cout << "  [PASS] " << name << "\n"; }
    else {
        ++failed;
        std::cout << "  [FAIL] " << name;
        if (!extra.empty()) std::cout << "  -> " << extra;
        std::cout << "\n";
    }
}

static bool has(const std::string& s, const std::string& needle) {
    return s.find(needle) != std::string::npos;
}

static json assigns_have(const json& assigns, const std::string& pin) {
    for (const auto& a : assigns)
        if (a.value("pin", "") == pin) return a;
    return json();
}

int main() {
    std::cout << "=== Arduino 多板型与外设模板测试 ===\n";

    const json uno = find_board("ATmega328P");
    const json nano = find_board("Arduino Nano");
    const json mega = find_board("ATmega2560");
    check(uno.value("name", "") == "Arduino Uno", "ATmega328P 仍解析为 Arduino Uno");
    check(nano.value("name", "") == "Arduino Nano", "Arduino Nano 解析正确");
    check(mega.value("name", "") == "Arduino Mega 2560", "ATmega2560 解析为 Mega 2560");
    check(uno["analog_pins"].size() == 6, "Uno 模拟口 A0-A5");
    check(nano["analog_pins"].size() == 8, "Nano 模拟口 A0-A7");
    check(mega["digital_pins"].size() == 54, "Mega 数字口 D0-D53");
    check(mega["analog_pins"].size() == 16, "Mega 模拟口 A0-A15");
    check(arduino_fqbn("Arduino Nano") == "arduino:avr:nano", "Nano FQBN");
    check(arduino_fqbn("ATmega2560") == "arduino:avr:mega", "Mega FQBN");
    check(arduino_fqbn("ATmega328P") == "arduino:avr:uno", "Uno FQBN");
    check(arduino_i2c_sda(uno) == "A4" && arduino_i2c_scl(uno) == "A5", "Uno I2C 引脚");
    check(arduino_i2c_sda(mega) == "D20" && arduino_i2c_scl(mega) == "D21", "Mega I2C 引脚");
    check(arduino_pin_is_pwm(uno, "D9") && !arduino_pin_is_pwm(uno, "D8"), "Uno PWM 脚");
    check(arduino_pin_is_pwm(mega, "D44") && arduino_pin_exists(mega, "D53"), "Mega PWM/数字脚");
    check(!arduino_pin_exists(uno, "D20"), "Uno 不存在 D20");
    check(arduino_gpio_number(mega, "A0") == 54, "Mega A0 编号为 54");
    check(arduino_gpio_number(nano, "A6") == 20, "Nano A6 编号为 20");

    ToolRegistry tools;
    auto* codegen = tools.get("firmware_codegen");
    auto* pins = tools.get("pin_validate");
    auto* docs = tools.get("hardware_doc_generator");
    auto* bom = tools.get("bom_generator");
    auto* assemble = tools.get("project_assemble");
    auto* compile = tools.get("compile_invoker");
    check(codegen && pins && docs && bom && assemble && compile, "工具注册完整");

    struct Case {
        std::string id;
        std::string mcu;
        std::string logic;
        json features;
        std::string expect_src;
        std::string expect_pin;
    };
    const std::vector<Case> cases = {
        {"uno_pwm", "ATmega328P", "pwm_breath", json::array({"pwm", "led"}), "analogWrite", "D9"},
        {"nano_adc", "Arduino Nano", "adc_serial", json::array({"adc", "usart"}), "analogRead", "A0"},
        {"mega_ultra", "ATmega2560", "ultrasonic_serial", json::array({"ultrasonic", "usart"}), "pulseIn", "D7"},
        {"uno_servo", "ATmega328P", "servo", json::array({"servo"}), "Servo.h", "D9"},
        {"mega_oled", "ATmega2560", "oled_i2c", json::array({"oled"}), "Wire.h", "D20"},
        {"nano_relay", "Arduino Nano", "relay", json::array({"relay"}), "RELAY_PIN", "D7"},
        {"uno_motor", "ATmega328P", "motor_pwm", json::array({"motor", "pwm"}), "analogWrite", "D5"},
        {"uno_blink", "ATmega328P", "led_blink", json::array({"led"}), "digitalWrite", "D13"},
    };

    for (const auto& c : cases) {
        json spec = {{"platform", "arduino"}, {"mcu", c.mcu}, {"logic", c.logic},
                     {"features", c.features}, {"original_request", c.id},
                     {"params", {{"period_ms", 500}, {"baudrate", 115200}}}};
        const json board = find_board(c.mcu);
        spec["assigns"] = arduino_default_assigns(board, c.logic, spec);
        auto gen = codegen->run({{"platform", "arduino"}, {"mcu", c.mcu}, {"spec", spec}});
        check(gen.ok, c.id + " 代码生成成功", gen.error);
        std::string source;
        json codefiles = json::array();
        for (const auto& f : gen.files) {
            source += f.second;
            codefiles.push_back({{"name", f.first}, {"content", f.second}});
        }
        check(has(source, c.expect_src), c.id + " 源码包含 " + c.expect_src);
        check(!assigns_have(spec["assigns"], c.expect_pin).is_null(), c.id + " 分配引脚 " + c.expect_pin);

        auto validated = pins->run({{"mcu", c.mcu}, {"assigns", spec["assigns"]}, {"spec", spec}});
        bool pin_error = false;
        for (const auto& item : validated.data)
            if (item.value("level", "") == "error") pin_error = true;
        check(validated.ok && !pin_error, c.id + " 引脚校验通过", validated.output);

        auto doc = docs->run({{"mcu", c.mcu}, {"assigns", spec["assigns"]}, {"spec", spec}, {"codefiles", codefiles}});
        std::map<std::string, std::string> files;
        for (const auto& f : doc.files) files[f.first] = f.second;
        check(doc.ok && files.count("wiring.md") && files.count("wiring.svg") && files.count("circuit.svg"),
              c.id + " 接线图/电路图已生成", doc.error);
        check(has(files["wiring.md"], board.value("name", "")) && has(files["wiring.svg"], c.expect_pin),
              c.id + " 图纸反映板型与真实引脚");
        check(!has(files["wiring.svg"], "D99") && !has(files["circuit.svg"], "PA0"),
              c.id + " 图纸未编造无关引脚");

        auto bom_r = bom->run({{"platform", "arduino"}, {"mcu", c.mcu}, {"assigns", spec["assigns"]}, {"spec", spec}});
        std::string bom_md;
        for (const auto& f : bom_r.files) if (f.first == "bom.md") bom_md = f.second;
        check(bom_r.ok && has(bom_md, board.value("name", "")), c.id + " BOM 使用对应板型", bom_md.substr(0, 80));

        json assembled_in = json::array();
        for (const auto& f : gen.files) assembled_in.push_back({{"name", f.first}, {"content", f.second}});
        auto assembled = assemble->run({{"platform", "arduino"}, {"mcu", c.mcu}, {"codefiles", assembled_in}});
        std::map<std::string, std::string> pack;
        for (const auto& f : assembled.files) pack[f.first] = f.second;
        check(assembled.ok && pack.count("platformio.ini") && pack.count("Arduino/MiniEmbedBuddy/MiniEmbedBuddy.ino"),
              c.id + " 工程组装完成");
        check(has(pack["platformio.ini"], board.value("pio_board", "")), c.id + " platformio.ini 板型匹配",
              pack["platformio.ini"]);
        check(has(pack["README.md"], board.value("name", "").find("Nano") != std::string::npos ? "Nano" :
                                     board.value("name", "").find("Mega") != std::string::npos ? "Mega" : "Uno"),
              c.id + " README 写明板型");
        if (c.logic == "ultrasonic_serial" || c.logic == "oled_i2c") {
            check(pack.count("Arduino/MiniEmbedBuddy/hcsr04.cpp") || pack.count("Arduino/MiniEmbedBuddy/ssd1306.cpp"),
                  c.id + " 辅助源文件进入 sketch 目录");
        }

        auto built = compile->run({{"platform", "arduino"}, {"mcu", c.mcu},
                                   {"task_id", std::string("arduino_") + c.id},
                                   {"codefiles", assembled_in}, {"source_export", true}});
        check(built.data.value("success", false) || built.data.value("level", "") == "syntax" ||
                  built.data.value("level", "") == "compiled" || built.data.value("level", "") == "linked" ||
                  built.data.value("level", "") == "artifacts",
              c.id + " 语法/编译检查通过", built.output + built.error);
    }

    auto bad = pins->run({{"mcu", "ATmega328P"},
                          {"assigns", json::array({{{"name", "led"}, {"pin", "D20"}, {"type", "digital"}}})}});
    bool saw_error = false;
    for (const auto& item : bad.data)
        if (item.value("level", "") == "error") saw_error = true;
    check(saw_error, "Uno 上的 D20 被判定为非法引脚");

    auto pwm_bad = pins->run({{"mcu", "ATmega328P"},
                              {"assigns", json::array({{{"name", "led"}, {"pin", "D8"}, {"type", "pwm"}}})}});
    saw_error = false;
    for (const auto& item : pwm_bad.data)
        if (item.value("level", "") == "error") saw_error = true;
    check(saw_error, "Uno D8 不能作为 PWM 输出");

    std::cout << "\n通过 " << passed << "，失败 " << failed << "\n";
    return failed ? 1 : 0;
}
