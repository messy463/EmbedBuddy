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

    // OLED (SSD1306 I2C) must not be classified as an LED just because "oled" contains "led".
    {
        const json oled_code = json::array({
            {{"name", "Core/Src/oled.c"}, {"content",
              "#include \"oled.h\"\n"
              "#define OLED_SCL_PIN GPIO_Pin_6\n"
              "#define OLED_SDA_PIN GPIO_Pin_7\n"
              "static void oled_gpio_init(void) {\n"
              "    GPIO_InitTypeDef g;\n"
              "    g.GPIO_Pin = OLED_SCL_PIN | OLED_SDA_PIN;\n"
              "    g.GPIO_Mode = GPIO_Mode_Out_OD;\n"
              "    GPIO_Init(GPIOB, &g);\n"
              "}\n"}}
        });
        const json oled_proposed = json::array({
            {{"name", "OLED SSD1306"}, {"device_pin", "SCL"}, {"pin", "PB6"},
             {"type", "i2c"}, {"voltage", "3.3V"}, {"desc", "软件 I2C 时钟"}},
            {{"name", "OLED SSD1306"}, {"device_pin", "SDA"}, {"pin", "PB7"},
             {"type", "i2c"}, {"voltage", "3.3V"}, {"desc", "软件 I2C 数据"}}
        });
        const auto resolved = resolve_hardware_connections(oled_proposed, oled_code, board_stm(), json::object());
        bool oled_scl = false, oled_sda = false, led_misclassified = false;
        for (const auto& row : resolved["assigns"]) {
            if (row.value("pin", "") == "PB6" && row.value("name", "") == "OLED SSD1306" &&
                row.value("device_pin", "") == "SCL") oled_scl = true;
            if (row.value("pin", "") == "PB7" && row.value("name", "") == "OLED SSD1306" &&
                row.value("device_pin", "") == "SDA") oled_sda = true;
            if (row.value("name", "") == "LED") led_misclassified = true;
        }
        check(!led_misclassified, "OLED 源码不被误判成 LED（文件名 oled 含 led 子串）");
        check(oled_scl && oled_sda, "OLED 规划连接的 SCL/SDA 与源码 PB6/PB7 正确合并");
        check(resolved.value("warnings", json::array()).empty(), "OLED 连接确认后不再产生‘未确认’警告");
        const auto [oled_wiring, oled_circuit] = generate_diagrams(resolved["assigns"], board_stm());
        check(has(oled_wiring, "OLED") && has(oled_wiring, "PB6") && has(oled_wiring, "PB7") &&
              !has(oled_wiring, "LED（含限流电阻）"), "OLED 接线图按 OLED 器件绘制且不含 LED 限流电阻图例");
        check(!oled_circuit.empty(), "OLED 电路图非空");
    }

    // Shared I2C bus: MPU6050 + SSD1306 use the same PB6/PB7 pins; both must stay in the connection list.
    {
        const json shared = json::array({
            {{"name", "MPU6050"}, {"device_pin", "SCL"}, {"pin", "PB6"}, {"type", "i2c"}, {"voltage", "3.3V"}, {"desc", "MPU SCL"}},
            {{"name", "MPU6050"}, {"device_pin", "SDA"}, {"pin", "PB7"}, {"type", "i2c"}, {"voltage", "3.3V"}, {"desc", "MPU SDA"}},
            {{"name", "SSD1306"}, {"device_pin", "SCL"}, {"pin", "PB6"}, {"type", "i2c"}, {"voltage", "3.3V"}, {"desc", "OLED SCL"}},
            {{"name", "SSD1306"}, {"device_pin", "SDA"}, {"pin", "PB7"}, {"type", "i2c"}, {"voltage", "3.3V"}, {"desc", "OLED SDA"}}
        });
        const json shared_code = json::array({
            {{"name", "Core/Src/soft_i2c.c"}, {"content",
              "#include \"soft_i2c.h\"\n"
              "#define SOFT_I2C_SCL_PIN GPIO_Pin_6\n"
              "#define SOFT_I2C_SDA_PIN GPIO_Pin_7\n"
              "static void i2c_init(void) { GPIO_InitTypeDef g; "
              "g.GPIO_Pin = SOFT_I2C_SCL_PIN | SOFT_I2C_SDA_PIN; g.GPIO_Mode = GPIO_Mode_Out_OD; GPIO_Init(GPIOB, &g); }\n"}}
        });
        const auto shared_res = resolve_hardware_connections(shared, shared_code, board_stm(), json::object());
        bool mpu_row = false, ssd_row = false;
        for (const auto& row : shared_res["assigns"]) {
            if (row.value("name", "") == "MPU6050" && row.value("pin", "") == "PB6") mpu_row = true;
            if (row.value("name", "") == "SSD1306" && row.value("pin", "") == "PB6") ssd_row = true;
        }
        check(mpu_row && ssd_row, "共享 I2C 总线的 MPU6050 与 SSD1306 同时保留在连接表");
    }

    // Helper-function GPIO init using a PORT/PIN macro pair (KEY_INC_GPIO_PORT / KEY_INC_GPIO_PIN).
    {
        const json key_code = json::array({
            {{"name", "Core/Src/key.c"}, {"content",
              "#define KEY_INC_GPIO_PORT GPIOB\n"
              "#define KEY_INC_GPIO_PIN GPIO_Pin_12\n"
              "static void Key_ConfigPin(GPIO_TypeDef *port, uint16_t pin) { GPIO_InitTypeDef g; "
              "g.GPIO_Pin = pin; g.GPIO_Mode = GPIO_Mode_IPU; GPIO_Init(port, &g); }\n"
              "void Key_Init(void) { Key_ConfigPin(KEY_INC_GPIO_PORT, KEY_INC_GPIO_PIN); }\n"}}
        });
        const json key_prop = json::array({
            {{"name", "KEY_INC"}, {"device_pin", "KEY"}, {"pin", "PB12"}, {"type", "digital"}, {"voltage", "3.3V"}, {"desc", "按键"}}
        });
        const auto key_res = resolve_hardware_connections(key_prop, key_code, board_stm(), json::object());
        bool key_pin = false;
        for (const auto& row : key_res["assigns"])
            if (row.value("name", "") == "KEY_INC" && row.value("pin", "") == "PB12" &&
                row.value("device_pin", "") == "KEY") key_pin = true;
        check(key_pin, "辅助函数+PORT/PIN宏的按键引脚可被解析并合并（KEY_INC=PB12）");
    }

    std::cout << "结果：" << passed << " 通过，" << failed << " 失败\n";
    return failed ? 1 : 0;
}
