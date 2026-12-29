#pragma once
// Arduino Uno / Nano / Mega 2560 board metadata, pin maps and toolchain identifiers.
// Keep Uno defaults compatible with the original ATmega328P lookup.
#include "common.h"
#include <algorithm>
#include <cctype>
#include <regex>
#include <set>
#include <string>
#include <vector>

namespace mwb {

inline std::string arduino_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

inline std::string arduino_upper(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return s;
}

inline json arduino_pin_list(const std::vector<std::string>& pins) {
    json arr = json::array();
    for (const auto& p : pins) arr.push_back(p);
    return arr;
}

inline json make_arduino_board(const std::string& id, const std::string& name, const std::string& mcu,
                               const std::vector<std::string>& match, const std::vector<std::string>& digital,
                               const std::vector<std::string>& analog, const std::vector<std::string>& pwm,
                               const std::vector<std::string>& uart, const std::vector<std::string>& i2c,
                               const std::vector<std::string>& spi, const std::vector<std::string>& notes,
                               const std::string& fqbn, const std::string& pio_env, const std::string& pio_board,
                               int analog_base) {
    return json{
        {"id", id},
        {"name", name},
        {"mcu", mcu},
        {"match", match},
        {"voltage", "5V"},
        {"logic", "5V"},
        {"framework", "arduino"},
        {"platform", "arduino"},
        {"onboard_led", "D13"},
        {"digital_pins", arduino_pin_list(digital)},
        {"analog_pins", arduino_pin_list(analog)},
        {"pwm_pins", arduino_pin_list(pwm)},
        {"uart", arduino_pin_list(uart)},
        {"i2c", arduino_pin_list(i2c)},
        {"spi", arduino_pin_list(spi)},
        {"notes", arduino_pin_list(notes)},
        {"fqbn", fqbn},
        {"pio_env", pio_env},
        {"pio_board", pio_board},
        {"analog_base", analog_base},
        {"i2c_sda", i2c.empty() ? "A4" : i2c.front().substr(0, i2c.front().find('('))},
        {"i2c_scl", i2c.size() < 2 ? "A5" : i2c[1].substr(0, i2c[1].find('('))}
    };
}

inline std::vector<std::string> numbered_pins(const char* prefix, int first, int last) {
    std::vector<std::string> out;
    for (int i = first; i <= last; ++i) out.push_back(std::string(prefix) + std::to_string(i));
    return out;
}

inline const json& arduino_uno_board() {
    static const json board = make_arduino_board(
        "arduino_uno", "Arduino Uno", "ATmega328P",
        {"arduino uno", "uno", "atmega328", "atmega328p"},
        numbered_pins("D", 0, 13), numbered_pins("A", 0, 5),
        {"D3", "D5", "D6", "D9", "D10", "D11"},
        {"D0(RX)", "D1(TX)"}, {"A4(SDA)", "A5(SCL)"},
        {"D11(MOSI)", "D12(MISO)", "D13(SCK)", "D10(SS)"},
        {"D0/D1 与串口共用，烧录时勿占用", "A4/A5 为 I2C 默认引脚", "PWM 引脚为 D3/D5/D6/D9/D10/D11"},
        "arduino:avr:uno", "uno", "uno", 14);
    return board;
}

inline const json& arduino_nano_board() {
    static const json board = make_arduino_board(
        "arduino_nano", "Arduino Nano", "ATmega328P",
        {"arduino nano", "nano"},
        numbered_pins("D", 0, 13), numbered_pins("A", 0, 7),
        {"D3", "D5", "D6", "D9", "D10", "D11"},
        {"D0(RX)", "D1(TX)"}, {"A4(SDA)", "A5(SCL)"},
        {"D11(MOSI)", "D12(MISO)", "D13(SCK)", "D10(SS)"},
        {"D0/D1 与串口共用，烧录时勿占用", "A4/A5 为 I2C 默认引脚",
         "A6/A7 仅作模拟输入，不能当数字口使用", "PWM 引脚为 D3/D5/D6/D9/D10/D11"},
        "arduino:avr:nano", "nanoatmega328", "nanoatmega328", 14);
    return board;
}

inline const json& arduino_mega_board() {
    static const json board = make_arduino_board(
        "arduino_mega2560", "Arduino Mega 2560", "ATmega2560",
        {"arduino mega", "mega2560", "mega 2560", "atmega2560", "2560"},
        numbered_pins("D", 0, 53), numbered_pins("A", 0, 15),
        {"D2", "D3", "D4", "D5", "D6", "D7", "D8", "D9", "D10", "D11", "D12", "D13", "D44", "D45", "D46"},
        {"D0(RX0)", "D1(TX0)", "D19(RX1)", "D18(TX1)", "D17(RX2)", "D16(TX2)", "D15(RX3)", "D14(TX3)"},
        {"D20(SDA)", "D21(SCL)"},
        {"D51(MOSI)", "D50(MISO)", "D52(SCK)", "D53(SS)"},
        {"D0/D1 与 USB 串口共用，烧录时勿占用", "I2C 默认引脚为 D20(SDA)/D21(SCL)",
         "SPI 默认引脚为 D50(MISO)/D51(MOSI)/D52(SCK)/D53(SS)",
         "PWM 引脚为 D2-D13 与 D44-D46"},
        "arduino:avr:mega", "megaatmega2560", "megaatmega2560", 54);
    return board;
}

inline bool arduino_query_has_nano(const std::string& low) {
    return low.find("nano") != std::string::npos;
}

inline bool arduino_query_has_mega(const std::string& low) {
    if (low.find("atmega2560") != std::string::npos) return true;
    if (low.find("mega2560") != std::string::npos) return true;
    if (low.find("mega 2560") != std::string::npos) return true;
    if (std::regex_search(low, std::regex("\\bmega\\b"))) return true;
    if (std::regex_search(low, std::regex("\\b2560\\b")) &&
        (low.find("arduino") != std::string::npos || low.find("atmega") != std::string::npos ||
         low.find("avr") != std::string::npos))
        return true;
    return false;
}

inline bool arduino_query_is_avr(const std::string& low) {
    return low.find("arduino") != std::string::npos || low.find("uno") != std::string::npos ||
           low.find("atmega328") != std::string::npos || low.find("avr") != std::string::npos ||
           arduino_query_has_nano(low) || arduino_query_has_mega(low);
}

inline json find_arduino_board(const std::string& query) {
    const std::string low = arduino_lower(query);
    if (low.find("arduino_nano") != std::string::npos || arduino_query_has_nano(low))
        return arduino_nano_board();
    if (low.find("arduino_mega") != std::string::npos || arduino_query_has_mega(low))
        return arduino_mega_board();
    if (low.find("arduino_uno") != std::string::npos || low.find("uno") != std::string::npos ||
        low.find("atmega328") != std::string::npos || low.find("arduino") != std::string::npos ||
        low.find("avr") != std::string::npos)
        return arduino_uno_board();
    return json();
}

inline std::string arduino_board_id(const json& board) {
    if (board.is_object() && board.contains("id") && board["id"].is_string())
        return board["id"].get<std::string>();
    return "arduino_uno";
}

inline std::string arduino_fqbn(const std::string& mcu_or_board) {
    const json board = find_arduino_board(mcu_or_board);
    if (!board.is_null()) return board.value("fqbn", "arduino:avr:uno");
    return "arduino:avr:uno";
}

inline std::string arduino_normalize_pin(std::string pin) {
    pin = arduino_upper(pin);
    auto cut = pin.find('(');
    if (cut != std::string::npos) pin = pin.substr(0, cut);
    while (!pin.empty() && (pin.back() == ' ' || pin.back() == '\t')) pin.pop_back();
    if (pin.rfind("GPIO", 0) == 0) pin = "D" + pin.substr(4);
    if (!pin.empty() && std::isdigit(static_cast<unsigned char>(pin[0]))) pin = "D" + pin;
    return pin;
}

inline bool arduino_list_has_pin(const json& board, const char* key, const std::string& pin) {
    const std::string want = arduino_normalize_pin(pin);
    if (!board.contains(key) || !board[key].is_array()) return false;
    for (const auto& item : board[key]) {
        if (!item.is_string()) continue;
        if (arduino_normalize_pin(item.get<std::string>()) == want) return true;
    }
    return false;
}

inline bool arduino_pin_exists(const json& board, const std::string& pin) {
    return arduino_list_has_pin(board, "digital_pins", pin) ||
           arduino_list_has_pin(board, "analog_pins", pin);
}

inline bool arduino_pin_is_pwm(const json& board, const std::string& pin) {
    return arduino_list_has_pin(board, "pwm_pins", pin);
}

inline bool arduino_pin_is_analog(const json& board, const std::string& pin) {
    return arduino_list_has_pin(board, "analog_pins", pin);
}

inline int arduino_gpio_number(const json& board, const std::string& pin, int fallback = 13) {
    const std::string p = arduino_normalize_pin(pin);
    try {
        if (!p.empty() && p[0] == 'D') return std::stoi(p.substr(1));
        if (!p.empty() && p[0] == 'A') {
            const int analog_base = board.value("analog_base", 14);
            const int idx = std::stoi(p.substr(1));
            // Nano A6/A7 are analog-only and map to 20/21 in the Arduino core.
            if (board.value("id", "") == "arduino_nano" && idx >= 6) return 14 + idx;
            return analog_base + idx;
        }
    } catch (...) {}
    return fallback;
}

inline std::string arduino_i2c_sda(const json& board) {
    return board.value("i2c_sda", "A4");
}
inline std::string arduino_i2c_scl(const json& board) {
    return board.value("i2c_scl", "A5");
}

inline std::string arduino_platformio_ini(const json& board, const std::vector<std::string>& lib_deps) {
    const std::string env = board.value("pio_env", "uno");
    const std::string pio_board = board.value("pio_board", "uno");
    std::string ini = "[env:" + env + "]\nplatform = atmelavr\nboard = " + pio_board +
                      "\nframework = arduino\nmonitor_speed = 115200\n";
    if (!lib_deps.empty()) {
        ini += "lib_deps =\n";
        for (const auto& dep : lib_deps) ini += "    " + dep + "\n";
    }
    return ini;
}

inline std::string arduino_ide_board_label(const json& board) {
    const std::string id = board.value("id", "arduino_uno");
    if (id == "arduino_nano") return "Arduino Nano（Arduino AVR Boards，处理器 ATmega328P）";
    if (id == "arduino_mega2560") return "Arduino Mega or Mega 2560（Arduino AVR Boards）";
    return "Arduino Uno（Arduino AVR Boards）";
}

}  // namespace mwb
