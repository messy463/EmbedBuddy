#include "common.h"
#include "build.h"
#include "periph.h"
#include "coursework.h"
#include "requirements.h"
#include "project.h"
#include "llm.h"
#include "diagram.h"
#include "arduino_boards.h"
#include "arduino_gen.h"
#include <cmath>
#include <sstream>
#include <iomanip>
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <mutex>
#include <set>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <regex>

namespace mwb {

namespace fs = std::filesystem;

// ============================================================
// 通用辅助
// ============================================================
static std::string replace_all(std::string s, const std::string& from, const std::string& to) {
    if (from.empty()) return s;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

// 同一 GPIO 端口上的多个外设会让模板重复输出相同的时钟使能语句
// （例如 DHT11 与蜂鸣器都落在 GPIOB），这里把完全相同的 __HAL_RCC_*_CLK_ENABLE(); 行去重，
// 只保留首次出现的那一行，其余整行丢弃（不留下空行）。
static std::string dedupe_clk_enable_lines(const std::string& code) {
    std::istringstream in(code);
    std::ostringstream out;
    std::set<std::string> seen;
    std::string line;
    bool first = true;
    while (std::getline(in, line)) {
        if (!first) out << "\n";
        first = false;
        const size_t b = line.find_first_not_of(" \t\r");
        const size_t e = line.find_last_not_of(" \t\r");
        if (b != std::string::npos) {
            const std::string core = line.substr(b, e - b + 1);
            const bool is_clk = core.rfind("__HAL_RCC_", 0) == 0 &&
                                core.size() > 12 &&
                                core.compare(core.size() - 3, 3, "();") == 0;
            if (is_clk && !seen.insert(core).second) continue;
        }
        out << line;
    }
    if (!code.empty() && code.back() == '\n') out << "\n";
    return out.str();
}

// 线上/公网演示模式：不执行真实交叉编译（镜像轻、启动快、不占服务器资源）
static bool online_compile_disabled() {
    for (const char* k : {"MINIBUDDY_NO_COMPILE", "MINIBUDDY_ONLINE"}) {
        if (const char* v = std::getenv(k))
            if (*v && std::string(v) != "0") return true;
    }
    return false;
}

static std::string html_escape(std::string s) {
    s = replace_all(std::move(s), "&", "&amp;");
    s = replace_all(std::move(s), "<", "&lt;");
    s = replace_all(std::move(s), ">", "&gt;");
    s = replace_all(std::move(s), "\"", "&quot;");
    s = replace_all(std::move(s), "'", "&#39;");
    return s;
}

static std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}


// ============================================================
// 极简 ZIP（store 模式，无压缩）+ CRC32
// ============================================================
static uint32_t crc32(const std::string& s) {
    static std::once_flag flag;
    static uint32_t table[256];
    std::call_once(flag, [] {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k)
                c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
    });
    uint32_t c = 0xFFFFFFFFu;
    for (unsigned char b : s) c = table[(c ^ b) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

static void put_u16(std::string& out, uint16_t v) {
    out.push_back((char)(v & 0xFF));
    out.push_back((char)((v >> 8) & 0xFF));
}
static void put_u32(std::string& out, uint32_t v) {
    out.push_back((char)(v & 0xFF));
    out.push_back((char)((v >> 8) & 0xFF));
    out.push_back((char)((v >> 16) & 0xFF));
    out.push_back((char)((v >> 24) & 0xFF));
}

static std::string make_zip(const std::vector<std::pair<std::string, std::string>>& files) {
    std::string zip;
    std::vector<uint32_t> offsets;
    for (const auto& [name, content] : files) {
        offsets.push_back((uint32_t)zip.size());
        uint32_t crc = crc32(content);
        put_u32(zip, 0x04034b50);        // local header
        put_u16(zip, 20);                // version needed
        put_u16(zip, 0x0800);            // flags: UTF-8
        put_u16(zip, 0);                 // method: store
        put_u16(zip, 0);                 // time
        put_u16(zip, 0x21);              // date 1980-01-01
        put_u32(zip, crc);
        put_u32(zip, (uint32_t)content.size());
        put_u32(zip, (uint32_t)content.size());
        put_u16(zip, (uint16_t)name.size());
        put_u16(zip, 0);                 // extra len
        zip += name;
        zip += content;
    }
    size_t cd_start = zip.size();
    for (size_t i = 0; i < files.size(); ++i) {
        const auto& [name, content] = files[i];
        uint32_t crc = crc32(content);
        put_u32(zip, 0x02014b50);        // central dir header
        put_u16(zip, 20);
        put_u16(zip, 20);
        put_u16(zip, 0x0800);
        put_u16(zip, 0);
        put_u16(zip, 0);
        put_u16(zip, 0x21);
        put_u32(zip, crc);
        put_u32(zip, (uint32_t)content.size());
        put_u32(zip, (uint32_t)content.size());
        put_u16(zip, (uint16_t)name.size());
        put_u16(zip, 0);
        put_u16(zip, 0);
        put_u16(zip, 0);
        put_u16(zip, 0);
        put_u32(zip, 0);
        put_u32(zip, offsets[i]);
        zip += name;
    }
    size_t cd_size = zip.size() - cd_start;
    put_u32(zip, 0x06054b50);            // end of central dir
    put_u16(zip, 0);
    put_u16(zip, 0);
    put_u16(zip, (uint16_t)files.size());
    put_u16(zip, (uint16_t)files.size());
    put_u32(zip, (uint32_t)cd_size);
    put_u32(zip, (uint32_t)cd_start);
    put_u16(zip, 0);
    return zip;
}

// ============================================================
// 板卡信息库
// ============================================================
static const json& board_db() {
    static json db = [] {
        json value = json::parse(R"JSON({
  "stm32f103c8t6": {
    "name": "STM32F103C8T6 (Blue Pill)",
    "mcu": "STM32F103C8T6",
    "match": ["stm32f103", "bluepill", "blue pill", "c8t6", "f103c8"],
    "voltage": "3.3V",
    "logic": "3.3V（PB3/PB4/PA15 等少数引脚 5V 容忍）",
    "framework": "stm32cube",
    "platform": "stm32",
    "onboard_led": "PC13",
    "digital_pins": ["PA0","PA1","PA2","PA3","PA4","PA5","PA6","PA7","PA8","PA9","PA10","PA11","PA12","PA13","PA14","PA15","PB0","PB1","PB3","PB4","PB5","PB6","PB7","PB8","PB9","PB10","PB11","PB12","PB13","PB14","PB15","PC13","PC14","PC15"],
    "analog_pins": ["PA0","PA1","PA2","PA3","PA4","PA5","PA6","PA7","PB0","PB1"],
    "pwm_pins": ["PA0","PA1","PA2","PA3","PA6","PA7","PA8","PA9","PA10","PA11","PB0","PB1","PB6","PB7","PB8","PB9"],
    "uart": ["PA9(TX1)", "PA10(RX1)", "PA2(TX2)", "PA3(RX2)", "PB10(TX3)", "PB11(RX3)"],
    "i2c": ["PB6(SCL1)", "PB7(SDA1)", "PB10(SCL2)", "PB11(SDA2)"],
    "spi": ["PA5(SCK1)", "PA6(MISO1)", "PA7(MOSI1)", "PB13(SCK2)", "PB14(MISO2)", "PB15(MOSI2)"],
    "notes": ["工作电压 3.3V，接 5V 器件需电平转换", "PB3/PB4/PA15 为 JTAG 复用，作普通 GPIO 需重映射", "PC13/PC14/PC15 仅 2MHz 驱动能力"]
  },
  "esp32_devkit": {
    "name": "ESP32 DevKit V1",
    "mcu": "ESP32",
    "match": ["esp32", "esp32dev", "devkit"],
    "voltage": "3.3V",
    "logic": "3.3V",
    "framework": "arduino",
    "platform": "esp32",
    "onboard_led": "GPIO2",
    "digital_pins": ["GPIO2","GPIO4","GPIO5","GPIO18","GPIO19","GPIO21","GPIO22","GPIO23","GPIO25","GPIO26","GPIO27","GPIO32","GPIO33"],
    "analog_pins": ["GPIO32","GPIO33","GPIO34","GPIO35"],
    "pwm_pins": ["GPIO2","GPIO4","GPIO5","GPIO18","GPIO19","GPIO21","GPIO22","GPIO23","GPIO25","GPIO26","GPIO27"],
    "uart": ["GPIO1(TX0)", "GPIO3(RX0)"],
    "i2c": ["GPIO21(SDA)", "GPIO22(SCL)"],
    "spi": ["GPIO18(SCK)", "GPIO19(MISO)", "GPIO23(MOSI)", "GPIO5(SS)"],
    "notes": ["工作电压 3.3V，不可将 5V 信号直接接入 GPIO", "GPIO34/35 仅输入，不能作为输出", "GPIO0/2/12/15 等引脚可能影响启动模式"]
  }
})JSON");
        value["arduino_uno"] = arduino_uno_board();
        value["arduino_nano"] = arduino_nano_board();
        value["arduino_mega2560"] = arduino_mega_board();
        return value;
    }();
    return db;
}

json find_board(const std::string& mcu) {
    const json arduino = find_arduino_board(mcu);
    if (!arduino.is_null()) return arduino;
    std::string low = to_lower(mcu);
    for (const auto& [key, val] : board_db().items()) {
        if (val.value("platform", "") == "arduino") continue;
        for (const auto& m : val["match"]) {
            if (low.find(to_lower(m.get<std::string>())) != std::string::npos)
                return val;
        }
    }
    return json();
}

// ============================================================
// 元器件/芯片 官网链接库
// ============================================================
static const json& mcu_link_db() {
    static const json db = json::parse(R"JSON({
  "stm32f103c8t6": {
    "name": "STM32F103C8T6",
    "vendor": "ST 意法半导体",
    "url": "https://www.st.com/zh/microcontrollers-microprocessors/stm32f103c8.html",
    "datasheet": "https://www.st.com/resource/en/datasheet/stm32f103c8.pdf"
  },
  "atmega328p": {
    "name": "ATmega328P",
    "vendor": "Microchip 微芯",
    "url": "https://www.microchip.com/en-us/product/ATmega328P",
    "datasheet": "https://ww1.microchip.com/downloads/en/DeviceDoc/Atmel-7810-Automotive-Microcontrollers-ATmega328P_Datasheet.pdf"
  },
  "atmega2560": {
    "name": "ATmega2560",
    "vendor": "Microchip 微芯",
    "url": "https://www.microchip.com/en-us/product/ATmega2560",
    "datasheet": "https://ww1.microchip.com/downloads/en/DeviceDoc/ATmega640-1280-1281-2560-2561-Datasheet-DS40002211A.pdf"
  },
  "arduino nano": {
    "name": "ATmega328P",
    "vendor": "Microchip 微芯",
    "url": "https://www.microchip.com/en-us/product/ATmega328P",
    "datasheet": "https://ww1.microchip.com/downloads/en/DeviceDoc/Atmel-7810-Automotive-Microcontrollers-ATmega328P_Datasheet.pdf"
  },
  "esp32": {
    "name": "ESP32",
    "vendor": "乐鑫 Espressif",
    "url": "https://www.espressif.com/zh-hans/products/socs/esp32",
    "datasheet": "https://www.espressif.com/sites/default/files/documentation/esp32_datasheet_cn.pdf"
  }
})JSON");
    return db;
}

json find_mcu_link(const std::string& mcu) {
    std::string low = to_lower(mcu);
    for (const auto& [key, val] : mcu_link_db().items()) {
        if (low.find(key) != std::string::npos) return val;
    }
    return json();
}

// ============================================================
// 工具 1：board_info_query —— 查询板卡
// ============================================================
class BoardInfoQueryTool : public Tool {
public:
    std::string name() const override { return "board_info_query"; }
    std::string description() const override { return "查询开发板参数、引脚映射、支持外设"; }
    ToolResult run(const json& args) override {
        ToolResult r;
        std::string mcu = args.value("mcu", "");
        json board = find_board(mcu);
        if (board.is_null()) {
            r.ok = false;
            r.error = "未识别的板卡型号: " + mcu;
            return r;
        }
        r.data = board;
        // 附加芯片官网链接
        json link = find_mcu_link(mcu);
        if (!link.is_null()) {
            r.data["vendor"] = link.value("vendor", "");
            r.data["vendor_url"] = link.value("url", "");
            r.data["datasheet_url"] = link.value("datasheet", "");
        }
        std::ostringstream os;
        os << "[板卡] " << board["name"].get<std::string>() << "\n";
        os << "  MCU      : " << board["mcu"].get<std::string>() << "\n";
        if (!link.is_null()) {
            os << "  厂商     : " << link.value("vendor", "") << "\n";
            os << "  官网     : " << link.value("url", "") << "\n";
            if (!link.value("datasheet", "").empty())
                os << "  数据手册 : " << link.value("datasheet", "") << "\n";
        }
        os << "  工作电压 : " << board["voltage"].get<std::string>() << "\n";
        os << "  逻辑电平 : " << board["logic"].get<std::string>() << "\n";
        os << "  板载 LED : " << board["onboard_led"].get<std::string>() << "\n";
        os << "  数字引脚 : " << board["digital_pins"].size() << " 个\n";
        os << "  模拟引脚 : " << board["analog_pins"].size() << " 个\n";
        os << "  PWM 引脚 : " << board["pwm_pins"].size() << " 个\n";
        os << "  UART     : " << join(board["uart"]) << "\n";
        os << "  I2C      : " << join(board["i2c"]) << "\n";
        os << "  SPI      : " << join(board["spi"]) << "\n";
        os << "  注意     :\n";
        for (auto& n : board["notes"]) os << "    - " << n.get<std::string>() << "\n";
        r.output = os.str();
        return r;
    }
private:
    static std::string join(const json& arr) {
        std::string s;
        for (size_t i = 0; i < arr.size(); ++i) {
            if (i) s += ", ";
            s += arr[i].get<std::string>();
        }
        return s;
    }
};

// ============================================================
// 工具 2：pin_validate —— 引脚冲突与硬件风险校验
// ============================================================
class PinValidateTool : public Tool {
public:
    std::string name() const override { return "pin_validate"; }
    std::string description() const override { return "引脚冲突校验、复用冲突与电压/驱动风险检查"; }
    ToolResult run(const json& args) override {
        ToolResult r;
        std::string mcu = args.value("mcu", "");
        json board = find_board(mcu);
        if (board.is_null()) {
            r.ok = false;
            r.error = "未识别的板卡型号: " + mcu;
            return r;
        }
        json assigns = args.value("assigns", json::array());

        json results = json::array();
        std::map<std::string, std::string> used;   // pin -> 外设名
        std::map<std::string, std::string> special; // pin -> 复用功能

        // 构建复用功能映射
        for (auto& s : board.value("uart", json::array()))
            special[pin_of(s.get<std::string>())] = "UART";
        for (auto& s : board.value("i2c", json::array()))
            special[pin_of(s.get<std::string>())] = "I2C";
        for (auto& s : board.value("spi", json::array()))
            special[pin_of(s.get<std::string>())] = "SPI";

        for (auto& a : assigns) {
            std::string name = a.value("name", "?");
            std::string pin = a.value("pin", "");
            std::string load = to_lower(a.value("load", "low"));
            std::string voltage = a.value("voltage", "");
            json item = {{"name", name}, {"pin", pin}};

            // 1) 引脚合法性
            if (pin.empty()) {
                item["level"] = "warn";
                item["msg"] = name + " 未指定引脚，需确认";
                results.push_back(item);
                continue;
            }
            if (board.value("platform", "") == "arduino" && !arduino_pin_exists(board, pin)) {
                item["level"] = "error";
                item["msg"] = name + " 的引脚 " + pin + " 不属于 " + board.value("name", mcu) + " 的可用数字/模拟口";
                results.push_back(item);
                continue;
            }
            const std::string assign_type = to_lower(a.value("type", ""));
            if (board.value("platform", "") == "arduino" && assign_type == "pwm" && !arduino_pin_is_pwm(board, pin)) {
                item["level"] = "error";
                item["msg"] = name + " 需要 PWM，但 " + pin + " 不是 " + board.value("name", mcu) + " 的 PWM 引脚";
                results.push_back(item);
                continue;
            }
            if (board.value("platform", "") == "arduino" && assign_type == "analog" && !arduino_pin_is_analog(board, pin)) {
                item["level"] = "error";
                item["msg"] = name + " 需要模拟输入，但 " + pin + " 不是 " + board.value("name", mcu) + " 的模拟引脚";
                results.push_back(item);
                continue;
            }
            // 2) 冲突检查
            if (used.count(pin)) {
                item["level"] = "error";
                item["msg"] = "引脚冲突：" + pin + " 已被 " + used[pin] + " 占用";
                results.push_back(item);
                continue;
            }
            used[pin] = name;
            // 3) 复用冲突
            if (special.count(pin)) {
                item["level"] = "warn";
                item["msg"] = pin + " 为 " + special[pin] + " 复用引脚，作普通 GPIO 需注意重映射";
                results.push_back(item);
                continue;
            }
            // 4) 电压风险
            std::string logic = board.value("logic", "");
            if (!voltage.empty() && logic.find(voltage) == std::string::npos &&
                !voltage.empty() && voltage != board.value("voltage", "")) {
                item["level"] = "warn";
                item["msg"] = name + " 电压 " + voltage + " 与板卡逻辑 " + logic + " 不匹配，需电平转换";
                results.push_back(item);
                continue;
            }
            // 5) 功率负载
            if (load == "high") {
                item["level"] = "warn";
                item["msg"] = name + " 为大功率/感性负载，GPIO 不可直接驱动，需三极管/MOSFET + 续流二极管";
                results.push_back(item);
                continue;
            }
            item["level"] = "ok";
            item["msg"] = name + " @ " + pin + " 校验通过";
            results.push_back(item);
        }

        // 组件化外设：引脚复用 / 外设资源 / 中断 / 时钟 / 硬件约束检查
        json spec = args.contains("spec") ? args["spec"] : json::object();
        if (spec.is_object() && spec.contains("components") && spec["components"].is_array()) {
            ComponentSpec cs = component_spec_from_json(spec);
            for (const auto& i : validate_component_spec(cs)) {
                std::string msg = i.message;
                if (!i.suggestion.empty()) msg += "（建议：" + i.suggestion + "）";
                results.push_back({{"name", "组件资源"}, {"pin", "-"},
                                   {"level", i.severity == "error" ? "error" : "warn"},
                                   {"msg", msg}});
            }
        }

        r.data = results;
        std::ostringstream os;
        int n_ok = 0, n_warn = 0, n_err = 0;
        for (auto& it : results) {
            std::string lv = it.value("level", "ok");
            if (lv == "ok") n_ok++;
            else if (lv == "warn") n_warn++;
            else n_err++;
            os << "[" << (lv == "ok" ? "OK" : lv == "warn" ? "WARN" : "ERROR")
               << "] " << it["msg"].get<std::string>() << "\n";
        }
        os << "\n校验结果：通过 " << n_ok << "，警告 " << n_warn << "，错误 " << n_err;
        r.output = os.str();
        return r;
    }
private:
    static std::string pin_of(const std::string& s) {
        // "PA9(TX1)" -> "PA9"
        auto p = s.find('(');
        return p == std::string::npos ? s : s.substr(0, p);
    }
};

