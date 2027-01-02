#pragma once
// No-key coursework templates. Matching is textual; pin assignments stay on the
// existing assign list so diagrams are not parsed from the prompt a second time.
#include "common.h"
#include <algorithm>
#include <cctype>
#include <regex>
#include <set>
#include <sstream>
#include <vector>

namespace mwb {

enum class CourseworkKind {
    None,
    KeyHold,
    KeyToggle,
    Buzzer,
    UsartPeriodic,
    DhtPrint
};

struct CourseworkHit {
    CourseworkKind kind = CourseworkKind::None;
    std::string platform = "stm32";
    std::string mcu = "STM32F103C8T6";
    std::string logic;
    std::string payload;
    std::string uart_inst = "USART1";
    std::string uart_tx = "PA9";
    std::string uart_rx = "PA10";
    long long period_ms = 500;
    int baud = 115200;
    json features = json::array();
    json devices = json::array();
};

inline std::string coursework_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

inline bool coursework_has(const std::string& s, std::initializer_list<const char*> words) {
    for (const char* w : words)
        if (w && s.find(w) != std::string::npos) return true;
    return false;
}

inline bool coursework_word(const std::string& s, const char* word) {
    return std::regex_search(s, std::regex(std::string("\\b") + word + "\\b"));
}

inline std::string coursework_sanitize_text(std::string text) {
    std::string out;
    for (unsigned char c : text) {
        if (std::isalnum(c) || c == '_') out.push_back(static_cast<char>(c));
        if (out.size() >= 32) break;
    }
    return out.empty() ? "hello" : out;
}

inline std::string coursework_payload(const std::string& input) {
    std::smatch m;
    const std::regex token(R"((?:发送|打印|输出|print|send|println)\s*[\"“']?([A-Za-z][A-Za-z0-9_]{0,31}))",
                           std::regex::icase);
    if (std::regex_search(input, m, token)) return coursework_sanitize_text(m[1].str());
    if (coursework_word(coursework_lower(input), "hello")) return "hello";
    return "hello";
}

inline bool coursework_payload_explicit(const std::string& input) {
    const std::regex token(R"((?:发送|打印|输出|print|send|println)\s*[\"“']?([A-Za-z][A-Za-z0-9_]{0,31}))",
                           std::regex::icase);
    return std::regex_search(input, token);
}

inline long long coursework_period_ms(const std::string& input, long long fallback) {
    const std::string low = coursework_lower(input);
    std::smatch m;
    if (std::regex_search(low, m, std::regex("(\\d+)\\s*(?:ms|毫秒)")))
        return std::stoll(m[1].str());
    if (std::regex_search(low, m, std::regex("(\\d+)\\s*(?:s\\b|秒|seconds?)")))
        return std::stoll(m[1].str()) * 1000;
    if (low.find("每秒") != std::string::npos || low.find("每隔一秒") != std::string::npos ||
        low.find("every second") != std::string::npos)
        return 1000;
    return fallback;
}

inline bool coursework_mentions_hold(const std::string& low) {
    return coursework_has(low, {"松开", "松手", "放开", "释放", "按住", "release", "while held"}) ||
           coursework_word(low, "hold");
}

inline bool coursework_mentions_toggle(const std::string& low) {
    return coursework_has(low, {"翻转", "切换", "再按", "再次按下", "取反", "toggle"}) ||
           low.find("press again") != std::string::npos;
}

inline bool coursework_key_hold_text(const std::string& input) {
    const std::string low = coursework_lower(input);
    return coursework_mentions_hold(low) && !coursework_mentions_toggle(low);
}

inline bool coursework_key_toggle_text(const std::string& input) {
    const std::string low = coursework_lower(input);
    return coursework_mentions_toggle(low) && !coursework_mentions_hold(low);
}

inline bool coursework_usart_periodic_text(const std::string& input) {
    const std::string low = coursework_lower(input);
    const bool serial = coursework_has(low, {"串口", "usart", "uart"}) || coursework_word(low, "serial");
    const bool verb = coursework_has(low, {"发送", "打印"}) ||
                      coursework_word(low, "print") || coursework_word(low, "send") ||
                      coursework_word(low, "println");
    const bool output = (low.find("输出") != std::string::npos || coursework_word(low, "output")) &&
                        coursework_payload_explicit(input);
    const bool bad = coursework_has(low, {"接收", "收到", "命令", "协议", "回显", "采集", "温湿度",
                                          "温度", "湿度", "电压", "采样", "报警"}) ||
                     coursework_word(low, "echo") || coursework_word(low, "receive");
    return serial && (verb || output) && !bad;
}

inline CourseworkHit match_coursework(const std::string& input) {
    CourseworkHit hit;
    const std::string low = coursework_lower(input);
    if (low.find("nano") != std::string::npos) {
        hit.platform = "arduino";
        hit.mcu = "Arduino Nano";
    } else if (low.find("atmega2560") != std::string::npos || low.find("mega2560") != std::string::npos ||
               low.find("mega 2560") != std::string::npos ||
               std::regex_search(low, std::regex("\\bmega\\b"))) {
        hit.platform = "arduino";
        hit.mcu = "ATmega2560";
    } else if (coursework_has(low, {"arduino", "uno", "atmega", "avr"})) {
        hit.platform = "arduino";
        hit.mcu = "ATmega328P";
    } else if (low.find("esp32") != std::string::npos) {
        hit.platform = "esp32";
        hit.mcu = "ESP32";
    }
    std::smatch chip;
    if (std::regex_search(low, chip, std::regex("stm32[a-z][0-9]{3}[a-z0-9]*")) &&
        chip.str().find("f103") == std::string::npos)
        return {};

    if (coursework_has(low, {"状态机", "协议", "滤波", "非阻塞", "长按", "双击", "单击", "流水灯",
                             "跑马灯", "步进", "舵机", "编码器", "闭环", "循迹"}) ||
        coursework_word(low, "pid") || coursework_word(low, "oled") || coursework_word(low, "dma") ||
        coursework_word(low, "adc") || coursework_word(low, "spi") || coursework_word(low, "i2c") ||
        low.find("mpu6050") != std::string::npos || low.find("w25q64") != std::string::npos ||
        low.find("tb6612") != std::string::npos || low.find("a4988") != std::string::npos ||
        low.find("dht22") != std::string::npos || low.find("freertos") != std::string::npos ||
        low.find("rtos") != std::string::npos)
        return {};

    std::set<std::string> periods;
    const std::regex period_pattern("[0-9]+(?:\\.[0-9]+)?\\s*(?:ms|毫秒|s\\b|秒)");
    for (std::sregex_iterator it(low.begin(), low.end(), period_pattern), end; it != end; ++it)
        periods.insert(it->str());
    if (periods.size() > 1) return {};

    const bool dht = std::regex_search(low, std::regex("\\bdht[-_ ]?11\\b"));
    const bool buzzer = low.find("buzzer") != std::string::npos || low.find("蜂鸣") != std::string::npos;
    const bool led = std::regex_search(low, std::regex("\\bled[0-9]*\\b")) ||
                     coursework_has(input, {"灯", "点亮", "闪"}) || coursework_word(low, "light");
    const bool key = coursework_has(low, {"按键", "按钮", "按下", "按住", "松开", "松手", "放开", "释放"}) ||
                     coursework_word(low, "button") || coursework_word(low, "key") ||
                     coursework_word(low, "press") || low.find("release") != std::string::npos;
    const bool serial = coursework_has(low, {"串口", "usart", "uart"}) || coursework_word(low, "serial");
    const bool pwm = coursework_word(low, "pwm") || coursework_has(input, {"占空", "呼吸灯"});
    const bool motor = coursework_word(low, "motor") || input.find("电机") != std::string::npos;
    const bool alarm = coursework_has(input, {"报警", "高于", "大于", "超过", "阈值"});

    auto reject_pins = [&](const std::set<std::string>& allowed) {
        std::regex pin_re(hit.platform == "stm32" ? "\\bp[a-e][0-9]{1,2}\\b"
                          : hit.platform == "esp32" ? "\\bgpio[0-9]{1,2}\\b"
                                                    : "\\b[ad][0-9]{1,2}\\b");
        for (std::sregex_iterator it(low.begin(), low.end(), pin_re), end; it != end; ++it)
            if (!allowed.count(it->str())) return true;
        return false;
    };

    auto finish = [&](CourseworkKind kind, const std::string& logic, json features, long long period,
                      json devices = json::array()) {
        hit.kind = kind;
        hit.logic = logic;
        hit.features = std::move(features);
        hit.devices = std::move(devices);
        hit.period_ms = coursework_period_ms(input, period);
        hit.payload = kind == CourseworkKind::UsartPeriodic ? coursework_payload(input) : "";
        std::smatch baud;
        if (std::regex_search(input, baud, std::regex("(\\d{4,7})\\s*(?:bps|baud|波特)", std::regex::icase)))
            hit.baud = std::stoi(baud[1].str());
        return hit;
    };

    if (dht && serial && !buzzer && !led && !key && !pwm && !motor && !alarm) {
        std::set<std::string> pins = hit.platform == "stm32" ? std::set<std::string>{"pb0", "pa9", "pa10"}
                                    : hit.platform == "esp32" ? std::set<std::string>{"gpio4", "gpio1", "gpio3"}
                                                             : std::set<std::string>{"d2", "d0", "d1"};
        if (reject_pins(pins)) return {};
        if (hit.platform == "arduino") { hit.uart_tx = "D1"; hit.uart_rx = "D0"; }
        else if (hit.platform == "esp32") { hit.uart_tx = "GPIO1"; hit.uart_rx = "GPIO3"; }
        return finish(CourseworkKind::DhtPrint, "dht_print", json::array({"dht11", "usart"}), 2000,
                      json::array({"dht11"}));
    }
    if (buzzer && !dht && !led && !key && !serial && !pwm && !motor) {
        std::set<std::string> pins = hit.platform == "stm32" ? std::set<std::string>{"pb1"}
                                    : hit.platform == "esp32" ? std::set<std::string>{"gpio5"}
                                                             : std::set<std::string>{"d3"};
        if (reject_pins(pins)) return {};
        return finish(CourseworkKind::Buzzer, "buzzer_drive", json::array({"buzzer"}), 1000);
    }
    if (coursework_usart_periodic_text(input) && !led && !key && !dht && !buzzer && !pwm && !motor) {
        if (low.find("usart3") != std::string::npos || low.find("串口3") != std::string::npos) {
            hit.uart_inst = "USART3"; hit.uart_tx = "PB10"; hit.uart_rx = "PB11";
        } else if (low.find("usart2") != std::string::npos || low.find("串口2") != std::string::npos) {
            hit.uart_inst = "USART2"; hit.uart_tx = "PA2"; hit.uart_rx = "PA3";
        }
        std::set<std::string> pins;
        if (hit.platform == "arduino") pins = {"d0", "d1"};
        else if (hit.platform == "esp32") pins = {"gpio1", "gpio3"};
        else pins = {coursework_lower(hit.uart_tx), coursework_lower(hit.uart_rx)};
        if (reject_pins(pins)) return {};
        if (hit.platform == "arduino") { hit.uart_tx = "D1"; hit.uart_rx = "D0"; hit.uart_inst = "USART"; }
        else if (hit.platform == "esp32") { hit.uart_tx = "GPIO1"; hit.uart_rx = "GPIO3"; hit.uart_inst = "UART0"; }
        return finish(CourseworkKind::UsartPeriodic, "usart_periodic", json::array({"usart"}), 1000);
    }
    if (led && key && !serial && !dht && !buzzer && !pwm && !motor && coursework_key_hold_text(input)) {
        std::set<std::string> pins = hit.platform == "stm32" ? std::set<std::string>{"pc13", "pb5"}
                                    : hit.platform == "esp32" ? std::set<std::string>{"gpio2", "gpio18"}
                                                             : std::set<std::string>{"d13", "d4"};
        if (reject_pins(pins)) return {};
        return finish(CourseworkKind::KeyHold, "key_hold", json::array({"led", "key"}), 500);
    }
    if (led && key && !serial && !dht && !buzzer && !pwm && !motor && coursework_key_toggle_text(input)) {
        std::set<std::string> pins = hit.platform == "stm32" ? std::set<std::string>{"pc13", "pb5"}
                                    : hit.platform == "esp32" ? std::set<std::string>{"gpio2", "gpio18"}
                                                             : std::set<std::string>{"d13", "d4"};
        if (reject_pins(pins)) return {};
        return finish(CourseworkKind::KeyToggle, "key_toggle", json::array({"led", "key"}), 500);
    }
    return {};
}

inline json coursework_assigns(const CourseworkHit& hit) {
    json assigns = json::array();
    const bool stm = hit.platform == "stm32";
    const bool esp = hit.platform == "esp32";
    const std::string voltage = stm || esp ? "3.3V" : "5V";
    auto add = [&](const std::string& name, const std::string& pin, const std::string& load,
                   const std::string& devpin, const std::string& desc, int active_low = -1) {
        json row = {{"name", name}, {"pin", pin}, {"type", "digital"},
                    {"voltage", voltage}, {"load", load},
                    {"device_pin", devpin}, {"desc", desc}};
        if (active_low >= 0) row["active_low"] = active_low == 1;
        assigns.push_back(std::move(row));
    };
    const char* led = stm ? "PC13" : esp ? "GPIO2" : "D13";
    const char* key = stm ? "PB5" : esp ? "GPIO18" : "D4";
    const char* buz = stm ? "PB1" : esp ? "GPIO5" : "D3";
    const char* dht = stm ? "PB0" : esp ? "GPIO4" : "D2";
    if (hit.kind == CourseworkKind::KeyHold || hit.kind == CourseworkKind::KeyToggle) {
        add("led", led, "low", stm ? "K" : "+",
            stm ? "板载 LED（低电平点亮）" : "板载 LED（高电平点亮）", stm ? 1 : 0);
        add("key", key, "low", "SIG",
            hit.kind == CourseworkKind::KeyHold
                ? "按键（下拉，按住高电平点亮，松开熄灭）"
                : "按键（下拉，按下高电平，再按翻转）");
    } else if (hit.kind == CourseworkKind::Buzzer) {
        add("buzzer", buz, "high", "SIG", "有源蜂鸣器（需三极管驱动）");
    } else if (hit.kind == CourseworkKind::DhtPrint || hit.kind == CourseworkKind::UsartPeriodic) {
        if (hit.kind == CourseworkKind::DhtPrint)
            add("DHT11", dht, "low", "DATA", "DHT11 数据线（需 4.7k 上拉）");
        const std::string tx_name = hit.uart_inst + "_TX";
        const std::string rx_name = hit.uart_inst + "_RX";
        json tx = {{"name", tx_name}, {"pin", hit.uart_tx}, {"type", "uart"},
                   {"voltage", voltage}, {"load", "low"}, {"device_pin", "RX"},
                   {"desc", "串口发送（接 USB-TTL 的 RX）"}};
        json rx = {{"name", rx_name}, {"pin", hit.uart_rx}, {"type", "uart"},
                   {"voltage", voltage}, {"load", "low"}, {"device_pin", "TX"},
                   {"desc", "串口接收（接 USB-TTL 的 TX）"}};
        assigns.push_back(tx);
        assigns.push_back(rx);
    }
    return assigns;
}

inline int coursework_gpio_number(const std::string& pin, int fallback) {
    std::string p = pin;
    std::transform(p.begin(), p.end(), p.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    try {
        if (p.rfind("GPIO", 0) == 0) return std::stoi(p.substr(4));
        if (!p.empty() && (p[0] == 'D' || p[0] == 'A')) return std::stoi(p.substr(1));
    } catch (...) {}
    return fallback;
}

inline std::string arduino_sketch(const json& spec) {
    const std::string logic = spec.value("logic", "");
    auto pin_of = [&](const std::string& name, const std::string& fallback) {
        for (const auto& a : spec.value("assigns", json::array()))
            if (a.value("name", "") == name) return a.value("pin", fallback);
        return fallback;
    };
    const long long period = spec.value("params", json::object()).value("period_ms", 1000LL);
    const std::string text = coursework_sanitize_text(spec.value("params", json::object()).value("text", "hello"));
    std::ostringstream o;
    o << "// Rule-engine template. This source is not flashed and does not claim board verification.\n"
         "#include <Arduino.h>\n";
    if (logic == "dht_print") {
        const int dht = coursework_gpio_number(pin_of("DHT11", "D2"), 2);
        o << "#include <DHT.h>\n\n#define DHTPIN " << dht << "\n#define DHTTYPE DHT11\n\n"
             "DHT dht(DHTPIN, DHTTYPE);\n\nvoid setup() {\n    Serial.begin("
          << spec.value("params", json::object()).value("baudrate", 115200)
          << ");\n    dht.begin();\n}\n\nvoid loop() {\n"
             "    float t = dht.readTemperature();\n    float h = dht.readHumidity();\n"
             "    if (isnan(t) || isnan(h)) {\n        Serial.println(\"DHT11 read failed\");\n"
             "        delay(1000);\n        return;\n    }\n"
             "    Serial.print(\"T:\");\n    Serial.print(t);\n    Serial.print(\" C H:\");\n"
             "    Serial.println(h);\n    delay(2000);\n}\n";
        return o.str();
    }
    if (logic == "usart_periodic") {
        o << "\nvoid setup() {\n    Serial.begin("
          << spec.value("params", json::object()).value("baudrate", 115200)
          << ");\n}\n\nvoid loop() {\n    Serial.println(\"" << text << "\");\n    delay("
          << period << ");\n}\n";
        return o.str();
    }
    if (logic == "buzzer_drive") {
        const int buz = coursework_gpio_number(pin_of("buzzer", "D3"), 3);
        o << "\nconst int BUZZER_PIN = " << buz << ";\n\nvoid setup() {\n    pinMode(BUZZER_PIN, OUTPUT);\n"
             "    digitalWrite(BUZZER_PIN, LOW);\n}\n\nvoid loop() {\n    digitalWrite(BUZZER_PIN, HIGH);\n"
             "    delay(200);\n    digitalWrite(BUZZER_PIN, LOW);\n    delay(" << period << ");\n}\n";
        return o.str();
    }
    const int led = coursework_gpio_number(pin_of("led", "D13"), 13);
    const int key = coursework_gpio_number(pin_of("key", "D4"), 4);
    o << "\nconst int LED_PIN = " << led << ";\nconst int KEY_PIN = " << key << ";\n\n"
         "void setup() {\n    pinMode(LED_PIN, OUTPUT);\n    pinMode(KEY_PIN, INPUT);\n"
         "    digitalWrite(LED_PIN, LOW);\n}\n\nvoid loop() {\n";
    if (logic == "key_hold") {
        o << "    delay(20);\n    digitalWrite(LED_PIN, digitalRead(KEY_PIN) == HIGH ? HIGH : LOW);\n}\n";
    } else {
        o << "    if (digitalRead(KEY_PIN) == HIGH) {\n        delay(20);\n"
             "        if (digitalRead(KEY_PIN) == HIGH) {\n            static bool led_on = false;\n"
             "            led_on = !led_on;\n            digitalWrite(LED_PIN, led_on ? HIGH : LOW);\n"
             "            while (digitalRead(KEY_PIN) == HIGH) {}\n        }\n    }\n    delay(10);\n}\n";
    }
    return o.str();
}

} // namespace mwb
