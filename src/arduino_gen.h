#pragma once
// No-key Arduino firmware templates for Uno / Nano / Mega 2560.
// Pins come from the assigned spec so diagrams and source stay aligned.
#include "arduino_boards.h"
#include "coursework.h"
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace mwb {

struct ArduinoProject {
    std::map<std::string, std::string> files;
    json assigns = json::array();
    json libraries = json::array();
    std::string logic;
    std::string summary;
};

inline json arduino_find_assign(const json& spec, const std::string& name) {
    for (const auto& a : spec.value("assigns", json::array()))
        if (a.value("name", "") == name) return a;
    return json::object();
}

inline std::string arduino_assign_pin(const json& spec, const std::string& name, const std::string& fallback) {
    const auto row = arduino_find_assign(spec, name);
    return row.value("pin", fallback);
}

inline void arduino_add_assign(json& assigns, const std::string& name, const std::string& pin,
                               const std::string& type, const std::string& load,
                               const std::string& device_pin, const std::string& desc,
                               int active_low = -1) {
    json row = {{"name", name}, {"pin", pin}, {"type", type}, {"voltage", "5V"},
                {"load", load}, {"device_pin", device_pin}, {"desc", desc}};
    if (active_low >= 0) row["active_low"] = active_low == 1;
    assigns.push_back(std::move(row));
}

inline bool arduino_feature(const json& spec, const char* name) {
    for (const auto& f : spec.value("features", json::array()))
        if (f.is_string() && f.get<std::string>() == name) return true;
    return false;
}

inline bool arduino_text_has(const std::string& low, std::initializer_list<const char*> words) {
    for (const char* w : words)
        if (w && low.find(w) != std::string::npos) return true;
    return false;
}

inline std::string arduino_detect_logic(const json& spec, const std::string& input) {
    const std::string existing = spec.value("logic", "");
    if (!existing.empty()) return existing;
    const std::string low = arduino_lower(input.empty() ? spec.value("original_request", "") : input);
    const bool pwm = arduino_feature(spec, "pwm") || arduino_text_has(low, {"呼吸", "调光", "pwm", "占空"});
    const bool adc = arduino_feature(spec, "adc") ||
                     arduino_text_has(low, {"电位器", "光敏", "模拟", "adc", "potentiometer", "ldr"});
    const bool ultrasonic = arduino_feature(spec, "ultrasonic") || arduino_feature(spec, "hc-sr04") ||
                            arduino_text_has(low, {"超声波", "hc-sr04", "hcsr04", "测距"});
    const bool servo = arduino_feature(spec, "servo") || arduino_text_has(low, {"舵机", "servo", "sg90"});
    const bool oled = arduino_feature(spec, "oled") || arduino_text_has(low, {"oled", "ssd1306"});
    const bool relay = arduino_feature(spec, "relay") || arduino_text_has(low, {"继电器", "relay"});
    const bool motor = arduino_feature(spec, "motor") || arduino_text_has(low, {"电机", "motor"});
    const bool dht = arduino_feature(spec, "dht11") || low.find("dht11") != std::string::npos;
    const bool buzzer = arduino_feature(spec, "buzzer") || low.find("蜂鸣") != std::string::npos;
    const bool key = arduino_feature(spec, "key");
    const bool led = arduino_feature(spec, "led");
    const bool serial = arduino_feature(spec, "usart") || arduino_text_has(low, {"串口", "serial", "uart"});

    if (oled) return "oled_i2c";
    if (ultrasonic) return serial || low.find("串口") != std::string::npos ? "ultrasonic_serial" : "ultrasonic";
    if (servo) return key ? "servo_key" : "servo";
    if (adc && pwm) return "adc_pwm";
    if (adc) return "adc_serial";
    if (pwm) return (low.find("呼吸") != std::string::npos || low.find("breath") != std::string::npos)
                        ? "pwm_breath" : "pwm_dim";
    if (relay) return "relay";
    if (motor) return "motor_pwm";
    if (dht && buzzer) return "dht_buzzer";
    if (dht) return "dht_print";
    if (buzzer && !led && !key) return "buzzer_drive";
    if (serial && !led && !key && !dht) return "usart_periodic";
    if (key && led) return coursework_key_hold_text(input) ? "key_hold" : "key_toggle";
    if (led) return "led_blink";
    return "led_blink";
}

inline json arduino_default_assigns(const json& board, const std::string& logic, const json& spec) {
    json assigns = spec.value("assigns", json::array());
    if (assigns.is_array() && !assigns.empty()) return assigns;
    const std::string sda = arduino_i2c_sda(board);
    const std::string scl = arduino_i2c_scl(board);
    if (logic == "key_hold" || logic == "key_toggle") {
        arduino_add_assign(assigns, "led", "D13", "digital", "low", "+", "板载 LED（高电平点亮）", 0);
        arduino_add_assign(assigns, "key", "D4", "digital", "low", "SIG", "按键（下拉，按下高电平）");
    } else if (logic == "dht_buzzer") {
        arduino_add_assign(assigns, "DHT11", "D2", "digital", "low", "DATA", "DHT11 数据线（需 4.7k 上拉）");
        arduino_add_assign(assigns, "buzzer", "D3", "digital", "high", "SIG", "有源蜂鸣器（需三极管驱动）");
    } else if (logic == "dht_print") {
        arduino_add_assign(assigns, "DHT11", "D2", "digital", "low", "DATA", "DHT11 数据线（需 4.7k 上拉）");
        arduino_add_assign(assigns, "USART_TX", "D1", "uart", "low", "RX", "串口发送（接 USB-TTL 的 RX）");
        arduino_add_assign(assigns, "USART_RX", "D0", "uart", "low", "TX", "串口接收（接 USB-TTL 的 TX）");
    } else if (logic == "buzzer_drive") {
        arduino_add_assign(assigns, "buzzer", "D3", "digital", "high", "SIG", "有源蜂鸣器（需三极管驱动）");
    } else if (logic == "usart_periodic") {
        arduino_add_assign(assigns, "USART_TX", "D1", "uart", "low", "RX", "串口发送（接 USB-TTL 的 RX）");
        arduino_add_assign(assigns, "USART_RX", "D0", "uart", "low", "TX", "串口接收（接 USB-TTL 的 TX）");
    } else if (logic == "pwm_breath" || logic == "pwm_dim") {
        arduino_add_assign(assigns, "led", "D9", "pwm", "low", "+", "PWM 调光 LED（高电平点亮）", 0);
    } else if (logic == "adc_serial") {
        arduino_add_assign(assigns, "potentiometer", "A0", "analog", "low", "SIG", "电位器/光敏模拟输入");
        arduino_add_assign(assigns, "USART_TX", "D1", "uart", "low", "RX", "串口发送（接 USB-TTL 的 RX）");
        arduino_add_assign(assigns, "USART_RX", "D0", "uart", "low", "TX", "串口接收（接 USB-TTL 的 TX）");
    } else if (logic == "adc_pwm") {
        arduino_add_assign(assigns, "potentiometer", "A0", "analog", "low", "SIG", "电位器模拟输入，用于调节 PWM");
        arduino_add_assign(assigns, "led", "D9", "pwm", "low", "+", "PWM 调光 LED（高电平点亮）", 0);
    } else if (logic == "ultrasonic" || logic == "ultrasonic_serial") {
        arduino_add_assign(assigns, "HC-SR04", "D7", "digital", "low", "TRIG", "超声波 Trig 触发脚");
        arduino_add_assign(assigns, "HC-SR04_ECHO", "D8", "digital", "low", "ECHO", "超声波 Echo 回波脚");
        if (logic == "ultrasonic_serial") {
            arduino_add_assign(assigns, "USART_TX", "D1", "uart", "low", "RX", "串口发送（接 USB-TTL 的 RX）");
            arduino_add_assign(assigns, "USART_RX", "D0", "uart", "low", "TX", "串口接收（接 USB-TTL 的 TX）");
        }
    } else if (logic == "servo" || logic == "servo_key") {
        arduino_add_assign(assigns, "servo", "D9", "pwm", "high", "SIG", "SG90 舵机信号（建议外部 5V 供电并共地）");
        if (logic == "servo_key")
            arduino_add_assign(assigns, "key", "D4", "digital", "low", "SIG", "按键（下拉，按下切换舵机角度）");
    } else if (logic == "oled_i2c") {
        arduino_add_assign(assigns, "OLED", sda, "i2c", "low", "SDA", "SSD1306 I2C 数据");
        arduino_add_assign(assigns, "OLED_SCL", scl, "i2c", "low", "SCL", "SSD1306 I2C 时钟");
    } else if (logic == "relay") {
        arduino_add_assign(assigns, "relay", "D7", "digital", "high", "IN", "继电器模块控制脚（模块供电与主控共地）");
    } else if (logic == "motor_pwm") {
        arduino_add_assign(assigns, "motor_pwm", "D5", "pwm", "high", "PWM", "电机驱动 PWM 调速");
        arduino_add_assign(assigns, "motor_dir", "D6", "digital", "low", "DIR", "电机驱动方向");
    } else {
        arduino_add_assign(assigns, "led", "D13", "digital", "low", "+", "板载 LED（高电平点亮）", 0);
    }
    return assigns;
}

inline std::string arduino_pin_token(const json& board, const json& spec, const std::string& name,
                                     const std::string& fallback) {
    const std::string pin = arduino_assign_pin(spec, name, fallback);
    const std::string norm = arduino_normalize_pin(pin);
    if (!norm.empty() && norm[0] == 'A') return norm;  // keep A0 so analogRead(A0) matches the diagram
    return std::to_string(arduino_gpio_number(board, pin, arduino_gpio_number(board, fallback)));
}

inline void arduino_emit_sketch_pair(ArduinoProject& out, const std::string& code) {
    out.files["src/main.ino"] = code;
    out.files["Arduino/MiniEmbedBuddy/MiniEmbedBuddy.ino"] = code;
}

inline void arduino_emit_helper(ArduinoProject& out, const std::string& stem, const std::string& header,
                                const std::string& source) {
    out.files["src/" + stem + ".h"] = header;
    out.files["src/" + stem + ".cpp"] = source;
    out.files["Arduino/MiniEmbedBuddy/" + stem + ".h"] = header;
    out.files["Arduino/MiniEmbedBuddy/" + stem + ".cpp"] = source;
}

inline ArduinoProject generate_arduino_project(json spec) {
    ArduinoProject out;
    const json board = find_arduino_board(spec.value("board_id", spec.value("mcu", "ATmega328P")));
    const json resolved = board.is_null() ? arduino_uno_board() : board;
    const std::string input = spec.value("original_request", spec.value("requirement", ""));
    out.logic = arduino_detect_logic(spec, input);
    spec["logic"] = out.logic;
    spec["assigns"] = arduino_default_assigns(resolved, out.logic, spec);
    out.assigns = spec["assigns"];
    const long long period = spec.value("params", json::object()).value("period_ms", 500LL);
    const double thresh = spec.value("params", json::object()).value("threshold", 35.0);
    const int baud = spec.value("params", json::object()).value("baudrate", 115200);

    auto pin = [&](const std::string& name, const std::string& fallback) {
        return arduino_pin_token(resolved, spec, name, fallback);
    };

    std::ostringstream code;
    code << "// Rule-engine Arduino template for " << resolved.value("name", "Arduino Uno")
         << ". This source is not flashed and does not claim board verification.\n"
         << "#include <Arduino.h>\n";

    if (out.logic == "dht_print" || out.logic == "dht_buzzer" || out.logic == "key_hold" ||
        out.logic == "key_toggle" || out.logic == "buzzer_drive" || out.logic == "usart_periodic") {
        spec["logic"] = out.logic == "dht_buzzer" ? "" : out.logic;
        if (out.logic == "dht_buzzer") {
            const std::string dht = pin("DHT11", "D2");
            const std::string buz = pin("buzzer", "D3");
            std::ostringstream th; th.setf(std::ios::fixed); th.precision(1); th << thresh;
            code << "#include <DHT.h>\n\n#define DHTPIN " << dht << "\n#define DHTTYPE DHT11\n#define BUZZER "
                 << buz << "\n\nDHT dht(DHTPIN, DHTTYPE);\n\nvoid setup() {\n    Serial.begin(" << baud
                 << ");\n    pinMode(BUZZER, OUTPUT);\n    dht.begin();\n}\n\nvoid loop() {\n"
                    "    float t = dht.readTemperature();\n    if (isnan(t)) {\n"
                    "        Serial.println(\"DHT11 read failed\");\n        delay(1000);\n        return;\n    }\n"
                    "    Serial.print(\"Temperature: \");\n    Serial.println(t);\n"
                    "    if (t > " << th.str() << ") digitalWrite(BUZZER, HIGH);\n"
                    "    else digitalWrite(BUZZER, LOW);\n    delay(1000);\n}\n";
            out.libraries = json::array({"DHT sensor library", "Adafruit Unified Sensor"});
            out.summary = "已生成 Arduino 工程源码：DHT11 温湿度采集 + 高温蜂鸣器报警";
        } else {
            json course_spec = spec;
            if (out.logic == "dht_print") course_spec["logic"] = "dht_print";
            const std::string sketch = arduino_sketch(course_spec);
            arduino_emit_sketch_pair(out, sketch);
            if (out.logic == "dht_print")
                out.libraries = json::array({"DHT sensor library", "Adafruit Unified Sensor"});
            out.summary = "已生成 Arduino 工程源码：" + out.logic;
            return out;
        }
        arduino_emit_sketch_pair(out, code.str());
        return out;
    }

    if (out.logic == "pwm_breath" || out.logic == "pwm_dim") {
        const std::string led = pin("led", "D9");
        code << "\nconst int LED_PIN = " << led << ";\n\nvoid setup() {\n    pinMode(LED_PIN, OUTPUT);\n}\n\n"
                "void loop() {\n";
        if (out.logic == "pwm_breath") {
            code << "    for (int duty = 0; duty <= 255; duty += 5) {\n"
                    "        analogWrite(LED_PIN, duty);\n        delay(20);\n    }\n"
                    "    for (int duty = 255; duty >= 0; duty -= 5) {\n"
                    "        analogWrite(LED_PIN, duty);\n        delay(20);\n    }\n}\n";
            out.summary = "已生成 Arduino 工程源码：PWM 呼吸灯";
        } else {
            code << "    analogWrite(LED_PIN, 128);\n    delay(" << period << ");\n}\n";
            out.summary = "已生成 Arduino 工程源码：PWM 调光";
        }
        arduino_emit_sketch_pair(out, code.str());
        return out;
    }

    if (out.logic == "adc_serial" || out.logic == "adc_pwm") {
        const std::string adc = pin("potentiometer", "A0");
        if (out.logic == "adc_pwm") {
            const std::string led = pin("led", "D9");
            code << "\nconst int ADC_PIN = " << adc << ";\nconst int LED_PIN = " << led
                 << ";\n\nvoid setup() {\n    pinMode(LED_PIN, OUTPUT);\n    Serial.begin(" << baud
                 << ");\n}\n\nvoid loop() {\n    int raw = analogRead(ADC_PIN);\n"
                    "    int duty = map(raw, 0, 1023, 0, 255);\n    duty = constrain(duty, 0, 255);\n"
                    "    analogWrite(LED_PIN, duty);\n    Serial.println(raw);\n    delay(50);\n}\n";
            out.summary = "已生成 Arduino 工程源码：电位器调节 PWM 亮度";
        } else {
            code << "\nconst int ADC_PIN = " << adc << ";\n\nvoid setup() {\n    Serial.begin(" << baud
                 << ");\n}\n\nvoid loop() {\n    int raw = analogRead(ADC_PIN);\n"
                    "    Serial.print(\"ADC=\");\n    Serial.println(raw);\n    delay(" << period << ");\n}\n";
            out.summary = "已生成 Arduino 工程源码：模拟传感器读取并串口输出";
        }
        arduino_emit_sketch_pair(out, code.str());
        return out;
    }

    if (out.logic == "ultrasonic" || out.logic == "ultrasonic_serial") {
        const std::string trig = pin("HC-SR04", "D7");
        const std::string echo = pin("HC-SR04_ECHO", "D8");
        const std::string header =
            "#pragma once\n#include <Arduino.h>\n"
            "void hcsr04_begin(int trig_pin, int echo_pin);\n"
            "float hcsr04_read_cm();\n";
        const std::string source =
            "#include \"hcsr04.h\"\n\nstatic int g_trig = 7;\nstatic int g_echo = 8;\n\n"
            "void hcsr04_begin(int trig_pin, int echo_pin) {\n"
            "    g_trig = trig_pin;\n    g_echo = echo_pin;\n"
            "    pinMode(g_trig, OUTPUT);\n    pinMode(g_echo, INPUT);\n"
            "    digitalWrite(g_trig, LOW);\n}\n\n"
            "float hcsr04_read_cm() {\n"
            "    digitalWrite(g_trig, LOW);\n    delayMicroseconds(2);\n"
            "    digitalWrite(g_trig, HIGH);\n    delayMicroseconds(10);\n"
            "    digitalWrite(g_trig, LOW);\n"
            "    unsigned long us = pulseIn(g_echo, HIGH, 30000UL);\n"
            "    if (us == 0) return -1.0f;\n"
            "    return (float)us / 58.0f;\n}\n";
        arduino_emit_helper(out, "hcsr04", header, source);
        code << "#include \"hcsr04.h\"\n\nvoid setup() {\n    Serial.begin(" << baud
             << ");\n    hcsr04_begin(" << trig << ", " << echo << ");\n}\n\nvoid loop() {\n"
                "    float cm = hcsr04_read_cm();\n"
                "    if (cm < 0) Serial.println(\"HC-SR04 timeout\");\n"
                "    else { Serial.print(\"Distance: \"); Serial.print(cm); Serial.println(\" cm\"); }\n"
                "    delay(" << (period < 60 ? 60 : period) << ");\n}\n";
        arduino_emit_sketch_pair(out, code.str());
        out.summary = "已生成 Arduino 多文件工程：HC-SR04 超声波测距";
        return out;
    }

    if (out.logic == "servo" || out.logic == "servo_key") {
        const std::string servo = pin("servo", "D9");
        code << "#include <Servo.h>\n\nServo gate;\nconst int SERVO_PIN = " << servo << ";\n";
        if (out.logic == "servo_key") {
            const std::string key = pin("key", "D4");
            code << "const int KEY_PIN = " << key << ";\nint angle = 0;\n\nvoid setup() {\n"
                    "    gate.attach(SERVO_PIN);\n    pinMode(KEY_PIN, INPUT);\n    gate.write(angle);\n}\n\n"
                    "void loop() {\n    if (digitalRead(KEY_PIN) == HIGH) {\n        delay(20);\n"
                    "        if (digitalRead(KEY_PIN) == HIGH) {\n"
                    "            angle = (angle == 0) ? 90 : 0;\n            gate.write(angle);\n"
                    "            while (digitalRead(KEY_PIN) == HIGH) {}\n        }\n    }\n    delay(10);\n}\n";
            out.summary = "已生成 Arduino 工程源码：按键切换舵机角度";
        } else {
            code << "\nvoid setup() {\n    gate.attach(SERVO_PIN);\n}\n\nvoid loop() {\n"
                    "    gate.write(0);\n    delay(800);\n    gate.write(90);\n    delay(800);\n"
                    "    gate.write(180);\n    delay(800);\n}\n";
            out.summary = "已生成 Arduino 工程源码：舵机往复转动";
        }
        arduino_emit_sketch_pair(out, code.str());
        return out;
    }

    if (out.logic == "oled_i2c") {
        const std::string header =
            "#pragma once\n#include <Arduino.h>\n"
            "bool ssd1306_begin();\n"
            "void ssd1306_clear();\n"
            "void ssd1306_print(const char* text);\n";
        const std::string source =
            "#include \"ssd1306.h\"\n#include <Wire.h>\n\n"
            "static const uint8_t kAddr = 0x3C;\n\n"
            "static void ssd1306_cmd(uint8_t cmd) {\n"
            "    Wire.beginTransmission(kAddr);\n    Wire.write(0x00);\n    Wire.write(cmd);\n"
            "    Wire.endTransmission();\n}\n\n"
            "bool ssd1306_begin() {\n"
            "    Wire.begin();\n    delay(50);\n"
            "    ssd1306_cmd(0xAE); ssd1306_cmd(0xD5); ssd1306_cmd(0x80);\n"
            "    ssd1306_cmd(0xA8); ssd1306_cmd(0x3F); ssd1306_cmd(0xD3); ssd1306_cmd(0x00);\n"
            "    ssd1306_cmd(0x40); ssd1306_cmd(0x8D); ssd1306_cmd(0x14);\n"
            "    ssd1306_cmd(0x20); ssd1306_cmd(0x00); ssd1306_cmd(0xA1); ssd1306_cmd(0xC8);\n"
            "    ssd1306_cmd(0xDA); ssd1306_cmd(0x12); ssd1306_cmd(0x81); ssd1306_cmd(0xCF);\n"
            "    ssd1306_cmd(0xD9); ssd1306_cmd(0xF1); ssd1306_cmd(0xDB); ssd1306_cmd(0x40);\n"
            "    ssd1306_cmd(0xA4); ssd1306_cmd(0xA6); ssd1306_cmd(0xAF);\n"
            "    ssd1306_clear();\n    return true;\n}\n\n"
            "void ssd1306_clear() {\n"
            "    ssd1306_cmd(0x21); ssd1306_cmd(0); ssd1306_cmd(127);\n"
            "    ssd1306_cmd(0x22); ssd1306_cmd(0); ssd1306_cmd(7);\n"
            "    for (int i = 0; i < 1024; ++i) {\n"
            "        Wire.beginTransmission(kAddr);\n        Wire.write(0x40);\n"
            "        for (int n = 0; n < 16 && i < 1024; ++n, ++i) Wire.write(0x00);\n"
            "        --i;\n        Wire.endTransmission();\n    }\n}\n\n"
            "void ssd1306_print(const char* text) {\n"
            "    ssd1306_cmd(0x21); ssd1306_cmd(0); ssd1306_cmd(127);\n"
            "    ssd1306_cmd(0x22); ssd1306_cmd(0); ssd1306_cmd(0);\n"
            "    Wire.beginTransmission(kAddr);\n    Wire.write(0x40);\n"
            "    for (int i = 0; text && text[i] && i < 16; ++i) {\n"
            "        for (int col = 0; col < 6; ++col) Wire.write(col == 5 ? 0x00 : 0x7E);\n"
            "    }\n    Wire.endTransmission();\n}\n";
        arduino_emit_helper(out, "ssd1306", header, source);
        code << "#include \"ssd1306.h\"\n\nvoid setup() {\n    ssd1306_begin();\n"
                "    ssd1306_print(\"EmbedBuddy\");\n}\n\nvoid loop() {\n    delay(1000);\n}\n";
        arduino_emit_sketch_pair(out, code.str());
        out.summary = "已生成 Arduino 多文件工程：I2C SSD1306 OLED 显示";
        return out;
    }

    if (out.logic == "relay") {
        const std::string relay = pin("relay", "D7");
        code << "\nconst int RELAY_PIN = " << relay << ";\n\nvoid setup() {\n    pinMode(RELAY_PIN, OUTPUT);\n"
                "    digitalWrite(RELAY_PIN, LOW);\n}\n\nvoid loop() {\n    digitalWrite(RELAY_PIN, HIGH);\n"
                "    delay(" << period << ");\n    digitalWrite(RELAY_PIN, LOW);\n    delay(" << period << ");\n}\n";
        arduino_emit_sketch_pair(out, code.str());
        out.summary = "已生成 Arduino 工程源码：继电器周期吸合";
        return out;
    }

    if (out.logic == "motor_pwm") {
        const std::string pwm = pin("motor_pwm", "D5");
        const std::string dir = pin("motor_dir", "D6");
        code << "\nconst int MOTOR_PWM = " << pwm << ";\nconst int MOTOR_DIR = " << dir
             << ";\n\nvoid setup() {\n    pinMode(MOTOR_PWM, OUTPUT);\n    pinMode(MOTOR_DIR, OUTPUT);\n"
                "    digitalWrite(MOTOR_DIR, HIGH);\n}\n\nvoid loop() {\n    analogWrite(MOTOR_PWM, 180);\n"
                "    delay(" << period << ");\n    analogWrite(MOTOR_PWM, 0);\n    delay(" << period << ");\n}\n";
        arduino_emit_sketch_pair(out, code.str());
        out.summary = "已生成 Arduino 工程源码：电机 PWM 调速";
        return out;
    }

    const std::string led = pin("led", "D13");
    code << "\nconst int LED_PIN = " << led << ";\n\nvoid setup() {\n    pinMode(LED_PIN, OUTPUT);\n}\n\n"
            "void loop() {\n    digitalWrite(LED_PIN, HIGH);\n    delay(" << period
         << ");\n    digitalWrite(LED_PIN, LOW);\n    delay(" << period << ");\n}\n";
    arduino_emit_sketch_pair(out, code.str());
    out.summary = "已生成 Arduino 工程源码：LED 闪烁";
    return out;
}

inline bool arduino_template_supported(const json& spec, const std::string& input) {
    const std::string logic = arduino_detect_logic(spec, input);
    static const std::set<std::string> supported = {
        "led_blink", "key_hold", "key_toggle", "dht_buzzer", "dht_print", "buzzer_drive",
        "usart_periodic", "pwm_breath", "pwm_dim", "adc_serial", "adc_pwm", "ultrasonic",
        "ultrasonic_serial", "servo", "servo_key", "oled_i2c", "relay", "motor_pwm"};
    return supported.count(logic) != 0;
}

}  // namespace mwb