// ============================================================
// 工具 3：firmware_codegen —— 固件代码生成
// ============================================================
struct HalPin { std::string port; std::string pin; std::string clk; };
static HalPin pin_to_hal(const std::string& pin) {
    std::string p = pin;
    std::transform(p.begin(), p.end(), p.begin(), [](unsigned char c){ return std::toupper(c); });
    if (p.empty() || p[0] != 'P') { HalPin h; h.port = "GPIOB"; h.pin = "GPIO_PIN_0"; h.clk = "__HAL_RCC_GPIOB_CLK_ENABLE()"; return h; }
    char port_ch = p[1];
    int num = std::stoi(p.substr(2));
    HalPin h;
    h.port = std::string("GPIO") + port_ch;
    h.pin = "GPIO_PIN_" + std::to_string(num);
    h.clk = "__HAL_RCC_" + h.port + "_CLK_ENABLE()";
    return h;
}
static int arduino_pin(const std::string& pin, const json& board = json()) {
    const json resolved = board.is_null() || board.empty() ? arduino_uno_board() : board;
    return arduino_gpio_number(resolved, pin, 13);
}

class FirmwareCodegenTool : public Tool {
public:
    std::string name() const override { return "firmware_codegen"; }
    std::string description() const override {
        return "生成单片机 C 代码：STM32 走外设组件组合引擎（GPIO/EXTI/USART/TIMER/PWM），"
               "Arduino/DHT11 走原有模板";
    }
    ToolResult run(const json& args) override {
        ToolResult r;
        std::string platform = args.value("platform", "stm32");
        std::string mcu = args.value("mcu", "");
        json spec = args.value("spec", json::object());

        if (spec.value("mode","") == "tb6612") {
            auto project = generate_tb6612_project(spec);
            for (const auto& file : project.files) r.files.emplace_back(file.first,file.second);
            r.output = project.summary;
            r.data = project.meta;
            return r;
        }
        // ① 优先走「大模型直接产出多文件工程」：不再局限内置的三套模板
        std::string why;
        if (try_llm_multifile(r, platform, mcu, spec, why)) {
            inject_fault(r);
            return r;
        }
        if (spec.value("mode","") == "custom") {
            r.ok = false;
            r.data["implementation_complete"] = false;
            r.error = "定制代码生成未完成：" + why;
            r.output = r.error + "。原工程保留；已生成文件可在任务生成目录查看，修正连接或需求后重试。";
            return r;
        }

        // ② 降级：外设组件组合引擎 / Arduino 模板 / STM32 模板
        if (platform == "stm32" && spec.value("mode", "") == "component")
            gen_components(r, spec);
        else if (platform == "arduino" || platform == "esp32")
            gen_arduino(r, spec, mcu);
        else
            gen_stm32(r, spec);
        if (!why.empty()) {
            // 明确告知用户「这次没走 AI」，杜绝静默降级
            r.data["llm_fallback"] = why;
            r.output = "【已回退到内置模板】" + why + "\n" + r.output;
        }
        if (spec.contains("recalled_memory") && spec["recalled_memory"].is_array() && !spec["recalled_memory"].empty()) {
            r.data["recalled_memory"] = spec["recalled_memory"];
            r.output += "\n【相关性召回】已带上与当前芯片/外设相关的长期偏好和历史任务，模板引脚保持原分配，未凭空改脚。";
            for (const auto& item : spec["recalled_memory"]) {
                if (!item.is_object()) continue;
                const auto text = item.value("input", "");
                if (text.find("PC13") != std::string::npos || text.find("PA9") != std::string::npos ||
                    text.find("PB5") != std::string::npos || text.find("D13") != std::string::npos)
                    r.output += "\n- 召回引脚线索：" + utf8_prefix(text, 80);
            }
        }
        inject_fault(r);
        return r;
    }

private:
    // 测试注入点：仅在显式设置 MINIBUDDY_INJECT_FAULT=1 时生效，
    // 用于验证「编译失败 → 诊断定位 → AI 修复 → 重新编译」闭环。
    static void inject_fault(ToolResult& r) {
        const char* inj = std::getenv("MINIBUDDY_INJECT_FAULT");
        if (!inj || inj[0] != '1' || r.files.empty()) return;
        std::string* body = nullptr;
        for (auto& f : r.files) {
            if (f.first.size() > 2 && f.first.substr(f.first.size() - 2) == ".c") { body = &f.second; break; }
        }
        if (!body) body = &r.files.front().second;
        const size_t nl = body->find('\n');
        if (nl != std::string::npos) {
            body->insert(nl + 1, "int __mwb_injected_fault = ;  /* injected for test */\n");
            r.output += "（测试模式：已注入一处编译错误）";
        }
    }

    // 大模型多文件输出的路径白名单校验（防穿越、防绝对路径、防奇怪扩展名）
    static bool valid_rel_path(const std::string& p) {
        if (p.empty() || p.size() > 200) return false;
        if (p.find("..") != std::string::npos) return false;
        if (p[0] == '/' || p[0] == '\\') return false;
        if (p.size() > 1 && p[1] == ':') return false;
        for (const char c : p) {
            const unsigned char uc = static_cast<unsigned char>(c);
            if (!(std::isalnum(uc) || c == '_' || c == '.' || c == '-' || c == '/')) return false;
        }
        static const char* exts[] = {".c", ".h", ".cpp", ".hpp", ".ino", ".md", ".json"};
        for (const char* e : exts) {
            const std::string es(e);
            if (p.size() > es.size() && p.compare(p.size() - es.size(), es.size(), es) == 0) return true;
        }
        return false;
    }

