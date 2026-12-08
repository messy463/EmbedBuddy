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
        check(has(c, "高电平点亮；A经限流电阻接GPIO") && !has(c, "K接GPIO"),
              "Arduino D13 仍为高电平点亮，阳极接 GPIO");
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
              has(w, "→ K") && has(w, "SIG") && !has(w, "ANODE"),
              "按键控 LED 接线图含 MCU 与两端引脚标签，PC13 接阴极");
        check(has(c, "LED") && has(c, "PC13") && has(c, "PA0") &&
              has(c, "下拉") && has(c, "220") && has(c, "VCC") && has(c, "GND"),
              "按键控 LED 电路图含按键下拉、限流电阻与电源");
        check(has(c, "低电平点亮；K接GPIO") && !has(c, "高电平点亮"),
              "PC13 电路图按低电平点亮绘制，阴极接 GPIO");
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

    // 6. LED 极性：结构化 active_low 决定电路，不依赖说明文字里的“低电平点亮”
    {
        auto circuit_of = [](const json& assigns, const json& board) {
            return generate_diagrams(assigns, board).second;
        };
        auto wiring_of = [](const json& assigns, const json& board) {
            return generate_diagrams(assigns, board).first;
        };
        const json pc13_unmarked = json::array({
            {{"name", "LED"}, {"pin", "PC13"}, {"type", "digital"}, {"voltage", "3.3V"},
             {"load", "low"}, {"device_pin", "ANODE"},
             {"desc", "LED 输出（限流电阻 220Ω~1kΩ）"}}
        });
        const auto pc13 = circuit_of(pc13_unmarked, board_stm());
        const auto pc13w = wiring_of(pc13_unmarked, board_stm());
        check(has(pc13, "低电平点亮；K接GPIO") && has(pc13, "VCC") && !has(pc13, ">GND<") &&
              !has(pc13, "高电平点亮"),
              "PC13 无极性字段时电路仍为低边（VCC 经 LED，阴极接 GPIO）");
        check(has(pc13w, "→ K") && !has(pc13w, "ANODE"),
              "PC13 接线图把阳极标签改成阴极");

        const json flagged_low = json::array({
            {{"name", "LED"}, {"pin", "PA7"}, {"type", "digital"}, {"voltage", "3.3V"},
             {"load", "low"}, {"device_pin", "ANODE"}, {"active_low", true},
             {"desc", "外接 LED（高电平点亮）"}}
        });
        const auto low = circuit_of(flagged_low, board_stm());
        const auto loww = wiring_of(flagged_low, board_stm());
        check(has(low, "低电平点亮；K接GPIO") && has(low, "VCC") && !has(low, ">GND<") &&
              !has(low, "高电平点亮"),
              "active_low=true 覆盖说明文字，PA7 画成低电平点亮");
        check(has(loww, "→ K") && !has(loww, "ANODE"),
              "active_low=true 的接线图端子是阴极");

        const json flagged_high = json::array({
            {{"name", "LED"}, {"pin", "PA1"}, {"type", "digital"}, {"voltage", "3.3V"},
             {"load", "low"}, {"device_pin", "K"}, {"active_low", false},
             {"desc", "外接 LED（低电平点亮）"}}
        });
        const auto high = circuit_of(flagged_high, board_stm());
        const auto highw = wiring_of(flagged_high, board_stm());
        check(has(high, "高电平点亮；A经限流电阻接GPIO") && has(high, ">GND<") &&
              !has(high, "K接GPIO"),
              "active_low=false 的分立 LED 仍为高边，阳极接 GPIO、阴极接地");
        check(has(highw, "→ A") && !has(highw, "→ K"),
              "active_low=false 的接线图端子是阳极");

        auto led_desc = [](const json& assigns, const std::string& pin) {
            const auto resolved = resolve_hardware_connections(assigns, json::array(), board_stm(), json::object());
            for (const auto& a : resolved.value("assigns", json::array())) {
                const auto name = a.value("name", "");
                if (a.value("pin", "") == pin &&
                    (name == "LED" || name == "led"))
                    return a.value("desc", "");
            }
            return std::string();
        };
        check(led_desc(pc13_unmarked, "PC13").find("低电平点亮") != std::string::npos &&
              led_desc(pc13_unmarked, "PC13").find("高电平点亮") == std::string::npos,
              "wiring.md 来源：PC13 说明补上低电平点亮");
        check(led_desc(flagged_low, "PA7").find("低电平点亮") != std::string::npos &&
              led_desc(flagged_low, "PA7").find("高电平点亮") == std::string::npos,
              "wiring.md 来源：active_low=true 时改掉矛盾的高电平点亮");
        check(led_desc(flagged_high, "PA1").find("高电平点亮") != std::string::npos &&
              led_desc(flagged_high, "PA1").find("低电平点亮") == std::string::npos,
              "wiring.md 来源：active_low=false 时改掉矛盾的低电平点亮");

        const json phrase_only = json::array({
            {{"name", "led"}, {"pin", "PB0"}, {"type", "digital"}, {"voltage", "3.3V"},
             {"load", "low"}, {"device_pin", "+"}, {"desc", "板载 LED（低电平点亮）"}}
        });
        const auto phrase = circuit_of(phrase_only, board_stm());
        check(has(phrase, "低电平点亮；K接GPIO") && !has(phrase, "高电平点亮；A经限流电阻接GPIO"),
              "没有 active_low 字段时，说明中的低电平点亮仍然生效");

        const json pc13_forced_high = json::array({
            {{"name", "LED"}, {"pin", "PC13"}, {"type", "digital"}, {"voltage", "3.3V"},
             {"load", "low"}, {"device_pin", "ANODE"}, {"active_low", false},
             {"desc", "外接高边 LED"}}
        });
        const auto forced = circuit_of(pc13_forced_high, board_stm());
        check(has(forced, "高电平点亮；A经限流电阻接GPIO") && has(forced, ">GND<") &&
              !has(forced, "K接GPIO"),
              "显式 active_low=false 优先于 PC13 板载默认");
    }

    std::cout << "结果：" << passed << " 通过，" << failed << " 失败\n";
    return failed ? 1 : 0;
}
