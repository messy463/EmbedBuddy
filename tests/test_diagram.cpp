// MiniEmbedBuddy 接线图 / 电路图单元测试
// 编译：g++ -std=c++17 -O1 -Isrc -Iinclude tests/test_diagram.cpp src/diagram.cpp -o tests/test_diagram
#include "diagram.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

using namespace mwb;
namespace fs = std::filesystem;

static int passed = 0, failed = 0;
static void check(bool cond, const std::string& name) {
    if (cond) { ++passed; std::cout << "  [PASS] " << name << "\n"; }
    else      { ++failed; std::cout << "  [FAIL] " << name << "\n"; }
}

static bool has(const std::string& s, const std::string& needle) {
    return s.find(needle) != std::string::npos;
}

static void write_file(const fs::path& p, const std::string& content) {
    fs::create_directories(p.parent_path());
    std::ofstream ofs(p, std::ios::binary);
    ofs << content;
}

static json board_uno() {
    return json{{"name", "Arduino Uno"}, {"mcu", "ATmega328P"}, {"voltage", "5V"}};
}
static json board_stm() {
    return json{{"name", "STM32F103C8T6 (Blue Pill)"}, {"mcu", "STM32F103C8T6"}, {"voltage", "3.3V"}};
}

int main() {
    std::cout << "=== 接线图 / 电路图生成测试 ===\n";
    const fs::path outdir = "tests/diagram_samples";

    // 1. LED 闪灯（Arduino Uno，规则引擎引脚）
    {
        json assigns = json::array({
            {{"name", "led"}, {"pin", "D13"}, {"type", "digital"}, {"voltage", "5V"},
             {"load", "low"}, {"device_pin", "+"}, {"desc", "板载 LED（高电平点亮）"}}
        });
        auto [w, c] = generate_diagrams(assigns, board_uno());
        check(!w.empty() && !c.empty(), "LED 闪灯：两份 SVG 非空");
        check(has(w, "<svg") && has(c, "<svg"), "LED 闪灯：内容为 SVG");
        check(has(w, "Arduino Uno") && has(w, "D13") && has(w, "led") && has(w, "+"),
              "LED 闪灯接线图含板卡/引脚/器件标签");
        check(has(c, "LED") && has(c, "D13") && has(c, "220") && has(c, "1k") && has(c, "GND"),
              "LED 闪灯电路图含引脚、限流电阻与 GND");
        check(!has(w, "{{") && !has(w, "}}") && !has(c, "{{") && !has(c, "}}"),
              "LED 闪灯 SVG 不含模板花括号");
        write_file(outdir / "led_blink" / "wiring.svg", w);
        write_file(outdir / "led_blink" / "circuit.svg", c);
    }

    // 2. 按键控制 LED（STM32 组件化命名 LED/KEY）
    {
        json assigns = json::array({
            {{"name", "LED"}, {"pin", "PC13"}, {"type", "digital"}, {"voltage", "3.3V"},
             {"load", "low"}, {"device_pin", "ANODE"}, {"desc", "LED 输出（限流电阻 220Ω~1kΩ）"}},
            {{"name", "KEY"}, {"pin", "PA0"}, {"type", "digital"}, {"voltage", "3.3V"},
             {"load", "low"}, {"device_pin", "SIG"},
             {"desc", "按键（下拉，按下高电平，轮询）"}}
        });
        auto [w, c] = generate_diagrams(assigns, board_stm());
        check(!w.empty() && !c.empty(), "按键控 LED：两份 SVG 非空");
        check(has(w, "STM32F103C8T6") && has(w, "PC13") && has(w, "PA0") &&
              has(w, "ANODE") && has(w, "SIG"),
              "按键控 LED 接线图含 MCU 与两端引脚标签");
        check(has(c, "LED") && has(c, "PC13") && has(c, "PA0") &&
              has(c, "下拉") && has(c, "220") && has(c, "VCC") && has(c, "GND"),
              "按键控 LED 电路图含按键下拉、限流电阻与电源");
        write_file(outdir / "button_led" / "wiring.svg", w);
        write_file(outdir / "button_led" / "circuit.svg", c);
    }

    // 3. DHT11 超温蜂鸣器（STM32 模板路径命名）
    {
        json assigns = json::array({
            {{"name", "DHT11"}, {"pin", "PB0"}, {"type", "digital"}, {"voltage", "3.3V"},
             {"load", "low"}, {"device_pin", "DATA"}, {"desc", "DHT11 数据线（需 4.7k 上拉）"}},
            {{"name", "buzzer"}, {"pin", "PB1"}, {"type", "digital"}, {"voltage", "3.3V"},
             {"load", "high"}, {"device_pin", "SIG"}, {"desc", "有源蜂鸣器（需三极管驱动）"}}
        });
        auto [w, c] = generate_diagrams(assigns, board_stm());
        check(!w.empty() && !c.empty(), "DHT11 超温蜂鸣器：两份 SVG 非空");
        check(has(w, "PB0") && has(w, "PB1") && has(w, "DHT11") && has(w, "DATA") &&
              has(w, "buzzer") && has(w, "SIG"),
              "DHT11 超温蜂鸣器接线图含温湿度与蜂鸣器引脚");
        check(has(c, "DHT11") && has(c, "PB0") && has(c, "PB1") &&
              has(c, "4.7k") && has(c, "10k") && has(c, "S8050") &&
              has(c, "1k") && has(c, "续流") && has(c, "不可 GPIO 直驱"),
              "DHT11 超温蜂鸣器电路图含上拉、S8050 驱动与续流二极管");
        write_file(outdir / "dht11_buzzer" / "wiring.svg", w);
        write_file(outdir / "dht11_buzzer" / "circuit.svg", c);
    }

    // 4. 空 assigns：不崩溃，跳过出图
    {
        auto [w, c] = generate_diagrams(json::array(), board_uno());
        check(w.empty() && c.empty(), "空 assigns 跳过出图且不崩溃");
        auto [w2, c2] = generate_diagrams(json::object(), json());
        check(w2.empty() && c2.empty(), "非法 assigns 跳过出图且不崩溃");
    }

    // 5. USART / PWM 标签出现
    {
        json assigns = json::array({
            {{"name", "USART1_TX"}, {"pin", "PA9"}, {"type", "uart"}, {"voltage", "3.3V"},
             {"load", "low"}, {"device_pin", "RX"}, {"desc", "串口发送（接 USB-TTL 的 RX）"}},
            {{"name", "USART1_RX"}, {"pin", "PA10"}, {"type", "uart"}, {"voltage", "3.3V"},
             {"load", "low"}, {"device_pin", "TX"}, {"desc", "串口接收（接 USB-TTL 的 TX）"}},
            {{"name", "PWM"}, {"pin", "PA8"}, {"type", "pwm"}, {"voltage", "3.3V"},
             {"load", "low"}, {"device_pin", "SIG"}, {"desc", "TIM1 CH1 输出"}}
        });
        auto [w, c] = generate_diagrams(assigns, board_stm());
        check(has(w, "PA9") && has(w, "PA10") && has(w, "PA8") && has(w, "USART1"),
              "USART/PWM 接线图含对应引脚");
        check(has(c, "PA9") && has(c, "PA10") && has(c, "PA8") && has(c, "PWM"),
              "USART/PWM 电路图含对应标签");
        write_file(outdir / "usart_pwm" / "wiring.svg", w);
        write_file(outdir / "usart_pwm" / "circuit.svg", c);
    }

    std::cout << "结果：" << passed << " 通过，" << failed << " 失败\n";
    return failed ? 1 : 0;
}