    // 返回 true 表示已用大模型结果填充 r.files；false 时 why 里写明降级原因
    static bool try_llm_multifile(ToolResult& r, const std::string& platform, const std::string& mcu,
                                  const json& spec, std::string& why) {
        auto reject = [&](const std::string& reason) {
            why = reason;
            if (!r.data.contains("validation_errors")) r.data["validation_errors"]=json::array();
            r.data["validation_errors"].push_back(reason);
            if (spec.value("mode","")=="custom" && spec.value("_validation_retry",0)==0) {
                json corrected=spec;
                corrected["_validation_retry"]=1;
                corrected["validation_feedback"]=reason+"。请修正后重新生成完整文件，保留original_request的全部需求。";
                return try_llm_multifile(r,platform,mcu,corrected,why);
            }
            return false;
        };
        if (const char* off = std::getenv("MINIBUDDY_NO_MULTIFILE")) {
            if (off[0] == '1') { why = "已通过 MINIBUDDY_NO_MULTIFILE=1 关闭 AI 生成"; return false; }
        }
        if (!LlmClient::enabled()) {
            why = "大模型未启用（缺 Key / Key 被禁用 / 模型名为空）";
            return false;
        }
        // 瞬态失败（超时、空响应）重试一次；配置类错误不重试，直接带出真实原因
        std::optional<json> out;
        std::string err_msg, err_kind;
        // Custom generation retries at the manifest/file boundary and keeps completed files.
        const int attempts=spec.value("mode","")=="custom" ? 1 : 2;
        for (int attempt = 0; attempt < attempts && !out; ++attempt) {
            out = LlmClient::generate_project(spec, platform, mcu);
            if (!out) {
                const auto error = LlmClient::last_error();
                err_msg = error.value("message", "模型未返回生成结果");
                err_kind = error.value("kind", "");
                r.data["model_error"] = error;
                const int status=error.value("http_status",0);
                if (err_kind == "configuration" || err_kind == "disabled" || err_kind=="cancelled" ||
                    (status>=400 && status<500 && status!=408 && status!=429)) break;
            }
        }
        if (!out) {
            why = "大模型调用失败：" + (err_msg.empty() ? std::string("未知原因") : err_msg);
            if (err_kind == "configuration")
                why += "（检查 API Key 是否为 sk- 开头、额度是否用尽）";
            else if (err_kind == "provider")
                why += "（模型名可能不存在，DeepSeek 只有 deepseek-chat / deepseek-reasoner）";
            return false;
        }
        if (!out->is_object() || !out->contains("files") || !(*out)["files"].is_array()) {
            why = "大模型返回不符合多文件协议";
            return false;
        }
        json files = json::array();
        std::set<std::string> seen;
        size_t total = 0;
        for (const auto& f : (*out)["files"]) {
            if (!f.is_object() || !f.contains("path") || !f["path"].is_string()) continue;
            const std::string path = f["path"].get<std::string>();
            const std::string content = f.contains("content") && f["content"].is_string()
                                            ? f["content"].get<std::string>() : std::string();
            if (!valid_rel_path(path)) { why = "大模型给出的路径不合法：" + path; return false; }
            if (content.size() > 64 * 1024) { why = "单个文件超过 64KB：" + path; return false; }
            std::string path_key=path;
            std::transform(path_key.begin(),path_key.end(),path_key.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
            if (!seen.insert(path_key).second) { why = "大模型给出重复文件：" + path; return false; }
            total += content.size();
            files.push_back(json{{"path", path}, {"content", content}});
        }
        if (files.empty()) { why = "大模型没有返回任何文件"; return false; }
        if (total > 512 * 1024) { why = "生成内容超过 512KB 上限"; return false; }
        if (platform == "stm32") {
            bool main_entry=false,clock_entry=false;
            for (const auto& f : files) {
                const auto body=f["content"].get<std::string>();
                main_entry |= std::regex_search(body,std::regex("\\bint\\s+main\\s*\\("));
                clock_entry |= std::regex_search(body,std::regex("\\b(Board_Init|SystemClock_Config)\\s*\\("));
            }
            if (!main_entry) return reject("大模型输出缺少 int main(void)");
            if (!clock_entry) return reject("大模型输出缺少时钟初始化");
        } else if (platform == "arduino" || platform == "esp32") {
            bool has_ino = false;
            for (const auto& f : files)
                if (f["path"].get<std::string>().find(".ino") != std::string::npos) has_ino = true;
            if (!has_ino) { why = "Arduino 工程缺少 .ino 主文件"; return false; }
        }
        std::map<std::string,std::string> generated;
        for (const auto& f : files) generated[f["path"].get<std::string>()]=f["content"].get<std::string>();
        if (platform=="stm32" && spec.value("mode","")=="custom" && !generated.count("README.md"))
            return reject("定制工程缺少README接线、依赖和使用说明");
        if (platform=="stm32") generated=package_stm32_spl_sources(generated).files;
        if (platform=="stm32") {
            // Deterministic SSD1306 addressing fix, line-scoped so font/bitmap rows are never touched.
            const std::regex addr_pair("0x20[uU]?\\s*,\\s*0x00[uU]?\\b");
            for (auto& kv : generated) {
                if (!std::regex_search(kv.first,std::regex("\\.(c|h|cpp|hpp|ino)$",std::regex::icase))) continue;
                std::string& text=kv.second;
                const bool page_cmd = text.find("0xB0")!=std::string::npos || text.find("0xb0")!=std::string::npos;
                const bool oled_init = text.find("0xAE")!=std::string::npos || text.find("0xae")!=std::string::npos ||
                                       text.find("0xAF")!=std::string::npos || text.find("0xaf")!=std::string::npos;
                if (!page_cmd || !oled_init) continue;
                std::string out;
                size_t pos=0;
                while (pos<=text.size()) {
                    const size_t nl=text.find('\n',pos);
                    const std::string line=text.substr(pos,nl==std::string::npos?std::string::npos:nl-pos);
                    const size_t first=line.find_first_not_of(" \t\r");
                    const bool brace_row=first!=std::string::npos && line[first]=='{';
                    out += (brace_row ? line : std::regex_replace(line,addr_pair,std::string("0x20, 0x02")));
                    if (nl==std::string::npos) break;
                    out.push_back('\n'); pos=nl+1;
                }
                text=out;
            }
        }
        if (platform=="stm32" && spec.value("mode","")=="custom") {
            auto has_in_sources=[&](const std::string& needle) {
                for (const auto& kv : generated) {
                    if (!std::regex_search(kv.first,std::regex("\\.(c|h|cpp|hpp|ino)$",std::regex::icase))) continue;
                    if (kv.second.find(needle)!=std::string::npos) return true;
                }
                return false;
            };
            auto regex_in_sources=[&](const std::regex& re) {
                for (const auto& kv : generated) {
                    if (!std::regex_search(kv.first,std::regex("\\.(c|h|cpp|hpp|ino)$",std::regex::icase))) continue;
                    if (std::regex_search(kv.second,re)) return true;
                }
                return false;
            };
            auto token_in_sources=[&](const std::string& tok) {
                return regex_in_sources(std::regex("\\b"+tok+"\\b"));
            };
            if (has_in_sources("I2C_Send7bitAddress") && !has_in_sources("I2C_CheckEvent"))
                return reject("硬件 I2C 等待 ADDR 后必须用 I2C_CheckEvent 清除 ADDR（它依次读 SR1/SR2；I2C_GetFlagStatus 不会清除 ADDR），否则发地址后 SCL 一直被拉低、传输必超时。请修正硬件 I2C 流程，或改用软件 I2C 实现");
            if ((has_in_sources("ADC_Cmd") || has_in_sources("ADC_Init(")) && !has_in_sources("RCC_ADCCLKConfig"))
                return reject("使用 ADC 时必须调用 RCC_ADCCLKConfig 把 ADCCLK 分频到 STM32F103 允许的 ≤14MHz（例如 RCC_ADCCLKConfig(RCC_PCLK2_Div6)），否则 RCC_DeInit 后默认 36MHz 超规格。请补充分频配置");
            for (char port : {'A','B','C','D','E','F','G'}) {
                const std::string gpio=std::string("GPIO")+port;
                if (token_in_sources(gpio) && !has_in_sources("RCC_APB2Periph_"+gpio))
                    return reject("源码使用了 "+gpio+" 但整个工程都没有使能它的时钟：请在使用前调用 RCC_APB2PeriphClockCmd(RCC_APB2Periph_"+gpio+", ENABLE)（在配置 GPIO 的函数开头开启）");
            }
            // TIM registers are 16-bit: an ARR/period macro above 65535 silently truncates (e.g. 71999 -> 6463).
            for (const auto& kv : generated) {
                if (!std::regex_search(kv.first,std::regex("\\.(c|h|cpp|hpp)$",std::regex::icase))) continue;
                const std::regex arr_def("#\\s*define\\s+[A-Za-z0-9_]*(?:ARR|PERIOD)[A-Za-z0-9_]*\\s+([0-9]+)[uU]?\\b");
                for (std::sregex_iterator it(kv.second.begin(),kv.second.end(),arr_def),end; it!=end; ++it) {
                    long long val=0;
                    try { val=std::stoll((*it)[1].str()); } catch (...) { continue; }
                    if (val>65535)
                        return reject("定时器周期/预分频寄存器是 16 位：源码中 "+(*it)[0].str()+" 超过 65535 会被静默截断（如 71999 变成 6463），PWM 频率与占空比会错乱。请改用合法组合（例如 1kHz: PSC=71, ARR=999）并同步比较值换算");
                }
            }
            if (has_in_sources("ADC_ResetCalibration") &&
                !(has_in_sources("ADC_GetResetCalibrationStatus") && has_in_sources("ADC_GetCalibrationStatus")))
                return reject("ADC 校准状态必须用 ADC_GetResetCalibrationStatus() 与 ADC_GetCalibrationStatus() 等待；SPL 没有 ADC_FLAG_RSTCAL/ADC_FLAG_CAL，ADC_FLAG_EOC 也不代表校准完成。请修正校准等待逻辑");
            if (has_in_sources("SPI_Init(") && token_in_sources("SPI1") &&
                token_in_sources("GPIO_Pin_3") && token_in_sources("GPIO_Pin_4") && token_in_sources("GPIO_Pin_5") &&
                !has_in_sources("GPIO_Remap_SPI1"))
                return reject("使用 SPI1 的 PB3/PB4/PB5 引脚必须先调用 GPIO_PinRemapConfig(GPIO_Remap_SPI1, ENABLE) 并关闭 JTAG（board.c 已关闭 JTAG）；当前未开启 SPI1 重映射，SPI 引脚不会有输出。请补上重映射，或改用默认 SPI1 引脚 PA5/PA6/PA7");
            if ((has_in_sources("SSD1306") || has_in_sources("ssd1306")) &&
                (has_in_sources("DrawString") || has_in_sources("DrawChar")) &&
                !regex_in_sources(std::regex("(font|Font|FONT)[A-Za-z0-9_]*\\s*\\[|\\[\\s*95\\s*\\]")))
                return reject("OLED 字符显示必须包含字库点阵表（例如 static const uint8_t font6x8[95][6]），不能把 ASCII 码/字符编号直接写入显存；请补充 5x7 或 6x8 字库并逐列绘制");
            // HC-SR04 style input capture: default STM32F103 TIM3 mapping is CH1=PA6, CH2=PA7, CH3=PB0, CH4=PB1.
            if (has_in_sources("TIM3_IRQHandler") && has_in_sources("TIM_GetCapture")) {
                int channel=0;
                for (int n=1;n<=4;++n) {
                    const std::regex used("(TIM_Channel_"+std::to_string(n)+"|TIM_GetCapture"+std::to_string(n)+"|TIM_IT_CC"+std::to_string(n)+")");
                    if (regex_in_sources(used)) { if (channel==0 || channel==n) channel=n; else channel=-1; }
                }
                std::string echo_port, echo_pin;
                for (const auto& kv : generated) {
                    std::smatch m;
                    if (std::regex_search(kv.second,m,std::regex("#\\s*define\\s+[A-Za-z0-9_]*ECHO[A-Za-z0-9_]*PORT\\s+(GPIO[A-G])"))) echo_port=m[1].str();
                    if (std::regex_search(kv.second,m,std::regex("#\\s*define\\s+[A-Za-z0-9_]*ECHO[A-Za-z0-9_]*PIN\\s+GPIO_Pin_([0-9]+)"))) echo_pin=m[1].str();
                }
                if (channel>=1 && !echo_pin.empty() && !echo_port.empty()) {
                    const char* expected[5]={"","PA6","PA7","PB0","PB1"};
                    const std::string actual=echo_port+(echo_pin=="0"?"0":echo_pin);
                    // Normalize PB01 -> PB1 style is unnecessary (GPIO_Pin_1 gives "1").
                    if (actual!=expected[channel])
                        return reject("TIM3 输入捕获通道与引脚不一致：ECHO 使用 "+actual+"，但 STM32F103 默认 TIM3_CH"+std::to_string(channel)+"="+expected[channel]+"。请按默认映射改用正确通道（PB1 对应 TIM3_CH4）或换引脚后重写，并同步 README");
                }
            }
        }
        if (platform=="stm32" && out->contains("connections") && (*out)["connections"].is_array()) {
            for (const auto& c : (*out)["connections"]) {
                if (!c.is_object()) continue;
                std::string cn=c.value("name",""), dp=c.value("device_pin",""), cp=c.value("pin","");
                std::transform(cn.begin(),cn.end(),cn.begin(),[](unsigned char x){return static_cast<char>(std::tolower(x));});
                std::transform(dp.begin(),dp.end(),dp.begin(),[](unsigned char x){return static_cast<char>(std::tolower(x));});
                if (cn.find("uln2003")!=std::string::npos && std::regex_search(dp,std::regex("^out[1-4]")) &&
                    std::regex_search(cp,std::regex("^P[A-G](?:1[0-5]|[0-9])$")))
                    return reject("ULN2003 的 OUT1~OUT4 是输出到步进电机四相，MCU 的 GPIO 必须接 IN1~IN4；请修正 connections（ULN2003 的 IN1..IN4 对应 PAx）并同步 README");
            }
        }
        why = check_requested_code(spec,generated,platform=="stm32");
        if (!why.empty()) return reject(why);
        if (platform=="stm32" && spec.value("mode","")=="custom" &&
            (!generated.count("Core/Inc/stm32f10x_conf.h") || !generated.count("README.md"))) {
            return reject("定制SPL工程缺少标准库配置头或README说明");
        }
        r.files.clear();
        std::ostringstream os;
        os << "大模型生成多文件工程（" << files.size() << " 个文件）：\n";
        for (const auto& f : generated) {
            r.files.emplace_back(f.first,f.second);
            os << "├─ " << f.first << "\n";
        }
        if (out->contains("summary") && (*out)["summary"].is_string())
            os << "说明：" << (*out)["summary"].get<std::string>() << "\n";
        r.data["llm_generated"] = true;
        if (out->contains("connections") && (*out)["connections"].is_array())
            r.data["hardware_connections"] = (*out)["connections"];
        r.data["file_count"] = static_cast<int>(files.size());
        r.output = os.str();
        return true;
    }

    // ---------------- 外设组件组合生成（STM32F1） ----------------
    static void gen_components(ToolResult& r, const json& spec) {
        ComponentSpec cs = component_spec_from_json(spec);
        if (cs.components.empty()) {
            r.ok = false;
            r.error = "组件化 spec 中没有外设组件";
            return;
        }
        GeneratedProject proj = generate_from_spec(cs);
        if (proj.files.empty()) {
            r.ok = false;
            r.error = "外设组件工程生成失败（无可用的平台后端）";
            return;
        }
        for (const auto& kv : proj.files) r.files.emplace_back(kv.first, kv.second);
        std::ostringstream os;
        os << proj.summary << "\n";
        os << "组合逻辑: " << cs.logic << "\n";
        os << "组件清单:\n";
        for (const auto& c : cs.components) {
            os << "  - " << c.name << "(" << c.id << ")";
            if (c.pins.is_object() && !c.pins.empty()) {
                os << "  引脚:";
                for (auto it = c.pins.begin(); it != c.pins.end(); ++it) {
                    os << " " << it.key() << "=";
                    os << (it.value().is_string() ? it.value().get<std::string>()
                                                  : it.value().dump());
                }
            }
            os << "\n";
        }
        r.output = os.str();
        json file_names = json::array();
        for (const auto& kv : proj.files) file_names.push_back(kv.first);
        r.data = {{"mode", "component"},
                  {"logic", cs.logic},
                  {"components", cs.to_json()["components"]},
                  {"files", file_names},
                  {"summary", proj.summary}};
    }

    static json find_assign(const json& spec, const std::string& name) {
        for (auto& a : spec.value("assigns", json::array()))
            if (a.value("name", "") == name) return a;
        return json::object();
    }

    static void gen_arduino(ToolResult& r, json spec, const std::string& mcu) {
        if (spec.value("mcu", "").empty()) spec["mcu"] = mcu;
        if (spec.value("board_id", "").empty()) {
            const json board = find_arduino_board(spec.value("mcu", mcu));
            if (!board.is_null()) spec["board_id"] = board.value("id", "arduino_uno");
        }
        const std::string logic = spec.value("logic", "");
        if (logic == "key_hold" || logic == "buzzer_drive" || logic == "usart_periodic" || logic == "dht_print") {
            const std::string code = arduino_sketch(spec);
            r.files.emplace_back("src/main.ino", code);
            r.files.emplace_back("Arduino/MiniEmbedBuddy/MiniEmbedBuddy.ino", code);
            r.data["framework"] = "arduino";
            r.data["ide_entry"] = "Arduino/MiniEmbedBuddy/MiniEmbedBuddy.ino";
            if (logic == "key_hold") r.output = "已生成 Arduino 工程源码：按键按住点亮 LED，松开熄灭";
            else if (logic == "buzzer_drive") r.output = "已生成 Arduino 工程源码：有源蜂鸣器驱动";
            else if (logic == "usart_periodic") r.output = "已生成 Arduino 工程源码：串口周期发送固定字符串";
            else r.output = "已生成 Arduino 工程源码：DHT11 读取并串口打印";
            return;
        }
        const std::string detected = arduino_detect_logic(spec, spec.value("original_request", ""));
        if (detected != "led_blink" && detected != "key_toggle" && detected != "dht_buzzer") {
            auto project = generate_arduino_project(spec);
            for (const auto& kv : project.files) r.files.emplace_back(kv.first, kv.second);
            r.output = project.summary;
            r.data["framework"] = "arduino";
            r.data["ide_entry"] = "Arduino/MiniEmbedBuddy/MiniEmbedBuddy.ino";
            r.data["logic"] = project.logic;
            r.data["libraries"] = project.libraries;
            r.data["assigns"] = project.assigns;
            return;
        }
        json assigns = spec.value("assigns", json::array());
        bool has_dht = false, has_key = false;
        for (auto& a : assigns) {
            std::string n = a.value("name", "");
            if (n == "DHT11") has_dht = true;
            if (n == "key") has_key = true;
        }
        const json board = find_arduino_board(spec.value("board_id", spec.value("mcu", mcu)));
        std::string led_pin = std::to_string(arduino_pin(find_assign(spec, "led").value("pin", "D13"), board));
        long long period_ms = spec.value("params", json::object()).value("period_ms", 500LL);

        std::string code;
        if (has_dht) {
            std::string dht = std::to_string(arduino_pin(find_assign(spec, "DHT11").value("pin", "D2"), board));
            std::string buz = std::to_string(arduino_pin(find_assign(spec, "buzzer").value("pin", "D3"), board));
            double thresh = spec.value("params", json::object()).value("threshold", 35.0);
            code = R"(#include <Arduino.h>
#include <DHT.h>

#define DHTPIN   {{DHT}}
#define DHTTYPE  DHT11
#define BUZZER   {{BUZ}}

DHT dht(DHTPIN, DHTTYPE);

void setup() {
    Serial.begin(115200);
    pinMode(BUZZER, OUTPUT);
    dht.begin();
}

void loop() {
    float t = dht.readTemperature();
    if (isnan(t)) {
        Serial.println("DHT11 read failed");
        delay(1000);
        return;
    }
    Serial.print("Temperature: ");
    Serial.println(t);
    if (t > {{THRESH}}) digitalWrite(BUZZER, HIGH);   // 高温报警
    else                 digitalWrite(BUZZER, LOW);
    delay(1000);
}
)";
            code = replace_all(code, "{{DHT}}", dht);
            code = replace_all(code, "{{BUZ}}", buz);
            std::ostringstream th; th << std::fixed << std::setprecision(1) << thresh;
            code = replace_all(code, "{{THRESH}}", th.str());
            r.files.emplace_back("src/main.ino", code);
            r.output = "已生成 Arduino 工程源码：DHT11 温湿度采集 + 高温蜂鸣器报警";
        } else if (has_key) {
            std::string key_pin = std::to_string(arduino_pin(find_assign(spec, "key").value("pin", "D4"), board));
            code = R"(#include <Arduino.h>

const int LED_PIN = {{LED}};
const int KEY_PIN = {{KEY}};

bool led_on = false;

void setup() {
    pinMode(LED_PIN, OUTPUT);
    pinMode(KEY_PIN, INPUT);          // 按键下拉，按下为高电平
}

void loop() {
    if (digitalRead(KEY_PIN) == HIGH) {
        delay(20);                    // 软件消抖
        if (digitalRead(KEY_PIN) == HIGH) {
            led_on = !led_on;         // 翻转 LED 状态
            digitalWrite(LED_PIN, led_on ? HIGH : LOW);
            while (digitalRead(KEY_PIN) == HIGH);  // 等待按键松开
        }
    }
    delay(10);
}
)";
            code = replace_all(code, "{{LED}}", led_pin);
            code = replace_all(code, "{{KEY}}", key_pin);
            r.files.emplace_back("src/main.ino", code);
            r.output = "已生成 Arduino 工程源码：按键控制 LED（按下翻转，含消抖）";
        } else {
            code = R"(#include <Arduino.h>

const int LED_PIN = {{LED}};

void setup() {
    pinMode(LED_PIN, OUTPUT);
}

void loop() {
    digitalWrite(LED_PIN, HIGH);
    delay({{MS}});
    digitalWrite(LED_PIN, LOW);
    delay({{MS}});
}
)";
            code = replace_all(code, "{{LED}}", led_pin);
            code = replace_all(code, "{{MS}}", std::to_string(period_ms));
            r.files.emplace_back("src/main.ino", code);
            r.output = "已生成 Arduino 工程源码：LED 闪烁";
        }
        // Arduino IDE requires the sketch filename to match its directory.
        // Keep src/main.ino for the existing PlatformIO / build-engine path.
        r.files.emplace_back("Arduino/MiniEmbedBuddy/MiniEmbedBuddy.ino", code);
        r.data["framework"] = "arduino";
        r.data["ide_entry"] = "Arduino/MiniEmbedBuddy/MiniEmbedBuddy.ino";
    }

    static void gen_stm32(ToolResult& r, const json& spec) {
        auto project = generate_stm32_spl_template(spec);
        if (project.files.empty()) {
            r.ok = false;
            r.error = "STM32 标准库模板生成失败，请检查 MCU、需求和引脚配置";
            return;
        }
        for (const auto& f : project.files) r.files.emplace_back(f.first, f.second);
        r.output = project.summary;
        r.data = project.meta;
    }

    static void gen_stm32_led(ToolResult& r, const json& spec) {
        HalPin led = pin_to_hal(find_assign(spec, "led").value("pin", "PC13"));
        long long ms = spec.value("params", json::object()).value("period_ms", 500LL);
        std::string main_c = R"(#include "stm32f1xx_hal.h"

void SystemClock_Config(void);
void Error_Handler(void);

#define LED_PORT {{LED_PORT}}
#define LED_PIN  {{LED_PIN}}

int main(void) {
    HAL_Init();
    SystemClock_Config();

    GPIO_InitTypeDef gpio = {0};
    {{LED_CLK}};
    gpio.Pin = LED_PIN;
    gpio.Mode = GPIO_MODE_OUTPUT_PP;
    gpio.Pull = GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(LED_PORT, &gpio);

    while (1) {
        HAL_GPIO_TogglePin(LED_PORT, LED_PIN);
        HAL_Delay({{MS}});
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
)";
        main_c = replace_all(main_c, "{{LED_PORT}}", led.port);
        main_c = replace_all(main_c, "{{LED_PIN}}", led.pin);
        main_c = replace_all(main_c, "{{LED_CLK}}", led.clk);
        main_c = replace_all(main_c, "{{MS}}", std::to_string(ms));
        main_c = dedupe_clk_enable_lines(main_c);
        r.files.emplace_back("src/main.c", main_c);
        r.output = "已生成 STM32 HAL 工程源码：LED 闪烁";
    }

    static void gen_stm32_key_led(ToolResult& r, const json& spec) {
        HalPin led = pin_to_hal(find_assign(spec, "led").value("pin", "PC13"));
        HalPin key = pin_to_hal(find_assign(spec, "key").value("pin", "PB5"));

        std::string main_c = R"(#include "stm32f1xx_hal.h"

void SystemClock_Config(void);
void Error_Handler(void);

#define LED_PORT {{LED_PORT}}
#define LED_PIN  {{LED_PIN}}
#define KEY_PORT {{KEY_PORT}}
#define KEY_PIN  {{KEY_PIN}}

int main(void) {
    HAL_Init();
    SystemClock_Config();

    GPIO_InitTypeDef gpio = {0};
    {{LED_CLK}};
    {{KEY_CLK}};

    /* LED 输出（推挽） */
    gpio.Pin = LED_PIN;
    gpio.Mode = GPIO_MODE_OUTPUT_PP;
    gpio.Pull = GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(LED_PORT, &gpio);

    /* 按键输入（下拉，按下高电平） */
    gpio.Pin = KEY_PIN;
    gpio.Mode = GPIO_MODE_INPUT;
    gpio.Pull = GPIO_PULLDOWN;
    HAL_GPIO_Init(KEY_PORT, &gpio);

    uint8_t led_on = 0;
    while (1) {
        if (HAL_GPIO_ReadPin(KEY_PORT, KEY_PIN) == GPIO_PIN_SET) {
            HAL_Delay(20);                                   /* 软件消抖 */
            if (HAL_GPIO_ReadPin(KEY_PORT, KEY_PIN) == GPIO_PIN_SET) {
                led_on = !led_on;                            /* 翻转 LED */
                HAL_GPIO_WritePin(LED_PORT, LED_PIN, led_on ? GPIO_PIN_SET : GPIO_PIN_RESET);
                while (HAL_GPIO_ReadPin(KEY_PORT, KEY_PIN) == GPIO_PIN_SET);  /* 等待松开 */
            }
        }
        HAL_Delay(10);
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
)";
        main_c = replace_all(main_c, "{{LED_PORT}}", led.port);
        main_c = replace_all(main_c, "{{LED_PIN}}", led.pin);
        main_c = replace_all(main_c, "{{LED_CLK}}", led.clk);
        main_c = replace_all(main_c, "{{KEY_PORT}}", key.port);
        main_c = replace_all(main_c, "{{KEY_PIN}}", key.pin);
        main_c = replace_all(main_c, "{{KEY_CLK}}", key.clk);
        main_c = dedupe_clk_enable_lines(main_c);
        r.files.emplace_back("src/main.c", main_c);
        r.output = "已生成 STM32 HAL 工程源码：按键控制 LED（按下翻转，含消抖）";
    }

    static void gen_stm32_dht(ToolResult& r, const json& spec) {
        HalPin dht = pin_to_hal(find_assign(spec, "DHT11").value("pin", "PB0"));
        HalPin buz = pin_to_hal(find_assign(spec, "buzzer").value("pin", "PB1"));
        double thresh = spec.value("params", json::object()).value("threshold", 35.0);

        std::string dht_h = R"(#ifndef __DHT11_H
#define __DHT11_H
#include "stm32f1xx_hal.h"
#include <stdint.h>

#define DHT11_GPIO_PORT  {{DHT_PORT}}
#define DHT11_GPIO_PIN   {{DHT_PIN}}

typedef struct {
    uint8_t humi_int;
    uint8_t humi_dec;
    uint8_t temp_int;
    uint8_t temp_dec;
    uint8_t ok;
} DHT11_Data_t;

DHT11_Data_t DHT11_Read(void);
#endif
)";
        dht_h = replace_all(dht_h, "{{DHT_PORT}}", dht.port);
        dht_h = replace_all(dht_h, "{{DHT_PIN}}", dht.pin);

        std::string dht_c = R"(#include "dht11.h"

static void DWT_Delay_us(uint32_t us) {
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
    uint32_t start = DWT->CYCCNT;
    uint32_t cycles = us * (SystemCoreClock / 1000000);
    while ((DWT->CYCCNT - start) < cycles) { }
}

static void DHT11_SetOut(void) {
    GPIO_InitTypeDef gpio = {0};
    gpio.Pin = DHT11_GPIO_PIN;
    gpio.Mode = GPIO_MODE_OUTPUT_OD;   // 开漏，配合上拉实现单总线
    gpio.Speed = GPIO_SPEED_FREQ_HIGH;
    HAL_GPIO_Init(DHT11_GPIO_PORT, &gpio);
}

static void DHT11_SetIn(void) {
    GPIO_InitTypeDef gpio = {0};
    gpio.Pin = DHT11_GPIO_PIN;
    gpio.Mode = GPIO_MODE_INPUT;
    gpio.Pull = GPIO_PULLUP;
    HAL_GPIO_Init(DHT11_GPIO_PORT, &gpio);
}

static uint8_t DHT11_ReadByte(void) {
    uint8_t val = 0;
    for (int i = 0; i < 8; ++i) {
        val <<= 1;
        uint32_t t = 0;
        while (HAL_GPIO_ReadPin(DHT11_GPIO_PORT, DHT11_GPIO_PIN) == GPIO_PIN_RESET)
            if (++t > 100) return 0;
        DWT_Delay_us(30);
        if (HAL_GPIO_ReadPin(DHT11_GPIO_PORT, DHT11_GPIO_PIN) == GPIO_PIN_SET) val |= 1;
        t = 0;
        while (HAL_GPIO_ReadPin(DHT11_GPIO_PORT, DHT11_GPIO_PIN) == GPIO_PIN_SET)
            if (++t > 100) break;
    }
    return val;
}

DHT11_Data_t DHT11_Read(void) {
    DHT11_Data_t d = {0};
    uint8_t buf[5] = {0};
    DHT11_SetOut();
    HAL_GPIO_WritePin(DHT11_GPIO_PORT, DHT11_GPIO_PIN, GPIO_PIN_RESET);
    HAL_Delay(18);                       // 起始信号拉低 18ms
    HAL_GPIO_WritePin(DHT11_GPIO_PORT, DHT11_GPIO_PIN, GPIO_PIN_SET);
    DWT_Delay_us(30);                    // 拉高 30us
    DHT11_SetIn();
    if (HAL_GPIO_ReadPin(DHT11_GPIO_PORT, DHT11_GPIO_PIN) == GPIO_PIN_RESET) {
        uint32_t t = 0;
        while (HAL_GPIO_ReadPin(DHT11_GPIO_PORT, DHT11_GPIO_PIN) == GPIO_PIN_RESET)
            if (++t > 200) return d;     // 等待响应低电平
        t = 0;
        while (HAL_GPIO_ReadPin(DHT11_GPIO_PORT, DHT11_GPIO_PIN) == GPIO_PIN_SET)
            if (++t > 200) return d;     // 等待响应高电平
        for (int i = 0; i < 5; ++i) buf[i] = DHT11_ReadByte();
        if ((uint8_t)(buf[0] + buf[1] + buf[2] + buf[3]) == buf[4]) {
            d.ok = 1;
            d.humi_int = buf[0]; d.humi_dec = buf[1];
            d.temp_int = buf[2]; d.temp_dec = buf[3];
        }
    }
    return d;
}
)";

        std::string main_c = R"(#include "stm32f1xx_hal.h"
#include "dht11.h"
#include <stdio.h>

void SystemClock_Config(void);
void Error_Handler(void);

#define BUZZER_PORT {{BZ_PORT}}
#define BUZZER_PIN  {{BZ_PIN}}
#define TEMP_THRESHOLD {{THRESH}}   /* 摄氏度 */

int main(void) {
    HAL_Init();
    SystemClock_Config();
    {{DHT_CLK}};
    {{BZ_CLK}};

    GPIO_InitTypeDef gpio = {0};
    gpio.Pin = BUZZER_PIN;
    gpio.Mode = GPIO_MODE_OUTPUT_PP;
    gpio.Pull = GPIO_NOPULL;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    HAL_GPIO_Init(BUZZER_PORT, &gpio);

    while (1) {
        DHT11_Data_t d = DHT11_Read();
        if (d.ok) {
            float t = d.temp_int + d.temp_dec * 0.1f;
            if (t > TEMP_THRESHOLD) HAL_GPIO_WritePin(BUZZER_PORT, BUZZER_PIN, GPIO_PIN_SET);  /* 报警 */
            else                    HAL_GPIO_WritePin(BUZZER_PORT, BUZZER_PIN, GPIO_PIN_RESET);
        }
        HAL_Delay(1000);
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
)";
        std::ostringstream th; th << std::fixed << std::setprecision(1) << thresh;
        main_c = replace_all(main_c, "{{BZ_PORT}}", buz.port);
        main_c = replace_all(main_c, "{{BZ_PIN}}", buz.pin);
        main_c = replace_all(main_c, "{{THRESH}}", th.str());
        main_c = replace_all(main_c, "{{DHT_CLK}}", dht.clk);
        main_c = replace_all(main_c, "{{BZ_CLK}}", buz.clk);
        main_c = dedupe_clk_enable_lines(main_c);

        r.files.emplace_back("src/main.c", main_c);
        r.files.emplace_back("src/dht11.h", dht_h);
        r.files.emplace_back("src/dht11.c", dht_c);
        r.output = "已生成 STM32 HAL 工程源码：DHT11 单总线驱动 + 高温蜂鸣器报警";
    }
};

// ============================================================
// 工具 4：project_assemble —— 组装工程目录结构
// ============================================================
class ProjectAssembleTool : public Tool {
public:
    std::string name() const override { return "project_assemble"; }
    std::string description() const override { return "组装 Keil 标准库 / Arduino IDE 工程、独立驱动和 Markdown 使用说明"; }
    ToolResult run(const json& args) override {
        ToolResult r;
        std::string platform = args.value("platform", "stm32");
        std::string mcu = args.value("mcu", "");
        json codefiles = args.value("codefiles", json::array());

        std::map<std::string, std::string> out;
        bool has_dht = false, has_servo = false;
        for (auto& f : codefiles) {
            std::string name = f["name"].get<std::string>();
            std::string content = f["content"].get<std::string>();
            if (content.find("#include <DHT.h>") != std::string::npos) has_dht = true;
            if (content.find("#include <Servo.h>") != std::string::npos) has_servo = true;
            out[name] = content;
        }
        const bool arduino = platform == "arduino" || platform == "esp32";
        const json arduino_board = platform == "arduino" ? find_arduino_board(mcu) : json();
        std::vector<std::string> lib_deps;
        if (has_dht) {
            lib_deps.push_back("adafruit/DHT sensor library");
            lib_deps.push_back("adafruit/Adafruit Unified Sensor");
        }
        if (has_servo) lib_deps.push_back("arduino-libraries/Servo");
        if (platform == "arduino") {
            const json board = arduino_board.is_null() ? arduino_uno_board() : arduino_board;
            out["platformio.ini"] = arduino_platformio_ini(board, lib_deps);
        } else if (platform == "esp32") {
            out["platformio.ini"] = "[env:esp32dev]\nplatform = espressif32\nboard = esp32dev\nframework = arduino\nmonitor_speed = 115200\n";
            if (has_dht) out["platformio.ini"] += "lib_deps =\n    adafruit/DHT sensor library\n    adafruit/Adafruit Unified Sensor\n";
        }
        if (arduino) {
            if (out.count("src/main.ino")) out["Arduino/MiniEmbedBuddy/MiniEmbedBuddy.ino"] = out.at("src/main.ino");
            for (const auto& kv : out) {
                if (kv.first.rfind("src/", 0) != 0) continue;
                const auto slash = kv.first.find_last_of('/');
                const std::string base = slash == std::string::npos ? kv.first : kv.first.substr(slash + 1);
                if (base == "main.ino") continue;
                if (base.size() > 2 && (base.find(".h") != std::string::npos || base.find(".cpp") != std::string::npos ||
                                        base.find(".hpp") != std::string::npos || base.find(".c") != std::string::npos))
                    out["Arduino/MiniEmbedBuddy/" + base] = kv.second;
            }
            std::string board = platform == "esp32" ? "ESP32 Dev Module（安装 Espressif ESP32 开发板包）"
                                                    : arduino_ide_board_label(arduino_board.is_null() ? arduino_uno_board() : arduino_board);
            std::string lib_note = "3. 本草图只使用 Arduino 核心 API，无额外第三方库。\n";
            if (has_dht && has_servo)
                lib_note = "3. 在库管理器安装 Adafruit 的 **DHT sensor library**、**Adafruit Unified Sensor** 以及 **Servo**。\n";
            else if (has_dht)
                lib_note = "3. 在库管理器安装 Adafruit 的 **DHT sensor library** 和 **Adafruit Unified Sensor**。\n";
            else if (has_servo)
                lib_note = "3. 在库管理器安装 **Servo** 库（Arduino AVR 核心通常已自带）。\n";
            out["README.md"] = "# Arduino IDE 可直接打开的工程\n\n"
                "## 打开与上传\n\n1. 解压 ZIP，双击 `Arduino/MiniEmbedBuddy/MiniEmbedBuddy.ino`。"
                "草图目录与 .ino 文件同名，可在 Arduino IDE 中直接打开。同目录下的 `.h` / `.cpp` 会一并参与编译。\n"
                "2. 工具 → 开发板选择 **" + board + "**，然后选择实际串口。\n" +
                lib_note +
                "4. 点击“验证”检查编译，再点击“上传”。串口监视器设为 115200。\n\n"
                "## 两种开发入口\n\n- Arduino IDE：`Arduino/MiniEmbedBuddy/MiniEmbedBuddy.ino`。\n"
                "- PlatformIO：`platformio.ini` 与 `src/`。两份草图初始内容相同，后续请选择一个入口编辑。\n\n"
                "## 接线与验证\n\n接线见 `wiring.md`；先核对板型、电压与引脚，再接 USB 上传。"
                "生成源码不表示已在本机 Arduino IDE 编译，更不表示已上传到板子。真实验证状态见 `BUILD_STATUS.md`。\n";
            json libraries = json::array();
            if (has_dht) { libraries.push_back("DHT sensor library"); libraries.push_back("Adafruit Unified Sensor"); }
            if (has_servo) libraries.push_back("Servo");
            out["project_manifest.json"] = json{{"framework", "arduino"}, {"mcu", mcu},
                {"board", arduino_board.is_null() ? (platform == "esp32" ? "esp32_devkit" : "arduino_uno")
                                                  : arduino_board.value("id", "arduino_uno")},
                {"ide", "Arduino IDE"}, {"ide_entry", "Arduino/MiniEmbedBuddy/MiniEmbedBuddy.ino"},
                {"libraries", libraries}}.dump(2);
        }
        if (!arduino && !out.count("README.md")) {
            // STM32 源码交付同样需要一份使用说明；task_eval 会检查 README.md 是否真实落盘
            std::ostringstream rm;
            rm << "# " << mcu << " 工程使用说明\n\n";
            rm << "## 工程文件\n\n";
            for (const auto& kv : out) rm << "- `" << kv.first << "`\n";
            rm << "\n## 编译方式\n\n";
            rm << "1. **Keil MDK**：新建工程，把 `src/` 下的 .c 源文件与本目录的启动文件加入工程，器件选 STM32F103C8；\n";
            rm << "2. **arm-none-eabi-gcc 直编**（本工具默认策略 arm-direct）："
                  "需要启动文件 `startup_stm32f103xb.s`、链接脚本 `STM32F103XB_FLASH.ld` 与 `system_stm32f1xx.c`；\n";
            rm << "3. 头文件：本工具会自动定位 STM32CubeF1 固件包（HAL 与 CMSIS），无需手工拷贝。\n\n";
            rm << "## 接线说明\n\n接线表见 `wiring.md`，接线图与电路图见 `wiring.svg` / `circuit.svg`。\n\n";
            rm << "## 验证状态\n\n见 `BUILD_STATUS.md`。**源码导出不等于编译通过，也不等于已烧录到板子。**\n";
            out["README.md"] = rm.str();
        }
        const json verification = args.value("verification", json::object());
        std::string status = "# 本次生成的验证状态\n\n";
        if (verification.is_object() && !verification.empty()) {
            status += "- 检查结果：" + std::string(verification.value("success", false) ? "通过" : "未通过或环境依赖缺失") + "\n";
            status += "- 验证等级：" + verification.value("level_label", verification.value("level", "未验证")) + "\n";
            if (verification.contains("error") && verification["error"].is_string()) status += "- 说明：" + verification["error"].get<std::string>() + "\n";
            status += "\n```json\n" + verification.dump(2) + "\n```\n";
        } else status += "尚无自动构建结果。请按 README.md 在对应 IDE 编译，不能把源码导出视为编译或烧录成功。\n";
        status += "\n本软件不会在导出操作中自动对真实板卡执行烧录。\n";
        out["BUILD_STATUS.md"] = status;
        if(out.count("wiring.svg") && out.count("circuit.svg") &&
            out["README.md"].find("![接线图](wiring.svg)")==std::string::npos)
            out["README.md"]+="\n## 电路与接线图\n\n"
                "- [接线说明](wiring.md) · [完整连接清单](hardware_connections.json)\n"
                "- [下载接线图](wiring.svg) · [下载电路图](circuit.svg)\n\n"
                "![接线图](wiring.svg)\n\n![电路图](circuit.svg)\n\n"
                "信号连接来自源码；参考供电和驱动元件需核对实际模块与负载。\n";
        std::set<std::string> dirs;
        for (const auto& [name, content] : out) {
            r.files.emplace_back(name, content);
            const size_t slash = name.rfind('/');
            if (slash != std::string::npos) dirs.insert(name.substr(0, slash));
        }
        r.data["directories"] = dirs;
        r.data["platform"] = platform;

        std::ostringstream os;
        os << "工程目录结构（" << (arduino ? "Arduino IDE / PlatformIO" : "STM32 SPL / Keil MDK") << "）：\n";
        for (auto& [n, c] : out) {
            os << "├─ " << n << "\n";
        }
        r.output = os.str();
        return r;
    }
};

// ============================================================
// 工具 5：hardware_doc_generator —— 接线文档与器件清单
// ============================================================
class HardwareDocGeneratorTool : public Tool {
public:
    std::string name() const override { return "hardware_doc_generator"; }
    std::string description() const override { return "生成 wiring.md 接线文档、硬件清单与注意事项，以及 wiring.svg 接线图和 circuit.svg 电路图"; }
    ToolResult run(const json& args) override {
        ToolResult r;
        std::string mcu = args.value("mcu", "");
        json board = find_board(mcu);
        if (board.is_null()) {
            r.ok = false;
            r.error = "未识别的板卡型号: " + mcu;
            return r;
        }
        json assigns = args.value("assigns", json::array());
        json spec = args.value("spec", json::object());
        double thresh = spec.value("params", json::object()).value("threshold", 35.0);
        json proposed=assigns;
        if (spec.contains("hardware_connections") && spec["hardware_connections"].is_array())
            for (const auto& connection:spec["hardware_connections"]) proposed.push_back(connection);
        const auto hardware=resolve_hardware_connections(proposed,args.value("codefiles",json::array()),board,spec);
        assigns=hardware["assigns"];
        r.data=hardware;

        std::ostringstream os;
        os << "# 硬件接线说明（" << board.value("name", mcu) << "）\n\n";
        os << "## 引脚接线表\n\n| 器件 | 引脚 | 板卡引脚 | 说明 |\n|------|------|---------|------|\n";
        for (auto& a : assigns) {
            std::string name = a.value("name", "?");
            std::string pin = a.value("pin", "");
            std::string desc = a.value("desc", "");
            std::string device_pin = a.value("device_pin", "-");
            os << "| " << name << " | " << device_pin << " | " << pin << " | " << desc << " |\n";
        }
        os << "\n## 硬件清单\n\n| 器件 | 数量 | 备注 |\n|------|------|------|\n";
        std::set<std::string> hardware_listed;
        for (auto& a : assigns) {
            std::string name = a.value("name", "?");
            if(!hardware_listed.insert(name).second)continue;
            if (name == "buzzer")
                os << "| 蜂鸣器（与驱动方式匹配） | 1 | 外接驱动级；S8050/1k为参考，磁性负载需续流二极管 |\n";
            else if (name == "DHT11")
                os << "| DHT11 温湿度模块 | 1 | 3 脚（VCC/DATA/GND），DATA 需 4.7k~10k 上拉 |\n";
            else if (name == "led" || name=="LED")
                os << "| LED | 1 | 串 220Ω~1k 限流电阻 |\n";
            else os << "| " << name << " | 1 | 按模块丝印连接，核对供电与逻辑电平 |\n";
        }
        os << "| 杜邦线 | 若干 | - |\n| 面包板 | 1 | 可选 |\n";

        // 组件化外设：列出组件、引脚与关键参数
        if (spec.value("mode", "") == "component") {
            os << "\n## 外设组件（模块化组合）\n\n| 组件 | 引脚 | 参数 |\n|------|------|------|\n";
            for (const auto& c : spec.value("components", json::array())) {
                if (!c.is_object()) continue;
                std::string pins;
                if (c.contains("pins") && c["pins"].is_object()) {
                    for (auto it = c["pins"].begin(); it != c["pins"].end(); ++it) {
                        if (!pins.empty()) pins += ", ";
                        pins += it.key() + "=";
                        pins += it.value().is_string() ? it.value().get<std::string>()
                                                       : it.value().dump();
                    }
                }
                std::string params;
                if (c.contains("params") && c["params"].is_object()) {
                    for (auto it = c["params"].begin(); it != c["params"].end(); ++it) {
                        if (!params.empty()) params += ", ";
                        params += it.key() + "=";
                        params += it.value().is_string() ? it.value().get<std::string>()
                                                         : it.value().dump();
                    }
                }
                os << "| " << c.value("name", c.value("id", "?")) << " | " << pins << " | "
                   << params << " |\n";
            }
        }

        // 只输出与本任务真实相关的外设提示：纯 LED 任务不该出现 DHT11 / 蜂鸣器 / 温度阈值的注意事项
        bool has_buzzer = false, has_dht = false, has_motor = false;
        for (auto& a : assigns) {
            const std::string n = a.value("name", "");
            if (n == "buzzer") has_buzzer = true;
            else if (n == "DHT11") has_dht = true;
            else if (n == "motor" || n == "fan" || n == "relay") has_motor = true;
        }
        if (spec.value("mode", "") == "component") {
            for (const auto& c : spec.value("components", json::array())) {
                if (!c.is_object()) continue;
                const std::string id = c.value("id", c.value("name", ""));
                if (id == "buzzer") has_buzzer = true;
                else if (id == "dht11" || id == "DHT11") has_dht = true;
                else if (id == "motor" || id == "fan" || id == "relay") has_motor = true;
            }
        }

        os << "\n## 注意事项\n\n";
        os << "- 图纸根据最终源码GPIO初始化和已分配连接生成；未知器件内部电路用模块符号表示。\n";
        for (const auto& warning:hardware["warnings"])
            if(warning.is_string())os << "- 待核对：" << warning.get<std::string>() << "\n";
        if (spec.value("motor_driver","")=="TB6612FNG")
            os << "- TB6612FNG VCC接3.3V，VM按电机和模块额定值供电，并与STM32共地。"
                  "上电保持STBY低，核对接线后显式使能；两个PWM通道共享TIM3。\n";
        for (auto& n : board.value("notes", json::array()))
            os << "- " << n.get<std::string>() << "\n";
        if (has_buzzer || has_motor)
            os << "- 蜂鸣器使用外部驱动级；图中的S8050与1k基极电阻为参考，需按负载额定电压/电流选型。磁性负载的续流二极管阴极接正电源。电机经专用驱动模块连接。\n";
        if (has_dht)
            os << "- DHT11 上电后需稳定 1s 再读取，读取间隔建议 ≥1s。\n";
        if (has_dht && has_buzzer && thresh > 0)
            os << "- 温度阈值 " << thresh << " ℃，超过则蜂鸣器报警。\n";

        std::string doc = os.str();
        r.files.emplace_back("hardware_connections.json",hardware.dump(2));
        auto diagrams = generate_diagrams(assigns, board, spec);
        if (!diagrams.first.empty() && !diagrams.second.empty()) {
            os << "\n同时生成了接线图 `wiring.svg` 与电路图 `circuit.svg`（由已分配引脚绘制，不重新解析需求）。\n";
            doc = os.str();
            r.files.emplace_back("wiring.md", doc);
            r.files.emplace_back("wiring.svg", diagrams.first);
            r.files.emplace_back("circuit.svg", diagrams.second);
            r.output = "已生成 wiring.md 接线文档，以及 wiring.svg 接线图与 circuit.svg 电路图";
        } else {
            os << "\n未分配引脚，已跳过接线图与电路图。\n";
            doc = os.str();
            r.files.emplace_back("wiring.md", doc);
            r.output = "已生成 wiring.md 接线文档（无引脚分配，已跳过接线图与电路图）";
        }
        return r;
    }
};

// ============================================================
// 工具 6：file_reader —— 读取上传文件
// ============================================================
class FileReaderTool : public Tool {
public:
    std::string name() const override { return "file_reader"; }
    std::string description() const override { return "读取用户上传的已有代码/ioc 配置文件"; }
    ToolResult run(const json& args) override {
        ToolResult r;
        json paths = args.value("paths", json::array());
        std::ostringstream os;
        int read = 0;
        for (auto& p : paths) {
            std::string path = p.get<std::string>();
            std::ifstream f(path, std::ios::binary);
            if (!f) { os << "（未找到 " << path << "）\n"; continue; }
            std::ostringstream ss; ss << f.rdbuf();
            std::string content = ss.str();
            r.files.emplace_back(path, content);
            os << "已读取 " << path << "（" << content.size() << " 字节）\n";
            read++;
        }
        if (read == 0) os << "未检测到上传文件，本次任务基于内置板卡库与需求解析结果继续。\n";
        r.output = os.str();
        return r;
    }
};

// ============================================================
// 工具 7：file_writer —— 沙箱写入工程文件 + ZIP 打包
// ============================================================
class FileWriterTool : public Tool {
public:
    std::string name() const override { return "file_writer"; }
    std::string description() const override { return "沙箱内写入工程文件并打包 ZIP"; }
    ToolResult run(const json& args) override {
        ToolResult r;
        std::string task_id = args.value("task_id", "demo");
        json files = args.value("files", json::array());

        // 只预先创建任务目录；project 目录由暂存目录原子替换而来，避免出现半成品
        std::error_code ec;
        fs::create_directories(fs::path("output") / task_id, ec);
        if (ec) {
            r.ok = false;
            r.error = "无法创建任务目录: " + ec.message();
            return r;
        }

        // ---------- 第一轮：先全部校验，不落盘（任何一条不合法就整体放弃）----------
        std::vector<std::pair<std::string, std::string>> accepted;
        std::set<std::string> seen;
        for (auto& f : files) {
            if (!f.is_object() || !f.contains("name") || !f["name"].is_string() ||
                !f.contains("content") || !f["content"].is_string()) {
                r.ok = false;
                r.error = "文件条目结构非法（需要 name/content 字符串）";
                return r;
            }
            std::string path = f["name"].get<std::string>();
            std::string content = f["content"].get<std::string>();
            if (content.empty()) {
                r.ok = false;
                r.error = "文件内容为空: " + path;
                return r;
            }
            if (std::regex_search(content,std::regex("\\{\\{\\s*[A-Za-z_][A-Za-z0-9_]*\\s*\\}\\}"))) {
                r.ok = false;
                r.error = "文件仍包含未替换模板变量: " + path;
                return r;
            }
            // 目录沙箱：只接受相对路径，拒绝绝对路径、盘符和 .. 穿越
            fs::path relative(path);
            if (path.empty() || relative.is_absolute() || relative.has_root_name() ||
                relative.has_root_directory() || relative.lexically_normal().generic_string() != path ||
                path.find('\\') != std::string::npos) {
                r.ok = false;
                r.error = "非法文件路径: " + path;
                return r;
            }
            if (!seen.insert(path).second) {
                r.ok = false;
                r.error = "重复的文件路径: " + path;
                return r;
            }
            accepted.emplace_back(path, content);
        }
        if (accepted.empty()) {
            r.ok = false;
            r.error = "没有可写入的文件";
            return r;
        }

        // ---------- 第二轮：写入暂存目录（此时真实工程目录还没动）----------
        const fs::path task_dir = fs::path("output") / task_id;
        const fs::path base_p = task_dir / "project";
        const fs::path staging = task_dir / ".project.staging";
        const fs::path backup = task_dir / ".project.old";
        fs::remove_all(staging, ec);
        fs::create_directories(staging, ec);
        if (ec) {
            r.ok = false;
            r.error = "无法创建暂存目录: " + ec.message();
            return r;
        }
        for (const auto& kv : accepted) {
            const fs::path full = staging / kv.first;
            fs::create_directories(full.parent_path(), ec);
            if (ec) {
                fs::remove_all(staging, ec);
                r.ok = false;
                r.error = "无法创建文件目录 " + kv.first + ": " + ec.message();
                return r;
            }
            std::ofstream ofs(full, std::ios::binary);
            if (!ofs || !(ofs << kv.second).good()) {
                ofs.close();
                fs::remove_all(staging, ec);
                r.ok = false;
                r.error = "写入暂存文件失败（已回滚，工程目录未被改动）: " + kv.first;
                return r;
            }
        }

        // ---------- 第三轮：原子替换（失败则回滚到原工程目录）----------
        std::error_code e2;
        fs::remove_all(backup, e2);
        const bool had_old = fs::is_directory(base_p, e2);
        if (had_old) {
            fs::rename(base_p, backup, e2);
            if (e2) {
                fs::remove_all(staging, e2);
                r.ok = false;
                r.error = "替换工程目录失败（原目录被占用？）: " + e2.message();
                return r;
            }
        }
        fs::rename(staging, base_p, e2);
        if (e2) {
            if (had_old) { std::error_code e3; fs::rename(backup, base_p, e3); }
            std::error_code e4;
            fs::remove_all(staging, e4);
            r.ok = false;
            r.error = "提交工程目录失败（已回滚）: " + e2.message();
            return r;
        }
        fs::remove_all(backup, e2);

        std::vector<std::pair<std::string, std::string>> for_zip;
        std::ostringstream os;
        os << "文件已原子写入沙箱 output/" << task_id << "/project/\n";
        for (const auto& kv : accepted) {
            for_zip.push_back(kv);
            os << "  - " << kv.first << " (" << kv.second.size() << " 字节)\n";
        }
        // 打包 ZIP
        std::string zip = make_zip(for_zip);
        std::string zip_path = "output/" + task_id + "/project.zip";
        std::ofstream zf(zip_path, std::ios::binary);
        if (!zf) {
            r.ok = false;
            r.error = "无法创建 ZIP 文件: " + zip_path;
            return r;
        }
        zf << zip;
        if (!zf.good()) {
            r.ok = false;
            r.error = "写入 ZIP 文件失败: " + zip_path;
            return r;
        }
        zf.close();
        os << "已打包 ZIP: " << zip_path << "（" << zip.size() << " 字节，含 " << for_zip.size() << " 个文件）\n";

        r.output = os.str();
        r.data["zip_path"] = zip_path;
        r.data["zip_size"] = (long long)zip.size();
        return r;
    }
};

// ============================================================
// 工具 8：report_exporter —— 生成回放 HTML 报告
// ============================================================
class ReportExporterTool : public Tool {
public:
    std::string name() const override { return "report_exporter"; }
    std::string description() const override { return "生成 Agent 执行回放 HTML 报告"; }
    ToolResult run(const json& args) override {
        ToolResult r;
        std::string task_id = args.value("task_id", "demo");
        std::string input = args.value("input", "");
        json events = args.value("events", json::array());
        json steps = args.value("steps", json::array());

        std::string html = R"(<!DOCTYPE html>
<html lang="zh-CN"><head><meta charset="utf-8"><title>MiniEmbedBuddy 回放报告</title>
<style>
body{font-family:-apple-system,"PingFang SC","Microsoft YaHei",sans-serif;background:#f5f6f8;color:#1f2329;margin:0;padding:24px}
.wrap{max-width:820px;margin:0 auto}
h1{font-size:20px;margin:0 0 4px}.sub{color:#6b7280;font-size:13px;margin-bottom:18px}
.card{background:#fff;border:1px solid #e3e5e9;border-radius:12px;padding:16px;margin-bottom:14px}
.bar{display:flex;gap:8px;align-items:center;margin-bottom:12px}
button{background:#185fa5;color:#fff;border:none;border-radius:8px;padding:8px 16px;font-size:13px;cursor:pointer}
button:disabled{opacity:.4;cursor:not-allowed}
.ev{display:flex;gap:10px;padding:8px 0;border-bottom:1px solid #f0f0f2;font-size:13px}
.ev .t{color:#9ca3af;font-family:monospace;font-size:12px;width:64px;flex-shrink:0}
.tag{display:inline-block;padding:1px 8px;border-radius:999px;font-size:11px;margin-right:8px;flex-shrink:0}
.plan{background:#e6f1fb;color:#185fa5}.start{background:#faeeda;color:#ba7517}
.done{background:#e1f5ee;color:#1d9e75}.fail{background:#faece7;color:#d85a30}.art{background:#f1efe8;color:#5f5e5a}
pre{background:#fafbfc;border:1px solid #e3e5e9;border-radius:8px;padding:10px;font-size:12px;overflow-x:auto;white-space:pre-wrap}
</style></head><body><div class="wrap">
<h1>MiniEmbedBuddy · 执行回放报告</h1>
<div class="sub">任务：{{INPUT}}</div>
<div class="card"><div class="bar">
<button id="play">播放</button><button id="reset">重置</button>
<span id="prog" style="font-size:13px;color:#6b7280"></span>
</div><div id="timeline"></div></div>
</div>
<script>
const EVENTS = {{EVENTS}};
let idx = 0, timer = null;
const T = (e) => { const d=new Date(e.ts); const m=String(d.getMinutes()).padStart(2,'0'); const s=String(d.getSeconds()).padStart(2,'0'); return m+':'+s+'.'+String(e.ts%1000).padStart(3,'0'); };
function showOne(e){
  const E = (s) => String(s ?? '').replace(/&/g,'&amp;').replace(/</g,'&lt;').replace(/>/g,'&gt;').replace(/\"/g,'&quot;').replace(/'/g,'&#39;');
  const el=document.createElement('div'); el.className='ev';
  const cls = e.type==='plan'?'plan':e.type==='step_start'||e.type==='tool_call'?'start':e.type==='step_done'?'done':e.type==='step_fail'?'fail':'art';
  let msg = '<span class="tag '+E(cls)+'">'+E(e.type)+'</span><b>'+E(e.message)+'</b>';
  if(e.payload && e.payload.summary) msg += '<span style="color:#6b7280"> — '+E(e.payload.summary)+'</span>';
  el.innerHTML = '<span class="t">'+T(e)+'</span><div>'+msg+'</div>';
  document.getElementById('timeline').appendChild(el);
  document.getElementById('prog').textContent = (idx)+' / '+EVENTS.length;
}
document.getElementById('play').onclick=()=>{ timer=setInterval(()=>{ if(idx>=EVENTS.length){clearInterval(timer);return;} showOne(EVENTS[idx++]); },600); };
document.getElementById('reset').onclick=()=>{ clearInterval(timer); idx=0; document.getElementById('timeline').innerHTML=''; document.getElementById('prog').textContent='0 / '+EVENTS.length; };
</script></body></html>)";

        html = replace_all(html, "{{INPUT}}", html_escape(input));
        std::string event_json = events.dump();
        // Prevent user supplied text from terminating the inline script.
        event_json = replace_all(std::move(event_json), "<", "\\u003c");
        event_json = replace_all(std::move(event_json), ">", "\\u003e");
        event_json = replace_all(std::move(event_json), "&", "\\u0026");
        html = replace_all(html, "{{EVENTS}}", event_json);

        r.files.emplace_back("report.html", html);
        r.output = "已生成回放报告 report.html（含 " + std::to_string(events.size()) + " 条事件）";
        return r;
    }
};

// ============================================================
// 工具 9：compile_invoker —— 真实交叉编译 + AI 自动修复闭环
// ============================================================
class CompileInvokerTool : public Tool {
public:
    std::string name() const override { return "compile_invoker"; }
    std::string description() const override {
        return "真实交叉编译工程（STM32F103：启动文件+链接脚本+HAL 驱动），产出 ELF/HEX/BIN/MAP，"
               "失败时提取诊断并由大模型生成补丁自动修复后重新编译";
    }

    ToolResult run(const json& args) override {
        ToolResult r;
        const std::string platform = args.value("platform", "stm32");
        const std::string mcu = args.value("mcu", "STM32F103C8T6");
        const std::string task_id = args.value("task_id", "demo");

        // 线上/公网演示模式不做真实编译（镜像轻、启动快）；只交付源码并如实标注未验证
        if (online_compile_disabled()) {
            r.data["success"] = false;
            r.data["verified"] = false;
            r.data["level"] = "none";
            r.data["level_label"] = "未验证（线上演示版不执行编译）";
            r.data["error"] = "线上演示版只生成源码，不执行真实交叉编译";
            r.data["attempts"] = 0;
            r.output = "线上演示模式：已跳过真实编译，只交付源码与说明。\n"
                       "要得到 ELF/HEX/BIN 与真实 Flash/RAM 占用，请在本地运行本程序。\n";
            return r;
        }

        json codefiles = args.contains("codefiles") && args["codefiles"].is_array()
                             ? args["codefiles"] : json::array();
        if (codefiles.empty()) {
            r.ok = false;
            r.error = "无代码文件可编译";
            return r;
        }

        SourceFiles sources;
        for (const auto& f : codefiles) {
            if (!f.is_object() || !f.contains("name") || !f["name"].is_string()) continue;
            if (!f.contains("content") || !f["content"].is_string()) continue;
            sources[f["name"].get<std::string>()] = f["content"].get<std::string>();
        }
        if (sources.empty()) {
            r.ok = false;
            r.error = "代码文件内容为空，无法编译";
            return r;
        }

        BuildOptions opt;
        opt.task_id = task_id;
        opt.platform = platform;
        opt.mcu = mcu;
        opt.max_fix_rounds = 3;
        // 导入工程走受控 arm-direct 构建（工程自带的启动文件/链接脚本会被优先使用）
        if (args.contains("strategy") && args["strategy"].is_string())
            opt.strategy_override = args["strategy"].get<std::string>();
        if (args.contains("repair_memory"))
            opt.repair_context = args["repair_memory"].dump();
        if (const char* e = std::getenv("MINIBUDDY_ARM_TOOLCHAIN"))
            if (*e) opt.toolchain_dir = e;
        if (const char* e = std::getenv("MINIBUDDY_CUBE_FW_F1"))
            if (*e) opt.cubefw_dir = e;
        if (const char* e = std::getenv("MINIBUDDY_BUILD_ALLOW_DEGRADED"))
            if (e[0] == '1') opt.require_real_build = false;

        BuildEngine engine;
        BuildResult br = engine.run(sources, opt);

        r.ok = br.ok;
        if (!br.ok) r.error = br.error.empty() ? "构建失败" : br.error;
        r.output = render_output(br);
        for (const auto& kv : br.files) r.files.emplace_back(kv.first, kv.second);
        r.data = br.to_json();
        if (args.contains("repair_memory")) {
            r.data["repair_memory"] = args["repair_memory"];
            r.output += "\n【相关性召回】编译修复上下文已写入 recall_repair.json";
            if (!LlmClient::enabled())
                r.output += "；当前无可用大模型 Key，自动修复保持跳过，但排错经验已记录。";
        }

        // 工程脚手架（启动文件 / 链接脚本 / HAL 配置 / 构建说明），随成品一起交付
        json scaffold = json::array();
        for (const auto& kv : br.scaffold)
            scaffold.push_back({{"name", kv.first}, {"content", kv.second}});
        r.data["scaffold"] = scaffold;

        // 构建事件（由 Agent 内核写入事件流，供前端实时回放）
        json events = json::array();
        events.push_back({{"type", "build_start"},
                          {"message", "开始构建：" + mcu + "（策略 " + br.strategy + "）"}});
        for (const auto& a : br.attempt_log) {
            std::string msg = "第 " + std::to_string(a.index) + " 次构建" + (a.ok ? "通过" : "失败");
            if (a.errors > 0) msg += "，错误 " + std::to_string(a.errors) + " 个";
            if (!a.note.empty()) msg += "：" + utf8_prefix(a.note, 160);
            events.push_back({{"type", a.ok ? "build_ok" : "build_error"}, {"message", msg}});
        }
        if (br.fix_rounds > 0)
            events.push_back({{"type", "build_fix"},
                              {"message", "AI 自动修复 " + std::to_string(br.fix_rounds) + " 轮"}});
        events.push_back({{"type", br.ok ? "build_done" : "build_fail"},
                          {"message", br.ok ? (std::string("构建通过：") + verify_level_label(br.level))
                                            : ("构建失败：" + utf8_prefix(br.error, 200))}});
        r.data["events"] = events;
        return r;
    }

private:
    static std::string render_output(const BuildResult& br) {
        std::ostringstream os;
        os << "构建验证：" << verify_level_label(br.level) << "\n";
        os << "策略: " << br.strategy << "    编译器: " << br.compiler << "\n";
        os << "目标: " << br.target << "\n";
        os << "结果: " << (br.ok ? "通过" : "未通过") << "\n";
        os << "尝试: " << br.attempts << " 次";
        if (br.fix_rounds > 0) os << "（AI 修复 " << br.fix_rounds << " 轮）";
        os << "    错误: " << br.errors << "    警告: " << br.warnings << "\n";
        if (!br.artifacts.empty()) {
            os << "产物:";
            for (const auto& a : br.artifacts)
                os << " " << a.value("name", "") << "(" << a.value("size", 0LL) << "B)";
            os << "\n";
        }
        if (br.flash.contains("used")) {
            os << "Flash: " << br.flash.value("used", 0LL) << "/" << br.flash.value("limit", 0LL)
               << " B    RAM: " << br.ram.value("used", 0LL) << "/" << br.ram.value("limit", 0LL) << " B\n";
        }
        os << "未执行验证: 烧录 / 真机运行（本工具不操作硬件，不声称已烧录）\n";
        if (br.rolled_back) os << "AI 修复未通过验证，已回滚到编译前代码快照\n";
        if (!br.ok) {
            os << "失败原因: " << utf8_prefix(br.error, 300) << "\n";
            int n = 0;
            for (const auto& d : br.diagnostics) {
                if (n++ >= 5) break;
                os << "  [" << d.severity << "] ";
                if (!d.file.empty()) os << d.file << ":" << d.line << " ";
                os << utf8_prefix(d.message, 200) << "\n";
            }
        }
        return os.str();
    }
};

// ============================================================
// 工具 10：build_error_analyze —— 构建错误分析（只读）
// ============================================================
class BuildErrorAnalyzeTool : public Tool {
public:
    std::string name() const override { return "build_error_analyze"; }
    std::string description() const override {
        return "解析构建日志，提取编译错误的文件/行号/类型与代码上下文，并给出大模型根因分析（只读）";
    }
    ToolResult run(const json& args) override {
        ToolResult r;
        std::string task_id = args.value("task_id", "");
        std::string log = args.value("log", "");
        bool use_llm = args.value("use_llm", true);
        if (log.empty() && !task_id.empty()) {
            std::ifstream f("output/" + task_id + "/build/build_log.txt", std::ios::binary);
            if (f) {
                std::ostringstream ss;
                ss << f.rdbuf();
                log = ss.str();
            }
        }
        if (log.empty()) {
            // 只读分析工具：没有构建日志不算失败（例如被规划在编译之前）
            r.ok = true;
            r.output = "暂无构建日志可供分析（尚未执行真实编译）";
            r.data = {{"diagnostics", json::array()}, {"errors", 0}, {"warnings", 0}, {"total", 0}};
            return r;
        }
        std::string src_dir = task_id.empty() ? "" : ("output/" + task_id + "/build");
        auto diags = parse_diagnostics(log, src_dir);
        int errors = 0, warnings = 0;
        json arr = json::array();
        for (const auto& d : diags) {
            if (d.severity == "warning") warnings++;
            else if (d.severity != "note") errors++;
            arr.push_back(d.to_json());
        }

        json analysis;
        if (use_llm && LlmClient::enabled()) {
            json files = json::object();
            if (args.contains("codefiles") && args["codefiles"].is_array()) {
                for (const auto& f : args["codefiles"]) {
                    if (f.is_object() && f.contains("name") && f["name"].is_string() &&
                        f.contains("content") && f["content"].is_string())
                        files[f["name"].get<std::string>()] = f["content"].get<std::string>();
                }
            }
            auto resp = LlmClient::repair_build(files, arr, "仅分析根因，可返回空补丁");
            if (resp && resp->contains("analysis") && (*resp)["analysis"].is_string())
                analysis = (*resp)["analysis"];
        }

        r.data = {{"diagnostics", arr}, {"errors", errors}, {"warnings", warnings},
                  {"total", (int)diags.size()}, {"analysis", analysis}};
        std::ostringstream os;
        os << "构建诊断：错误 " << errors << " 个，警告 " << warnings << " 个\n";
        int shown = 0;
        for (const auto& d : diags) {
            if (shown++ >= 10) { os << "  ...（其余 " << (int)diags.size() - 10 << " 条见日志）\n"; break; }
            os << "  [" << d.severity << "] ";
            if (!d.file.empty()) os << d.file << ":" << d.line << " ";
            os << utf8_prefix(d.message, 200) << "\n";
        }
        if (analysis.is_string())
            os << "\nAI 根因分析：" << analysis.get<std::string>() << "\n";
        r.output = os.str();
        return r;
    }
};

// ============================================================
// 工具 10：debug_diagnose —— 硬件故障诊断助手
// ============================================================
class DebugDiagnoseTool : public Tool {
public:
    std::string name() const override { return "debug_diagnose"; }
    std::string description() const override { return "按故障现象诊断硬件问题，给出排查步骤与修复建议"; }
    ToolResult run(const json& args) override {
        ToolResult r;
        std::string symptom = args.value("symptom", "");
        if (symptom.empty()) { r.ok = false; r.error = "请提供故障现象描述"; return r; }

        // 1. 知识库匹配
        json candidates = json::array();
        std::vector<std::string> matched;
        std::string low = to_lower(symptom);
        for (const auto& kb : fault_db()) {
            bool hit = false;
            for (auto& kw : kb["keywords"]) {
                if (low.find(kw.get<std::string>()) != std::string::npos) { hit = true; break; }
            }
            if (hit) {
                matched.push_back(kb["name"].get<std::string>());
                for (auto& c : kb.value("causes", json::array())) candidates.push_back(c);
            }
        }

        // 2. LLM 增强（可选）
        json result;
        if (LlmClient::enabled()) {
            auto llm = LlmClient::diagnose(symptom, candidates);
            if (llm) result = *llm;
        }
        if (!result.contains("likely_causes")) {
            result["likely_causes"] = candidates.empty() ? json::array() : candidates;
        }

        // 3. 若知识库未命中，给通用兜底
        if (matched.empty()) {
            result["matched_fault"] = "未匹配到已知故障库，以下为通用排查思路";
        } else {
            std::string names;
            for (size_t i = 0; i < matched.size(); ++i) { if (i) names += "、"; names += matched[i]; }
            result["matched_fault"] = names;
        }

        r.data = result;
        std::ostringstream os;
        os << "故障现象: " << symptom << "\n\n";
        os << "匹配故障类型: " << result.value("matched_fault", "通用") << "\n\n";
        os << "【最可能原因】\n";
        auto causes = result.value("likely_causes", json::array());
        for (size_t i = 0; i < causes.size(); ++i) {
            auto& c = causes[i];
            os << (i + 1) << ". " << c.value("reason", "?");
            if (!c.value("explanation", "").empty()) os << " —— " << c["explanation"].get<std::string>();
            os << "\n";
        }
        if (causes.empty()) os << "（无法确定，建议按下方通用步骤排查）\n";
        os << "\n【排查步骤（先易后难）】\n";
        auto steps = result.value("steps", json::array());
        for (size_t i = 0; i < steps.size(); ++i) {
            auto& s = steps[i];
            os << (i + 1) << ". " << s.value("step", "?");
            if (!s.value("method", "").empty()) os << " → " << s["method"].get<std::string>();
            os << "\n";
        }
        os << "\n【修复建议】\n";
        auto sugg = result.value("suggestions", json::array());
        for (size_t i = 0; i < sugg.size(); ++i) os << "- " << sugg[i].get<std::string>() << "\n";
        if (sugg.empty()) os << "- 建议按排查步骤逐项验证，缩小故障范围\n";
        r.output = os.str();
        return r;
    }
private:
    static const json& fault_db() {
        static const json db = json::parse(R"JSON([
  {
    "name": "串口乱码/无输出",
    "keywords": ["乱码", "串口", "uart", "usart", "波特率", "无输出", "打印", "printf"],
    "causes": [
      {"reason": "波特率不匹配", "explanation": "单片机实际波特率与上位机设置不一致，最常见原因"},
      {"reason": "晶振/时钟配置错误", "explanation": "系统时钟未按预期配置，导致外设时钟分频计算错误"},
      {"reason": "引脚复用未配置", "explanation": "TX/RX 未重映射到 USART，或复用时钟未使能"}
    ],
    "steps": [
      {"step": "核对波特率", "method": "确认代码 USART 初始化波特率与串口助手一致，常见 9600/115200"},
      {"step": "检查时钟树", "method": "确认 SystemClock_Config 使能了正确的外部晶振，HSE 频率与板载晶振一致"},
      {"step": "检查引脚复用", "method": "确认 TX/RX 引脚与 USART 复用映射一致，且对应 GPIO 时钟已使能"},
      {"step": "用示波器看波形", "method": "测 TX 引脚有无信号、位宽是否与波特率对应"}
    ],
    "suggestions": ["优先怀疑波特率，其次时钟树", "打印一个已知字符验证发送路径", "检查 GND 是否共地"]
  },
  {
    "name": "I2C 无应答",
    "keywords": ["i2c", "iic", "无应答", "nack", "sda", "scl", "应答"],
    "causes": [
      {"reason": "上拉电阻缺失或阻值不当", "explanation": "I2C 是开漏总线，必须外接 4.7k~10k 上拉电阻"},
      {"reason": "从机地址错误", "explanation": "7 位地址左移或读写位处理错误导致地址不匹配"},
      {"reason": "总线时序/速度过高", "explanation": "SCL 频率超过从机支持范围"}
    ],
    "steps": [
      {"step": "检查上拉电阻", "method": "用万用表确认 SDA/SCL 到 VCC 之间有 4.7k~10k 电阻"},
      {"step": "核对从机地址", "method": "用 I2C 扫描例程扫描总线，确认从机实际地址"},
      {"step": "降低 SCL 频率", "method": "先降到 100kHz 测试，确认是否时序问题"},
      {"step": "逐器件排查", "method": "总线上只挂一个从机，排除地址冲突"}
    ],
    "suggestions": ["I2C 无应答 90% 是上拉电阻或地址问题", "用逻辑分析仪抓 SDA/SCL 波形最直观"]
  },
  {
    "name": "HardFault 死机",
    "keywords": ["hardfault", "hard fault", "死机", "崩溃", "硬件错误", "跑飞"],
    "causes": [
      {"reason": "空指针/野指针访问", "explanation": "解引用了 NULL 或已释放的指针"},
      {"reason": "栈溢出", "explanation": "局部变量过大或递归过深，压垮了栈空间"},
      {"reason": "访问非法地址/未对齐", "explanation": "访问了未映射的外设地址或非对齐的内存"}
    ],
    "steps": [
      {"step": "定位触发点", "method": "在 HardFault_Handler 中读取堆栈，反推出出错的 PC 与 LR 寄存器"},
      {"step": "检查指针", "method": "检查所有指针是否初始化、是否越界写数组"},
      {"step": "加大栈空间", "method": "临时增大启动文件里的 Stack_Size，排除栈溢出"},
      {"step": "二分法隔离", "method": "注释掉部分代码，逐步缩小出错范围"}
    ],
    "suggestions": ["开启编译器的 -Wall -Wextra 告警并清零", "重点检查 memcpy/memset 的长度参数"]
  },
  {
    "name": "定时器中断不触发",
    "keywords": ["定时器", "中断", "timer", "不触发", "不进中断", "tim"],
    "causes": [
      {"reason": "中断未使能", "explanation": "NVIC 未使能定时器中断，或全局中断被屏蔽"},
      {"reason": "定时器未启动", "explanation": "漏调 HAL_TIM_Base_Start_IT 使能更新中断"},
      {"reason": "中断处理函数名错误", "explanation": "IRQ 处理函数名与启动文件中的向量表名称不一致"}
    ],
    "steps": [
      {"step": "确认中断使能", "method": "检查 HAL_NVIC_EnableIRQ 是否调用、优先级是否配置"},
      {"step": "确认定时器启动", "method": "检查是否调用了 HAL_TIM_Base_Start_IT 或 Start_IT"},
      {"step": "核对中断函数名", "method": "对照启动文件，确认 TIMx_IRQHandler 名称完全一致"},
      {"step": "打断点验证", "method": "在中断函数入口打断点，看是否进入"}
    ],
    "suggestions": ["PSC/ARR 计算错误会导致周期异常，先验证周期", "确认没有别处调用了 HAL_TIM_Base_Stop_IT"]
  },
  {
    "name": "ADC 读数漂移/不准",
    "keywords": ["adc", "漂移", "不准", "读数", "采样", "模拟"],
    "causes": [
      {"reason": "参考电压不稳定", "explanation": "VREF 未接滤波电容或电源纹波大"},
      {"reason": "采样时间过短", "explanation": "采样保持时间不足，输入阻抗高时误差大"},
      {"reason": "未做平均滤波", "explanation": "单次采样受噪声影响大"}
    ],
    "steps": [
      {"step": "检查参考电压", "method": "VREF+ 引脚加 100nF+1uF 去耦，确认与电源稳定"},
      {"step": "加长采样时间", "method": "增大 ADC 采样周期，或降低分频"},
      {"step": "加数字滤波", "method": "多次采样取平均或中值滤波"},
      {"step": "检查输入阻抗", "method": "高阻信号源需加运放缓冲或加长采样时间"}
    ],
    "suggestions": ["软件滤波是最快见效的手段", "检查是否受 GPIO 数字信号串扰"]
  },
  {
    "name": "GPIO 输出不工作",
    "keywords": ["gpio", "点不亮", "led不亮", "不亮", "无输出", "电平", "拉不"],
    "causes": [
      {"reason": "GPIO 时钟未使能", "explanation": "忘记使能对应端口的 RCC 时钟"},
      {"reason": "引脚配置错误", "explanation": "推挽/开漏、上拉/下拉、复用模式配置不当"},
      {"reason": "驱动能力不足", "explanation": "直接驱动 LED/蜂鸣器等负载电流不足"}
    ],
    "steps": [
      {"step": "使能时钟", "method": "确认 __HAL_RCC_GPIOx_CLK_ENABLE 已调用"},
      {"step": "核对引脚号", "method": "确认宏展开后的引脚与原理图一致"},
      {"step": "万用表测电平", "method": "测 GPIO 输出高/低电平是否变化，区分软硬件问题"},
      {"step": "检查负载", "method": "大电流负载需三极管/MOSFET 驱动，GPIO 只能灌/拉小电流"}
    ],
    "suggestions": ["先测引脚电压，确认是软件还是硬件问题", "确认板载 LED 是高电平还是低电平点亮"]
  },
  {
    "name": "程序下载/烧录失败",
    "keywords": ["下载", "烧录", "烧写", "stlink", "swd", "jtag", "无法下载", "连接不上", "下载失败"],
    "causes": [
      {"reason": "SWD 引脚被占用", "explanation": "PA13/PA14 被配置为普通 GPIO 或被禁用"},
      {"reason": "接线/供电问题", "explanation": "SWDIO/SWCLK/GND/VCC 接线错误或未供电"},
      {"reason": "芯片被锁/读保护", "explanation": "开启了 RDP 读保护，需解除"}
    ],
    "steps": [
      {"step": "检查接线", "method": "确认 SWDIO/SWCLK/GND 三线连接正确且共地"},
      {"step": "检查供电", "method": "确认目标板 3.3V 供电正常"},
      {"step": "复位后重连", "method": "按住复位再点连接，避开 SWD 被禁用窗口"},
      {"step": "解除读保护", "method": "若被锁，用 ST-Link Utility 解除 RDP"}
    ],
    "suggestions": ["若程序里禁用了 SWD，需用复位方式进入 BootLoader", "检查是否误开读保护"]
  },
  {
    "name": "DHT11 读取失败",
    "keywords": ["dht11", "dht", "温湿度", "读不到", "255", "失败", "nan", "湿度"],
    "causes": [
      {"reason": "时序不符合要求", "explanation": "单总线时序敏感，起始信号或读时序偏差导致失败"},
      {"reason": "上拉电阻缺失", "explanation": "DATA 线需 4.7k~10k 上拉到 VCC"},
      {"reason": "读取间隔过短", "explanation": "DHT11 需间隔 ≥1s，过频读取会失败"}
    ],
    "steps": [
      {"step": "检查上拉电阻", "method": "确认 DATA 线有 4.7k~10k 上拉"},
      {"step": "检查读取间隔", "method": "两次读取间隔至少 1 秒"},
      {"step": "校验时序", "method": "用逻辑分析仪看起始信号（拉低≥18ms）与响应时序"},
      {"step": "做校验和判断", "method": "校验 buf[0..3] 之和是否等于 buf[4]"}
    ],
    "suggestions": ["数据全 255 通常是上拉缺失或线序接反", "确保供电 3.3~5V 稳定"]
  }
])JSON");
        return db;
    }
};

// ============================================================
// 工具 11：bom_generator —— BOM 物料清单
// ============================================================
class BomGeneratorTool : public Tool {
public:
    std::string name() const override { return "bom_generator"; }
    std::string description() const override { return "生成带参考价的物料清单 BOM 表"; }
    ToolResult run(const json& args) override {
        ToolResult r;
        std::string platform = args.value("platform", "stm32");
        std::string mcu = args.value("mcu", args.value("spec", json::object()).value("mcu", ""));
        json assigns = args.value("assigns", json::array());

        json items = json::array();
        auto add = [&](const std::string& name, const std::string& param,
                       const std::string& pkg, int qty, const std::string& price,
                       const std::string& note, const std::string& url = "") {
            items.push_back({{"name", name}, {"param", param}, {"pkg", pkg},
                             {"qty", qty}, {"price", price}, {"note", note}, {"url", url}});
        };

        // 板卡本体
        if (platform == "arduino") {
            const json board = find_arduino_board(mcu.empty() ? "ATmega328P" : mcu);
            const json resolved = board.is_null() ? arduino_uno_board() : board;
            add(resolved.value("name", "Arduino Uno") + " 开发板", resolved.value("mcu", "ATmega328P"),
                "DIP/模块", 1, resolved.value("id", "") == "arduino_mega2560" ? "45.00" : "20.00", "主控板",
                "https://www.microchip.com/en-us/product/ATmega328P");
        }
        else if (platform == "esp32")
            add("ESP32 DevKit 开发板", "ESP32-WROOM-32", "模块", 1, "25.00", "主控板",
                "https://www.espressif.com/zh-hans/products/devkits");
        else
            add("STM32F103C8T6 核心板", "Blue Pill", "模块", 1, "15.00", "主控板",
                "https://www.st.com/zh/microcontrollers-microprocessors/stm32f103c8.html");

        bool tb6612 = false;
        for (const auto& a : assigns)
            if (std::regex_search(a.value("name",""),std::regex("tb6612",std::regex::icase))) tb6612 = true;
        const auto requested = args.value("spec",json::object()).value("required_devices",json::array());
        for (const auto& d : requested) if (d=="tb6612") tb6612 = true;
        if (tb6612)
            add("TB6612FNG双路电机驱动模块","VCC=3.3V，VM按负载选型","模块",1,"待选型",
                "电机独立供电并与主控共地，A/B通道按实际负载连接",
                "https://toshiba.semicon-storage.com/info/TB6612FNG_datasheet_en_20141001.pdf?did=10660&prodName=TB6612FNG");
        // 根据外设分配元件（通信接口只按需补 USB-TTL，电源不单独列器件）
        std::set<std::string> listed_devices;
        std::set<std::string> catalogued;
        bool key_added=false, usb_ttl_added=false, oled_added=false, mpu_added=false;
        for (auto& a : assigns) {
            std::string n = a.value("name", "");
            std::transform(n.begin(),n.end(),n.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
            if(!listed_devices.insert(n).second)continue;
            if (n == "led") {
                catalogued.insert(n);
                add("发光二极管 LED", "5mm 红/绿", "直插", 1, "0.05", "指示",
                    "https://so.szlcsc.com/global.html?k=LED");
                add("限流电阻", "220Ω", "直插", 1, "0.01", "串 LED",
                    "https://so.szlcsc.com/global.html?k=电阻");
            } else if (n == "dht11" || n == "dht22") {
                catalogued.insert(n);
                add(n == "dht22" ? "DHT22 温湿度模块" : "DHT11 温湿度模块", "3 脚 VCC/DATA/GND", "模块", 1,
                    n == "dht22" ? "12.00" : "5.00", "传感器",
                    "https://www.aosong.com/products-21.html");
                add("上拉电阻", "4.7kΩ", "直插", 1, "0.01", "DATA 上拉",
                    "https://so.szlcsc.com/global.html?k=电阻");
            } else if (n == "buzzer") {
                catalogued.insert(n);
                add("有源蜂鸣器", "5V/3.3V", "直插", 1, "0.80", "报警",
                    "https://so.szlcsc.com/global.html?k=蜂鸣器");
                add("三极管 S8050", "NPN", "TO-92", 1, "0.05", "驱动蜂鸣器",
                    "https://so.szlcsc.com/global.html?k=S8050");
                add("基极电阻", "1kΩ", "直插", 1, "0.01", "三极管基极",
                    "https://so.szlcsc.com/global.html?k=电阻");
                add("续流二极管 1N4148", "开关二极管", "DO-35", 1, "0.03", "反并蜂鸣器",
                    "https://so.szlcsc.com/global.html?k=1N4148");
            } else if (n == "key" || n.find("button") != std::string::npos || n.find("key") != std::string::npos) {
                catalogued.insert(n);
                if (!key_added) {
                    key_added=true;
                    add("轻触按键", "6x6mm", "直插", 1, "0.10", "输入",
                        "https://so.szlcsc.com/global.html?k=轻触按键");
                    add("下拉/上拉电阻", "10kΩ", "直插", 1, "0.01", "按键上下拉",
                        "https://so.szlcsc.com/global.html?k=电阻");
                }
            } else if (n.find("usart") != std::string::npos || n.find("uart") != std::string::npos ||
                       n.find("usb-ttl") != std::string::npos || n.find("usb_ttl") != std::string::npos ||
                       n.find("usb转ttl") != std::string::npos) {
                catalogued.insert(n);
                if (!usb_ttl_added) {
                    usb_ttl_added=true;
                    add("USB转TTL模块", "电平与板卡一致", "模块", 1, "8.00", "TX/RX交叉，共地",
                        "https://so.szlcsc.com/global.html?k=USB%E8%BD%ACTTL");
                }
            } else if (n.find("oled") != std::string::npos || n.find("ssd1306") != std::string::npos) {
                catalogued.insert(n);
                if (!oled_added) {
                    oled_added=true;
                    add("OLED 显示模块", "SSD1306 128x64 I2C", "模块", 1, "10.00", "按模块丝印核对供电与 I2C 地址",
                        "https://so.szlcsc.com/global.html?k=OLED");
                }
            } else if (n.find("mpu6050") != std::string::npos || n.find("mpu-6050") != std::string::npos ||
                       n.find("mpu_6050") != std::string::npos) {
                catalogued.insert(n);
                if (!mpu_added) {
                    mpu_added=true;
                    add("MPU6050 六轴传感器模块", "GY-521 I2C 3.3V", "模块", 1, "6.00", "注意模块供电与电平",
                        "https://so.szlcsc.com/global.html?k=MPU6050");
                }
            } else if (n.find("ds18b20") != std::string::npos) {
                catalogued.insert(n);
                add("DS18B20 数字温度传感器", "TO-92 单总线", "直插", 1, "3.00", "传感器",
                    "https://so.szlcsc.com/global.html?k=DS18B20");
                add("上拉电阻", "4.7kΩ", "直插", 1, "0.01", "DQ 上拉",
                    "https://so.szlcsc.com/global.html?k=电阻");
            } else if (n.find("hc-sr04") != std::string::npos || n.find("hc_sr04") != std::string::npos || n.find("hcsr04") != std::string::npos) {
                catalogued.insert(n);
                add("HC-SR04 超声波测距模块", "5V Trig/Echo", "模块", 1, "5.00", "Echo 回波电平较高，按板卡做电平处理",
                    "https://so.szlcsc.com/global.html?k=HC-SR04");
            } else if (n.find("sg90") != std::string::npos || n.find("servo") != std::string::npos || n.find("舵机") != std::string::npos) {
                catalogued.insert(n);
                add("SG90 舵机", "5V PWM 50Hz", "模块", 1, "6.00", "大电流时建议外部 5V 供电并与主控共地",
                    "https://so.szlcsc.com/global.html?k=SG90");
            } else if (n.find("at24c02") != std::string::npos) {
                catalogued.insert(n);
                add("AT24C02 EEPROM 模块", "I2C 2Kbit 3.3V", "模块", 1, "2.50", "注意上拉与模块电平",
                    "https://so.szlcsc.com/global.html?k=AT24C02");
            } else if (n.find("w25q64") != std::string::npos) {
                catalogued.insert(n);
                add("W25Q64 SPI Flash 模块", "8MB 3.3V", "模块", 1, "4.00", "CS 上拉、电平 3.3V",
                    "https://so.szlcsc.com/global.html?k=W25Q64");
            } else if (n.find("uln2003") != std::string::npos || n.find("28byj") != std::string::npos || n.find("步进") != std::string::npos) {
                catalogued.insert(n);
                catalogued.insert("uln2003"); catalogued.insert("28byj-48");
                if (listed_devices.insert("stepper-kit-listed").second) {
                    add("ULN2003 步进电机驱动板", "配 28BYJ-48 5V", "模块", 1, "4.00", "板上含驱动三极管",
                        "https://so.szlcsc.com/global.html?k=ULN2003");
                    add("28BYJ-48 步进电机", "5V 四相五线减速步进", "电机", 1, "8.00", "外接电机电源",
                        "https://so.szlcsc.com/global.html?k=28BYJ-48");
                }
            } else if (n.find("电位器") != std::string::npos || n.find("potentiometer") != std::string::npos ||
                       n.find("信号源") != std::string::npos || n.find("模拟") != std::string::npos ||
                       n.find("被测电压") != std::string::npos) {
                catalogued.insert(n);
                add("10kΩ 电位器 / 被测电压源", "模拟量输入 0~3.3V", "直插", 1, "0.50", "按实际被测信号准备，与主控共地",
                    "https://so.szlcsc.com/global.html?k=电位器");
            } else if (n.find("lcd1602") != std::string::npos || n.find("1602") != std::string::npos) {
                catalogued.insert(n);
                add("LCD1602 字符液晶", "16x2 5V", "模块", 1, "8.00", "注意 5V 供电与电平",
                    "https://so.szlcsc.com/global.html?k=LCD1602");
            }
        }
        // 其它出现在连接清单里但未进目录的器件：补通用条目，避免 BOM 漏掉关键器件
        for (auto& a : assigns) {
            std::string n = a.value("name", "");
            std::string key = n;
            std::transform(key.begin(),key.end(),key.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
            if (key.empty() || catalogued.count(key) || listed_devices.count(key) == 0) continue;
            if (std::regex_search(key,std::regex("(usart|uart|usb-ttl|usb|i2c|spi|swd|adc|gpio|tim[0-9]|timer|pwm|can|gnd|vcc|3v3|3\\.3v|5v)"))) {
                catalogued.insert(key); continue;
            }
            catalogued.insert(key);
            add(n, "按模块规格", "模块", 1, "待选型", "依据连接清单补充，采购前核对型号与电平");
        }
        add("面包板", "MB-102", "830 孔", 1, "5.00", "可选",
            "https://so.szlcsc.com/global.html?k=面包板");
        add("杜邦线", "公对母/母对母", "40P", 1, "3.00", "若干",
            "https://so.szlcsc.com/global.html?k=杜邦线");

        // 计算总价
        double total = 0;
        for (auto& it : items) {
            double price = 0, qty = it.value("qty", 1);
            try { price = std::stod(it.value("price", "0")); } catch (...) {}
            total += price * qty;
        }

        // 生成 BOM.md
        std::ostringstream md;
        md << "# 物料清单（BOM）\n\n";
        md << "> 参考价来自电商平台大致区间，实际以采购为准。\n\n";
        if (tb6612) md << "> TB6612驱动模块待选型，其费用未计入下方合计。\n\n";
        md << "| 序号 | 名称 | 参数 | 封装 | 数量 | 参考单价(¥) | 小计(¥) | 备注 |\n";
        md << "|------|------|------|------|------|------------|---------|------|\n";
        int idx = 1;
        for (auto& it : items) {
            double price = 0; try { price = std::stod(it.value("price", "0")); } catch (...) {}
            int qty = it.value("qty", 1);
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%.2f", price * qty);
            md << "| " << idx++ << " | " << it.value("name", "") << " | " << it.value("param", "")
               << " | " << it.value("pkg", "") << " | " << qty << " | " << it.value("price", "")
               << " | " << buf << " | " << it.value("note", "") << " |\n";
        }
        char tb[32];
        std::snprintf(tb, sizeof(tb), "%.2f", total);
        md << "| | **合计** | | | | | **" << tb << "** | |\n";

        r.files.emplace_back("bom.md", md.str());
        r.data = {{"items", items}, {"total", total}, {"currency", "CNY"}};

        std::ostringstream os;
        os << "已生成物料清单，共 " << items.size() << " 项，参考总价 ¥" << std::fixed << std::setprecision(2) << total << "\n";
        os << "主要器件:\n";
        for (auto& it : items) os << "  - " << it.value("name", "") << " ×" << it.value("qty", 1)
                                  << "（¥" << it.value("price", "") << "/个）\n";
        r.output = os.str();
        return r;
    }
};

// ============================================================
// 工程修改工具（仅在导入现有工程的任务中使用）
// ============================================================
namespace {

std::string pj_read(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return "";
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

bool pj_write(const std::string& path, const std::string& content) {
    std::error_code ec;
    fs::path p(path);
    if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f.write(content.data(), (std::streamsize)content.size());
    return f.good();
}

json pj_read_json(const std::string& path) {
    std::string s = pj_read(path);
    if (s.empty()) return json();
    try { return json::parse(s); } catch (...) { return json(); }
}

} // namespace

// ------------------------------------------------------------
// project_scan：工程索引与代码理解
// ------------------------------------------------------------
class ProjectScanTool : public Tool {
public:
    std::string name() const override { return "project_scan"; }
    std::string description() const override {
        return "扫描导入的现有工程：文件索引、include 依赖、函数/宏符号、外设使用、构建体系（仅工程修改任务）";
    }
    ToolResult run(const json& args) override {
        ToolResult r;
        std::string dir = args.value("project_dir", "");
        std::string task_id = args.value("task_id", "");
        if (dir.empty()) { r.ok = false; r.error = "缺少工程目录"; return r; }
        ProjectIndex idx = scan_project(dir);
        if (idx.files.empty()) {
            r.ok = false;
            r.error = "工程中没有可分析的文件：" + dir;
            return r;
        }
        json full = idx.to_json();
        if (!task_id.empty())
            pj_write("output/" + task_id + "/index.json", full.dump(2));
        // 状态里只返回摘要，避免轮询负载过大
        json data = full;
        if (data["files"].size() > 200) {
            json arr = json::array();
            int n = 0;
            for (const auto& f : data["files"]) { if (n++ >= 200) break; arr.push_back(f); }
            data["files"] = arr;
            data["files_total"] = (int)idx.files.size();
        }
        if (data["symbols"].size() > 120) {
            json arr = json::array();
            int n = 0;
            for (const auto& s : data["symbols"]) { if (n++ >= 120) break; arr.push_back(s); }
            data["symbols"] = arr;
            data["symbols_total"] = (int)idx.symbols.size();
        }
        r.data = data;
        r.output = idx.summary();
        return r;
    }
};

// ------------------------------------------------------------
// project_plan：生成跨文件修改计划 + Diff（不写工程）
// ------------------------------------------------------------
class ProjectPlanTool : public Tool {
public:
    std::string name() const override { return "project_plan"; }
    std::string description() const override {
        return "基于工程索引与大模型生成最小跨文件补丁计划，计算修改前后 Diff（仅工程修改任务）";
    }
    ToolResult run(const json& args) override {
        ToolResult r;
        std::string task_id = args.value("task_id", "");
        std::string dir = args.value("project_dir", "");
        std::string instruction = args.value("instruction", "");
        if (task_id.empty() || dir.empty() || instruction.empty()) {
            r.ok = false;
            r.error = "缺少 task_id / project_dir / instruction";
            return r;
        }
        if (!LlmClient::enabled()) {
            r.ok = false;
            r.error = "大模型未启用，无法为现有工程生成修改计划";
            return r;
        }
        ProjectIndex idx = scan_project(dir);
        auto files = read_project_text(dir);
        if (files.empty()) {
            r.ok = false;
            r.error = "工程中没有可读取的源码文件";
            return r;
        }
        // 确定性拦截：换平台 / 删除工程 / 烧录等不合理需求
        std::string limit_reason;
        if (!instruction_allowed(instruction, idx, limit_reason)) {
            r.ok = false;
            r.error = limit_reason;
            r.output = "拒绝修改：" + limit_reason;
            r.data = {{"supported", false}, {"reason", limit_reason}};
            pj_write("output/" + task_id + "/plan/plan.json", r.data.dump(2));
            pj_write("output/" + task_id + "/plan/plan.md",
                     "# 修改计划\n\n拒绝执行：" + limit_reason + "\n");
            return r;
        }
        std::string ctx = project_context_for_llm(idx, files);
        EditPlan plan;
        std::string err;
        bool plan_ok = false;
        auto try_plan = [&](const std::string& extra_ctx) -> bool {
            auto resp = LlmClient::plan_edits(instruction, ctx + extra_ctx);
            if (!resp) { err = "大模型未返回有效的修改计划（网络或格式问题）"; return false; }
            EditPlan p;
            std::string e;
            if (!parse_edit_plan(*resp, p, e)) { err = "修改计划解析失败：" + e; return false; }
            if (!p.supported) { plan = p; return true; }   // 明确拒绝也是有效结果
            if (!validate_edit_plan(p, files, e)) { err = e; return false; }
            plan = p;
            return true;
        };
        plan_ok = try_plan("");
        for (int retry = 0; retry < 2 && !plan_ok; ++retry) {
            std::string feedback;
            feedback += "\n\n## 上一次修改计划被拒绝\n原因：" + err +
                        "\n请重新输出完整 JSON 计划：find 必须逐字复制下面文件内容中的片段，且只做必要的最小修改。\n";
            // 附带常见出错文件的完整内容，帮助模型精确复述
            for (const auto& bf : idx.build_files) {
                auto it = files.find(bf);
                if (it != files.end())
                    feedback += "\n### 文件: " + bf + "\n```\n" + it->second.substr(0, 6000) + "\n```\n";
            }
            auto it_main = files.find("Core/Src/main.c");
            if (it_main != files.end())
                feedback += "\n### 文件: Core/Src/main.c\n```c\n" +
                            it_main->second.substr(0, 6000) + "\n```\n";
            plan_ok = try_plan(feedback);
        }
        if (!plan_ok) {
            r.ok = false;
            r.error = err;
            r.output = "生成修改计划失败：" + err;
            return r;
        }
        std::string base = "output/" + task_id + "/plan/";
        if (!plan.supported) {
            pj_write(base + "plan.json", plan.to_json().dump(2));
            pj_write(base + "plan.md", "# 修改计划\n\n不支持该需求：" + plan.reason + "\n");
            r.ok = false;
            r.error = plan.reason;
            r.data = plan.to_json();
            r.output = "拒绝修改：" + plan.reason;
            return r;
        }
        if (!validate_edit_plan(plan, files, err)) {
            r.ok = false;
            r.error = "修改计划校验失败：" + err;
            r.data = plan.to_json();
            return r;
        }
        // 计算修改后的文件集合与 Diff（不落盘到工程）
        auto after = files;
        json report;
        if (!apply_edit_plan(after, plan, err, &report)) {
            r.ok = false;
            r.error = "修改计划无法应用：" + err;
            return r;
        }
        std::string diff = build_diff(files, after);
        pj_write(base + "plan.json", plan.to_json().dump(2));
        pj_write(base + "diff.patch", diff);
        pj_write(base + "plan.md",
                 "# 修改计划\n\n" + plan.analysis + "\n\n" + plan.summary() + "\n");
        r.data = plan.to_json();
        r.data["apply_preview"] = report;
        r.data["diff"] = utf8_prefix(diff, 20000);
        r.data["diff_path"] = base + "diff.patch";
        r.data["plan_path"] = base + "plan.json";
        r.data["patch_count"] = (int)plan.patches.size();
        r.data["new_file_count"] = (int)plan.new_files.size();
        std::ostringstream os;
        os << "修改计划：涉及 " << plan.files.size() << " 个文件，补丁 "
           << plan.patches.size() << " 处，新增文件 " << plan.new_files.size() << " 个\n";
        if (!plan.analysis.empty()) os << "方案：" << plan.analysis << "\n";
        if (!plan.risk.empty()) os << "风险：" << plan.risk << "\n";
        os << "Diff 已生成（" << diff.size() << " 字节），等待确认后应用";
        r.output = os.str();
        return r;
    }
};

// ------------------------------------------------------------
// project_apply：应用补丁到工作副本
// ------------------------------------------------------------
class ProjectApplyTool : public Tool {
public:
    std::string name() const override { return "project_apply"; }
    std::string description() const override {
        return "把已确认的修改计划应用到工程工作副本，输出变更清单（仅工程修改任务）";
    }
    ToolResult run(const json& args) override {
        ToolResult r;
        std::string task_id = args.value("task_id", "");
        std::string input_dir = args.value("project_dir", "");
        std::string work_dir = args.value("work_dir", "");
        if (task_id.empty() || input_dir.empty() || work_dir.empty()) {
            r.ok = false;
            r.error = "缺少 task_id / project_dir / work_dir";
            return r;
        }
        std::string plan_path = "output/" + task_id + "/plan/plan.json";
        json pj = pj_read_json(plan_path);
        if (!pj.is_object()) {
            r.ok = false;
            r.error = "找不到修改计划（请先生成计划）";
            return r;
        }
        EditPlan plan;
        std::string err;
        if (!parse_edit_plan(pj, plan, err)) {
            r.ok = false;
            r.error = "修改计划解析失败：" + err;
            return r;
        }
        if (!plan.supported) {
            r.ok = false;
            r.error = plan.reason;
            return r;
        }
        auto files = read_project_text(input_dir);
        json report;
        if (!apply_edit_plan(files, plan, err, &report)) {
            r.ok = false;
            r.error = "应用补丁失败：" + err;
            return r;
        }
        if (!copy_project_dir(input_dir, work_dir, err)) {
            r.ok = false;
            r.error = "创建工作副本失败：" + err;
            return r;
        }
        for (const auto& f : report.value("changed_files", json::array())) {
            std::string rel = f.get<std::string>();
            auto it = files.find(rel);
            if (it == files.end()) continue;
            if (!write_project_file(work_dir, rel, it->second, err)) {
                r.ok = false;
                r.error = "写入修改文件失败：" + err;
                return r;
            }
        }
        json changes = json{{"task_id", task_id},
                            {"changed_files", report["changed_files"]},
                            {"patch_count", report["patch_count"]},
                            {"new_file_count", report["new_file_count"]},
                            {"analysis", plan.analysis},
                            {"instruction", args.value("instruction", "")}};
        pj_write("output/" + task_id + "/changes.json", changes.dump(2));
        std::ostringstream md;
        md << "# 代码变更清单\n\n";
        md << "- 需求：" << args.value("instruction", "") << "\n";
        md << "- 修改文件：" << report["changed_files"].size() << " 个\n";
        if (!plan.analysis.empty()) md << "- 方案：" << plan.analysis << "\n";
        md << "\n| 文件 | 补丁 | 说明 |\n|---|---|---|\n";
        for (const auto& p : plan.patches) {
            md << "| " << p.file << " | 修改 | " << p.reason << " |\n";
        }
        for (const auto& n : plan.new_files) {
            md << "| " << n.path << " | 新增 | " << n.reason << " |\n";
        }
        pj_write("output/" + task_id + "/CHANGES.md", md.str());
        r.data = changes;
        r.data["work_dir"] = work_dir;
        r.output = "已应用补丁：" + std::to_string(plan.patches.size()) + " 处，新增文件 " +
                   std::to_string(plan.new_files.size()) + " 个，工作副本位于 " + work_dir;
        return r;
    }
};

// ------------------------------------------------------------
// project_export：打包修改后的工程 + 修改报告
// ------------------------------------------------------------
class ProjectExportTool : public Tool {
public:
    std::string name() const override { return "project_export"; }
    std::string description() const override {
        return "导出修改后的工程 ZIP、Diff、变更清单与修改报告（仅工程修改任务）";
    }
    ToolResult run(const json& args) override {
        ToolResult r;
        std::string task_id = args.value("task_id", "");
        std::string work_dir = args.value("work_dir", "");
        std::string project_name = args.value("project_name", "project");
        std::string instruction = args.value("instruction", "");
        if (task_id.empty() || work_dir.empty()) {
            r.ok = false;
            r.error = "缺少 task_id / work_dir";
            return r;
        }
        std::error_code ec;
        if (!fs::is_directory(work_dir, ec)) {
            r.ok = false;
            r.error = "工程工作副本不存在：" + work_dir;
            return r;
        }
        // 验收测试钩子：验证“修改成功但导出失败”时任务不得标记 done
        if (const char* e = std::getenv("MINIBUDDY_FAIL_EXPORT")) {
            if (e[0] == '1') {
                r.ok = false;
                r.error = "测试注入：导出失败（MINIBUDDY_FAIL_EXPORT=1）";
                return r;
            }
        }
        std::vector<std::pair<std::string, std::string>> files;
        for (fs::recursive_directory_iterator it(work_dir, ec), end; it != end; it.increment(ec)) {
            if (!it->is_regular_file()) continue;
            std::string rel = fs::relative(it->path(), work_dir, ec).generic_string();
            if (ec) continue;
            std::string content = pj_read(it->path().string());
            if (content.size() > 2u * 1024 * 1024) continue;
            files.emplace_back(rel, content);
        }
        if (files.empty()) { r.ok = false; r.error = "工作副本为空，无法导出"; return r; }
        std::string zip = make_zip(files);
        std::string zip_path = "output/" + task_id + "/project.zip";
        if (!pj_write(zip_path, zip)) { r.ok = false; r.error = "写入 ZIP 失败"; return r; }

        // 变更清单 / diff
        json changes = pj_read_json("output/" + task_id + "/changes.json");
        std::string diff = pj_read("output/" + task_id + "/plan/diff.patch");
        pj_write("output/" + task_id + "/diff.patch", diff);
        std::string changes_md = pj_read("output/" + task_id + "/CHANGES.md");

        // 编译结果
        json build = pj_read_json("output/" + task_id + "/build/build_report.json");

        std::ostringstream rep;
        rep << "# 工程修改报告\n\n";
        rep << "- 工程：" << project_name << "\n";
        rep << "- 需求：" << instruction << "\n";
        rep << "- 修改文件：" << (changes.contains("changed_files")
                                   ? (int)changes["changed_files"].size() : 0) << " 个\n";
        rep << "- 补丁：" << changes.value("patch_count", 0) << " 处，新增文件 "
            << changes.value("new_file_count", 0) << " 个\n\n";
        rep << "## 修改方案\n\n" << changes.value("analysis", "") << "\n\n";
        rep << "## 变更清单\n\n";
        if (changes.contains("changed_files")) {
            for (const auto& f : changes["changed_files"])
                rep << "- " << f.get<std::string>() << "\n";
        }
        rep << "\n## 编译验证\n\n";
        if (build.is_object() && build.contains("verification")) {
            rep << "- 结论：" << (build.value("success", false) ? "通过" : "未通过")
                << "（" << build.value("level_label", "") << "）\n";
            rep << "- 构建尝试：" << build.value("attempts", 0) << " 次，AI 修复 "
                << build.value("fix_rounds", 0) << " 轮\n";
            if (build.contains("flash") && build["flash"].is_object())
                rep << "- Flash：" << build["flash"].value("used", 0LL) << " B / "
                    << build["flash"].value("limit", 0LL) << " B\n";
            if (build.contains("ram") && build["ram"].is_object())
                rep << "- RAM：" << build["ram"].value("used", 0LL) << " B / "
                    << build["ram"].value("limit", 0LL) << " B\n";
            rep << "- 烧录：未执行；真机验证：未执行\n";
        } else {
            rep << "（未找到构建报告）\n";
        }
        rep << "\n## 代码变更（Diff 摘要）\n\n```diff\n"
            << utf8_prefix(diff, 6000) << "\n```\n";
        rep << "\n## 回滚\n\n"
            << "- 修改前快照：`output/<project>/input`\n"
            << "- 接口：`POST /api/project/<project_id>/revert`\n";
        std::string report_path = "output/" + task_id + "/MODIFY_REPORT.md";
        pj_write(report_path, rep.str());
        (void)changes_md;

        r.data = {{"zip_path", zip_path}, {"zip_size", (long long)zip.size()},
                  {"file_count", (int)files.size()},
                  {"report_path", report_path},
                  {"diff_path", "output/" + task_id + "/diff.patch"},
                  {"changes_path", "output/" + task_id + "/CHANGES.md"},
                  {"build_ok", build.value("success", false)},
                  {"level", build.value("level", "")}};
        r.output = "已导出工程：" + std::to_string(files.size()) + " 个文件，" +
                   std::to_string(zip.size()) + " 字节；报告与 Diff 已生成";
        return r;
    }
};

// ============================================================
// 工具注册表
// ============================================================
ToolRegistry::ToolRegistry() {
    add(std::make_shared<BoardInfoQueryTool>());
    add(std::make_shared<PinValidateTool>());
    add(std::make_shared<FirmwareCodegenTool>());
    add(std::make_shared<ProjectAssembleTool>());
    add(std::make_shared<HardwareDocGeneratorTool>());
    add(std::make_shared<FileReaderTool>());
    add(std::make_shared<FileWriterTool>());
    add(std::make_shared<ReportExporterTool>());
    add(std::make_shared<CompileInvokerTool>());
    add(std::make_shared<BuildErrorAnalyzeTool>());
    add(std::make_shared<DebugDiagnoseTool>());
    add(std::make_shared<BomGeneratorTool>());
    add(std::make_shared<ProjectScanTool>());
    add(std::make_shared<ProjectPlanTool>());
    add(std::make_shared<ProjectApplyTool>());
    add(std::make_shared<ProjectExportTool>());
}
void ToolRegistry::add(std::shared_ptr<Tool> t) { tools_[t->name()] = t; }
Tool* ToolRegistry::get(const std::string& name) {
    auto it = tools_.find(name);
    return it == tools_.end() ? nullptr : it->second.get();
}
json ToolRegistry::list() const {
    json arr = json::array();
    for (auto& kv : tools_) {
        arr.push_back({{"name", kv.second->name()}, {"description", kv.second->description()}});
    }
    return arr;
}
std::vector<std::string> ToolRegistry::names() const {
    std::vector<std::string> v;
    for (auto& kv : tools_) v.push_back(kv.first);
    return v;
}

} // namespace mwb
