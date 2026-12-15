#include "diagram.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <vector>

namespace mwb {
namespace {

std::string xml_esc(const std::string& s) {
    std::string o;
    o.reserve(s.size());
    for (char c : s) {
        switch (c) {
        case '&':  o += "&amp;";  break;
        case '<':  o += "&lt;";   break;
        case '>':  o += "&gt;";   break;
        case '"':  o += "&quot;"; break;
        case '\'': o += "&#39;";  break;
        default:   o += c;        break;
        }
    }
    return o;
}

std::string lower_copy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}

bool contains_ci(const std::string& hay, const std::string& needle) {
    return lower_copy(hay).find(lower_copy(needle)) != std::string::npos;
}

enum class DevKind { Led, Button, Dht11, Buzzer, Uart, Pwm, Analog, Generic };

struct PinConn {
    std::string name;
    std::string mcu_pin;
    std::string device_pin;
    std::string desc;
    std::string voltage;
    std::string type;
    // -1 unknown, 0 active-high, 1 active-low. Set from the assign's active_low field.
    int active_low = -1;
};

std::string upper_copy(std::string text) {
    for (auto& c : text) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return text;
}

std::string code_tokens(const std::string& source) {
    std::string out = source;
    enum Mode { normal, line_comment, block_comment, quoted, character } mode = normal;
    bool escaped = false;
    for (size_t i=0; i<source.size(); ++i) {
        const char c=source[i], next=i+1<source.size()?source[i+1]:'\0';
        if (mode==normal) {
            if (c=='/' && next=='/') { mode=line_comment; out[i]=' ';out[++i]=' '; }
            else if (c=='/' && next=='*') { mode=block_comment; out[i]=' ';out[++i]=' '; }
            else if (c=='"' || c=='\'') {mode=c=='"'?quoted:character;out[i]=' ';}
        } else {
            if (c!='\n') out[i]=' ';
            if (mode==line_comment && c=='\n') mode=normal;
            else if (mode==block_comment && c=='*' && next=='/') {out[++i]=' ';mode=normal;}
            else if (mode==quoted || mode==character) {
                if (escaped) escaped=false;
                else if (c=='\\') escaped=true;
                else if (c==(mode==quoted?'"':'\'')) mode=normal;
            }
        }
    }
    return out;
}

struct Device {
    std::string id;
    std::string title;
    DevKind kind = DevKind::Generic;
    std::string voltage;
    std::vector<PinConn> pins;
};

struct BoardInfo {
    std::string name = "MCU";
    std::string mcu = "MCU";
    std::string voltage = "3.3V";
};

BoardInfo read_board(const json& board) {
    BoardInfo b;
    if (board.is_object()) {
        b.name = board.value("name", board.value("mcu", std::string("MCU")));
        b.mcu = board.value("mcu", b.name);
        b.voltage = board.value("voltage", std::string("3.3V"));
        if (b.name.empty()) b.name = "MCU";
        if (b.mcu.empty()) b.mcu = b.name;
    }
    return b;
}

// True only for a standalone "led" word/token (led, led1, led_red, status_led).
// Substring matching would misclassify "oled"/"oled_ssd1306" as an LED.
bool is_led_name(const std::string& name) {
    const std::string l = lower_copy(name);
    return std::regex_search(l, std::regex(R"((^|[^a-z0-9])led[0-9]*([^a-z0-9]|$))"));
}

DevKind classify(const PinConn& p) {
    std::string n = lower_copy(p.name);
    std::string t = lower_copy(p.type);
    std::string d = lower_copy(p.desc);
    if(t=="analog" || n.find("模拟信号源")!=std::string::npos)return DevKind::Analog;
    if (n.find("dht") != std::string::npos) return DevKind::Dht11;
    if (n.find("buzzer") != std::string::npos || d.find("蜂鸣") != std::string::npos)
        return DevKind::Buzzer;
    if (is_led_name(n)) return DevKind::Led;
    if (n.find("key") != std::string::npos || n.find("button") != std::string::npos ||
        n.find("btn") != std::string::npos || d.find("按键") != std::string::npos)
        return DevKind::Button;
    if (n.find("usart") != std::string::npos || n.find("uart") != std::string::npos || t == "uart")
        return DevKind::Uart;
    if (n.find("pwm") != std::string::npos || t == "pwm") return DevKind::Pwm;
    return DevKind::Generic;
}

std::string kind_title(DevKind k, const std::string& fallback) {
    switch (k) {
    case DevKind::Led:    return "LED（含限流电阻）";
    case DevKind::Button: return "按键电路（含上下拉）";
    case DevKind::Dht11:  return "DHT11";
    case DevKind::Buzzer: return "蜂鸣器驱动级";
    case DevKind::Uart:   return fallback.empty() ? "USART" : fallback;
    case DevKind::Pwm:    return "PWM";
    default:              return fallback.empty() ? "外设" : fallback;
    }
}

std::string group_id(const PinConn& p, DevKind k) {
    std::string n = p.name;
    if (k == DevKind::Uart) {
        std::string up = n;
        auto cut = [&](const std::string& suf) {
            if (up.size() > suf.size() &&
                lower_copy(up.substr(up.size() - suf.size())) == lower_copy(suf))
                up = up.substr(0, up.size() - suf.size());
        };
        cut("_TX"); cut("_RX"); cut("-TX"); cut("-RX");
        return up.empty() ? "usart" : lower_copy(up);
    }
    if (k == DevKind::Led) return "led";
    if (k == DevKind::Button) return "key";
    if (k == DevKind::Dht11) return "dht11";
    if (k == DevKind::Buzzer) return "buzzer";
    if (k == DevKind::Pwm) return "pwm:" + lower_copy(n);
    return lower_copy(n.empty() ? "dev" : n);
}

bool is_power_name(const std::string& s) {
    std::string l = lower_copy(s);
    return l == "vcc" || l == "vdd" || l == "5v" || l == "3.3v" || l == "3v3" ||
           l == "vin" || l == "gnd" || l == "vss" || l == "ground";
}

bool is_cathode_terminal(const std::string& pin) {
    const auto u = upper_copy(pin);
    return u == "K" || u == "C" || u == "CATHODE" || pin == "阴极";
}

bool is_anode_terminal(const std::string& pin) {
    const auto u = upper_copy(pin);
    return u == "A" || u == "ANODE" || pin == "+" || pin == "阳极";
}

std::string replace_literal(std::string s, const std::string& from, const std::string& to) {
    if (from.empty()) return s;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

// -1 when the assign has no structured polarity flag.
int read_active_low_flag(const json& row) {
    if (!row.is_object() || !row.contains("active_low") || row["active_low"].is_null()) return -1;
    const auto& v = row["active_low"];
    if (v.is_boolean()) return v.get<bool>() ? 1 : 0;
    if (v.is_number()) return v.get<double>() != 0.0 ? 1 : 0;
    if (v.is_string()) {
        const auto s = lower_copy(v.get<std::string>());
        if (s == "1" || s == "true" || s == "yes" || s == "on") return 1;
        if (s == "0" || s == "false" || s == "no" || s == "off") return 0;
    }
    return -1;
}

bool assign_is_led_signal(const json& row) {
    if (!row.is_object() || !is_led_name(row.value("name", std::string()))) return false;
    const auto role = row.value("device_pin", std::string());
    const auto pin = row.value("pin", std::string());
    const auto type = row.value("type", std::string());
    if (type == "power" || type == "external") return false;
    if (is_power_name(role) || is_power_name(pin)) return false;
    return true;
}

// Structured active_low wins. PC13 is the Blue Pill onboard LED when the flag
// is absent. Cathode terminal names and the legacy description phrases are
// fallbacks for assigns that predate the flag.
bool led_row_active_low(const json& row) {
    const int flag = read_active_low_flag(row);
    if (flag >= 0) return flag == 1;
    if (upper_copy(row.value("pin", std::string())) == "PC13") return true;
    if (is_cathode_terminal(row.value("device_pin", std::string()))) return true;
    const auto desc = row.value("desc", std::string());
    return contains_ci(desc, "低电平点亮") || contains_ci(desc, "低电平有效");
}

void normalize_led_assign(json& row) {
    if (!assign_is_led_signal(row)) return;
    const bool low = led_row_active_low(row);
    row["active_low"] = low;
    const auto role = row.value("device_pin", std::string());
    if (low && (role.empty() || role == "-" || is_anode_terminal(role)))
        row["device_pin"] = "K";
    else if (!low && is_cathode_terminal(role))
        row["device_pin"] = "A";
    auto desc = row.value("desc", std::string());
    if (low) {
        if (desc.find("高电平点亮") != std::string::npos)
            desc = replace_literal(desc, "高电平点亮", "低电平点亮");
        if (desc.find("低电平点亮") == std::string::npos &&
            desc.find("低电平有效") == std::string::npos) {
            desc += desc.empty() ? "低电平点亮" : "；低电平点亮";
        }
    } else if (desc.find("低电平点亮") != std::string::npos ||
               desc.find("低电平有效") != std::string::npos) {
        desc = replace_literal(replace_literal(desc, "低电平有效", "高电平点亮"),
                               "低电平点亮", "高电平点亮");
    }
    row["desc"] = desc;
}

bool led_signal_pin(const PinConn& p) {
    if (p.type == "power" || p.type == "external") return false;
    if (is_power_name(p.device_pin) || is_power_name(p.mcu_pin)) return false;
    return true;
}

bool led_active_low(const Device& d) {
    bool explicit_set = false;
    bool explicit_low = false;
    for (const auto& p : d.pins) {
        if (!led_signal_pin(p)) continue;
        if (p.active_low == 1) { explicit_set = true; explicit_low = true; }
        else if (p.active_low == 0) explicit_set = true;
    }
    if (explicit_set) return explicit_low;
    for (const auto& p : d.pins) {
        if (!led_signal_pin(p)) continue;
        if (upper_copy(p.mcu_pin) == "PC13" || is_cathode_terminal(p.device_pin)) return true;
        if (contains_ci(p.desc, "低电平点亮") || contains_ci(p.desc, "低电平有效")) return true;
    }
    return false;
}

std::vector<Device> collect_devices(const json& assigns, const BoardInfo& board) {
    std::vector<Device> devs;
    std::map<std::string, size_t> index;
    if (!assigns.is_array()) return devs;
    json rows = assigns;
    for (auto& row : rows)
        if (row.is_object()) normalize_led_assign(row);
    for (const auto& a : rows) {
        if (!a.is_object()) continue;
        PinConn p;
        p.name = a.value("name", std::string("?"));
        p.mcu_pin = a.value("pin", std::string(""));
        p.device_pin = a.value("device_pin", std::string("-"));
        p.desc = a.value("desc", std::string(""));
        p.voltage = a.value("voltage", board.voltage);
        p.type = a.value("type", std::string(""));
        p.active_low = read_active_low_flag(a);
        if (p.device_pin.empty()) p.device_pin = "-";
        DevKind k = classify(p);
        std::string id = group_id(p, k);
        auto it = index.find(id);
        if (it == index.end()) {
            Device d;
            d.id = id;
            d.kind = k;
            if (k == DevKind::Uart) {
                std::string gid = id;
                for (char& c : gid) c = (char)std::toupper((unsigned char)c);
                d.title = kind_title(k, gid);
            } else if (k == DevKind::Generic) {
                d.title = p.name.empty() ? "外设" : p.name;
            } else {
                d.title = kind_title(k, p.name);
            }
            d.voltage = p.voltage.empty() ? board.voltage : p.voltage;
            index[id] = devs.size();
            devs.push_back(std::move(d));
            it = index.find(id);
        }
        devs[it->second].pins.push_back(p);
        if (devs[it->second].voltage.empty())
            devs[it->second].voltage = p.voltage;
    }
    for (auto& d : devs) {
        bool has_vcc = false, has_gnd = false;
        for (const auto& p : d.pins) {
            std::string dp = lower_copy(p.device_pin);
            std::string nm = lower_copy(p.name);
            if (dp == "vcc" || dp == "vdd" || nm.find("vcc") != std::string::npos) has_vcc = true;
            if (dp == "gnd" || dp == "vss" || nm.find("gnd") != std::string::npos) has_gnd = true;
        }
        auto add_pwr = [&](const std::string& dp, const std::string& mcu) {
            PinConn p;
            p.name = d.pins.empty()?d.title:d.pins.front().name;
            p.mcu_pin = mcu;
            p.device_pin = dp;
            p.desc = (dp == "GND") ? "电源地"
                                   : ("电源 " + d.voltage);
            p.voltage = d.voltage;
            p.type = "power";
            d.pins.push_back(p);
        };
        if (d.kind == DevKind::Uart || d.kind==DevKind::Analog) {
            if (!has_gnd) add_pwr("GND", "GND");
        } else if(d.kind==DevKind::Led) {
            const bool low = led_active_low(d);
            if(low && !has_vcc)add_pwr("VCC",d.voltage);
            if(!low && !has_gnd)add_pwr("GND","GND");
        } else {
            if (!has_vcc) add_pwr("VCC", d.voltage.empty() ? board.voltage : d.voltage);
            if (!has_gnd) add_pwr("GND", "GND");
        }
        if(contains_ci(d.id,"tb6612")) {
            auto external=[&](const std::string& role,const std::string& net,const std::string& description) {
                for(const auto& p:d.pins)if(upper_copy(p.device_pin)==role)return;
                PinConn p;p.name=d.pins.front().name;p.device_pin=role;p.mcu_pin=net;
                p.type="external";p.desc=description;d.pins.push_back(p);
            };
            external("VM","VM_EXT","独立电机电源，按电机额定电压");
            external("AO1","MOTOR_A1","电机A端子1");external("AO2","MOTOR_A2","电机A端子2");
            external("BO1","MOTOR_B1","电机B端子1");external("BO2","MOTOR_B2","电机B端子2");
        }
    }
    return devs;
}

enum class Pull { Up, Down };
Pull button_pull(const Device& d) {
    for (const auto& p : d.pins) {
        if (contains_ci(p.desc, "上拉")) return Pull::Up;
        if (contains_ci(p.desc, "下拉")) return Pull::Down;
        if (contains_ci(p.desc, "按下低电平")) return Pull::Up;
        if (contains_ci(p.desc, "按下高电平")) return Pull::Down;
    }
    return Pull::Down;
}

const PinConn* signal_pin(const Device& d) {
    for (const auto& p : d.pins)
        if (p.type != "power" && !is_power_name(p.device_pin) && !is_power_name(p.mcu_pin))
            return &p;
    for (const auto& p : d.pins)
        if (p.type != "power") return &p;
    return d.pins.empty() ? nullptr : &d.pins.front();
}

const PinConn* uart_role(const Device& d, const char* role) {
    std::string want = lower_copy(role);
    // 优先按器件侧引脚（USB-TTL 的 RX/TX）匹配，避免 USART1_TX 的名字后缀抢先命中
    for (const auto& p : d.pins)
        if (lower_copy(p.device_pin) == want) return &p;
    for (const auto& p : d.pins) {
        std::string nm = lower_copy(p.name);
        if (nm.size() >= want.size() && nm.substr(nm.size() - want.size()) == want)
            return &p;
    }
    return nullptr;
}

struct Svg {
    std::ostringstream os;
    int width = 960;
    int height = 540;

    void begin(const std::string& title) {
        os << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
        os << "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" << width
           << "\" height=\"" << height << "\" viewBox=\"0 0 " << width << " " << height
           << "\" font-family=\"Segoe UI, PingFang SC, Microsoft YaHei, sans-serif\">\n";
        os << "<rect width=\"100%\" height=\"100%\" fill=\"#f7f8fa\"/>\n";
        os << "<text x=\"20\" y=\"28\" font-size=\"16\" font-weight=\"700\" fill=\"#1f2329\">"
           << xml_esc(title) << "</text>\n";
    }
    void footer_note(const std::string& note) {
        os << "<text x=\"20\" y=\"" << (height - 12)
           << "\" font-size=\"11\" fill=\"#6b7280\">" << xml_esc(note) << "</text>\n";
    }
    void end() { os << "</svg>\n"; }
    std::string str() const { return os.str(); }

    void rect(double x, double y, double w, double h, const std::string& fill,
              const std::string& stroke, double sw = 1.6, double rr = 8) {
        os << "<rect x=\"" << x << "\" y=\"" << y << "\" width=\"" << w
           << "\" height=\"" << h << "\" rx=\"" << rr << "\" fill=\"" << fill
           << "\" stroke=\"" << stroke << "\" stroke-width=\"" << sw << "\"/>\n";
    }
    void text(double x, double y, const std::string& s, int size, const std::string& fill,
              const std::string& anchor = "start", const std::string& weight = "400") {
        os << "<text x=\"" << x << "\" y=\"" << y << "\" font-size=\"" << size
           << "\" font-weight=\"" << weight << "\" fill=\"" << fill
           << "\" text-anchor=\"" << anchor << "\">" << xml_esc(s) << "</text>\n";
    }
    void line(double x1, double y1, double x2, double y2, const std::string& color,
              double sw = 1.6) {
        os << "<line x1=\"" << x1 << "\" y1=\"" << y1 << "\" x2=\"" << x2
           << "\" y2=\"" << y2 << "\" stroke=\"" << color << "\" stroke-width=\""
           << sw << "\" stroke-linecap=\"round\"/>\n";
    }
    void circle(double cx, double cy, double r, const std::string& fill,
                const std::string& stroke, double sw = 1.4) {
        os << "<circle cx=\"" << cx << "\" cy=\"" << cy << "\" r=\"" << r
           << "\" fill=\"" << fill << "\" stroke=\"" << stroke
           << "\" stroke-width=\"" << sw << "\"/>\n";
    }
    void poly(const std::string& pts, const std::string& fill, const std::string& stroke,
              double sw = 1.4) {
        os << "<polygon points=\"" << pts << "\" fill=\"" << fill << "\" stroke=\""
           << stroke << "\" stroke-width=\"" << sw << "\"/>\n";
    }
    void path(const std::string& d, const std::string& stroke, double sw = 1.6,
              const std::string& fill = "none") {
        os << "<path d=\"" << d << "\" fill=\"" << fill << "\" stroke=\"" << stroke
           << "\" stroke-width=\"" << sw
           << "\" stroke-linecap=\"round\" stroke-linejoin=\"round\"/>\n";
    }
    void pin_dot(double x, double y, const std::string& color) {
        circle(x, y, 3.2, color, color, 0.5);
    }
};

void draw_resistor(Svg& s, double x0, double x1, double y, const std::string& label,
                   const std::string& color = "#334155") {
    if (x1 < x0) std::swap(x0, x1);
    double mid = (x0 + x1) / 2.0;
    double rw = 36, rh = 14;
    s.line(x0, y, mid - rw / 2, y, color, 1.5);
    s.rect(mid - rw / 2, y - rh / 2, rw, rh, "#fff7ed", color, 1.4, 2);
    s.line(mid + rw / 2, y, x1, y, color, 1.5);
    if (!label.empty())
        s.text(mid, y - 12, label, 10, "#9a3412", "middle");
}

void draw_gnd(Svg& s, double x, double y) {
    s.line(x, y, x, y + 8, "#111827", 1.5);
    s.line(x - 12, y + 8, x + 12, y + 8, "#111827", 1.6);
    s.line(x - 8, y + 12, x + 8, y + 12, "#111827", 1.4);
    s.line(x - 4, y + 16, x + 4, y + 16, "#111827", 1.3);
    s.text(x + 16, y + 14, "GND", 10, "#374151", "start");
}

void draw_vcc_flag(Svg& s, double x, double y, const std::string& label) {
    s.line(x, y + 10, x, y, "#b45309", 1.5);
    s.poly(std::to_string(x) + "," + std::to_string(y) + " " +
           std::to_string(x - 7) + "," + std::to_string(y - 12) + " " +
           std::to_string(x + 7) + "," + std::to_string(y - 12),
           "#fef3c7", "#b45309", 1.3);
    s.text(x + 10, y - 4, label, 10, "#b45309", "start", "600");
}

void draw_led_symbol(Svg& s, double x, double y, bool anode_left) {
    if (anode_left) {
        s.poly(std::to_string(x - 10) + "," + std::to_string(y - 10) + " " +
               std::to_string(x - 10) + "," + std::to_string(y + 10) + " " +
               std::to_string(x + 8) + "," + std::to_string(y),
               "#fef2f2", "#b91c1c", 1.5);
        s.line(x + 8, y - 11, x + 8, y + 11, "#b91c1c", 1.6);
        s.path("M " + std::to_string(x + 4) + " " + std::to_string(y - 16) +
               " l 8 -8 m -1 8 l 1 -8 l -8 1", "#b91c1c", 1.2);
    } else {
        s.poly(std::to_string(x + 10) + "," + std::to_string(y - 10) + " " +
               std::to_string(x + 10) + "," + std::to_string(y + 10) + " " +
               std::to_string(x - 8) + "," + std::to_string(y),
               "#fef2f2", "#b91c1c", 1.5);
        s.line(x - 8, y - 11, x - 8, y + 11, "#b91c1c", 1.6);
        s.path("M " + std::to_string(x - 4) + " " + std::to_string(y - 16) +
               " l -8 -8 m 1 8 l -1 -8 l 8 1", "#b91c1c", 1.2);
    }
    s.text(x, y + 24, "LED", 10, "#b91c1c", "middle");
}

void draw_diode(Svg& s, double x, double y, const std::string& label) {
    // 阴极在上（续流二极管跨接蜂鸣器）
    s.poly(std::to_string(x) + "," + std::to_string(y + 8) + " " +
           std::to_string(x - 8) + "," + std::to_string(y - 4) + " " +
           std::to_string(x + 8) + "," + std::to_string(y - 4),
           "#ecfeff", "#0e7490", 1.4);
    s.line(x - 8, y - 6, x + 8, y - 6, "#0e7490", 1.6);
    if (!label.empty())
        s.text(x + 14, y + 4, label, 9, "#0e7490", "start");
}

void draw_npn(Svg& s, double cx, double cy, const std::string& label) {
    s.circle(cx, cy, 16, "#f8fafc", "#0f172a", 1.5);
    s.line(cx - 8, cy - 10, cx - 8, cy + 10, "#0f172a", 1.8);
    s.line(cx - 28, cy, cx - 8, cy, "#0f172a", 1.5);
    s.line(cx - 8, cy - 5, cx + 10, cy - 14, "#0f172a", 1.5);
    s.line(cx + 10, cy - 14, cx + 10, cy - 26, "#0f172a", 1.5);
    s.line(cx - 8, cy + 5, cx + 10, cy + 14, "#0f172a", 1.5);
    s.line(cx + 10, cy + 14, cx + 10, cy + 26, "#0f172a", 1.5);
    s.poly(std::to_string(cx + 2) + "," + std::to_string(cy + 7) + " " +
           std::to_string(cx + 11) + "," + std::to_string(cy + 15) + " " +
           std::to_string(cx + 4) + "," + std::to_string(cy + 14),
           "#0f172a", "#0f172a", 0.6);
    s.text(cx + 18, cy + 4, label, 10, "#0f172a", "start", "600");
}

void draw_button(Svg& s, double x, double y) {
    s.line(x - 18, y, x - 6, y, "#334155", 1.5);
    s.circle(x - 6, y, 2.6, "#fff", "#334155", 1.2);
    s.circle(x + 6, y, 2.6, "#fff", "#334155", 1.2);
    s.line(x + 6, y, x + 18, y, "#334155", 1.5);
    s.path("M " + std::to_string(x - 6) + " " + std::to_string(y - 3) +
           " L " + std::to_string(x + 6) + " " + std::to_string(y - 10),
           "#334155", 1.5);
    s.line(x, y - 10, x, y - 16, "#334155", 1.3);
    s.rect(x - 6, y - 20, 12, 4, "#cbd5e1", "#334155", 1.1, 1);
    s.text(x, y + 16, "SW", 10, "#334155", "middle");
}

const char* wire_color(size_t i) {
    static const char* cols[] = {
        "#2563eb", "#dc2626", "#059669", "#d97706",
        "#7c3aed", "#0f766e", "#db2777", "#4f46e5"
    };
    return cols[i % 8];
}

std::string make_wiring(const std::vector<Device>& devs, const BoardInfo& board) {
    Svg s;s.width=1000;
    double bottom=78;
    for(const auto& d:devs)bottom+=54+d.pins.size()*34+24;
    s.height=static_cast<int>(bottom+50);
    s.begin("接线图（"+board.name+"）");
    s.text(20,46,"按器件分组：每行一根连接线。各组MCU是同一块主控；橙色端子为外部电源/负载。",11,"#64748b");
    double top=78;size_t color_index=0;
    for(const auto& d:devs) {
        const double height=54+d.pins.size()*34;
        s.os<<"<g data-device=\""<<xml_esc(d.id)<<"\"><title>"<<xml_esc(d.pins.empty()?d.title:d.pins.front().name)<<"</title>\n";
        s.rect(36,top,270,height,"#e8f1fb","#185fa5",1.6,8);
        s.text(171,top+22,board.mcu,13,"#185fa5","middle","700");
        s.text(171,top+38,"MCU / 公共电源 / 外接端子",10,"#64748b","middle");
        s.rect(650,top,314,height,"#ffffff","#334155",1.6,8);
        s.text(807,top+24,d.title,13,"#0f172a","middle","700");
        for(size_t n=0;n<d.pins.size();++n) {
            const auto& p=d.pins[n];const double y=top+62+n*34;
            const bool external=p.type=="external";
            const auto color=external?"#b45309":wire_color(color_index++);
            if(external)s.rect(44,y-12,250,25,"#fff7ed","#b45309",1,4);
            s.text(282,y+4,(external?"外接 ":"")+p.mcu_pin,11,external?"#9a3412":"#0f172a","end","600");
            s.line(294,y,306,y,color);s.pin_dot(306,y,color);
            s.line(306,y,650,y,color,1.8);s.pin_dot(650,y,color);
            s.text(478,y-7,p.mcu_pin+" → "+p.device_pin,10,color,"middle","600");
            s.line(650,y,667,y,color);s.text(680,y+4,p.device_pin,11,"#334155","start","600");
        }
        s.os<<"</g>\n";top+=height+24;
    }
    bool motor=false;for(const auto& d:devs)if(contains_ci(d.id,"tb6612"))motor=true;
    s.footer_note(motor?"GND共地；VM_EXT按电机额定电压独立供电；MOTOR_A1/A2和MOTOR_B1/B2分别为电机两端。":"各分组是同一块主控；GND共地。信号经限流电阻/外部驱动级的连接见电路图。");
    s.end();return s.str();
}


void mcu_port(Svg& s, double x, double y, const std::string& pin) {
    s.rect(x - 52, y - 14, 52, 28, "#e8f1fb", "#185fa5", 1.4, 4);
    s.text(x - 26, y + 4, pin.empty() ? "GPIO" : pin, 10, "#185fa5", "middle", "700");
}

std::string make_circuit(const std::vector<Device>& devs, const BoardInfo& board) {
    Svg s;
    const int cols=std::min(3,std::max(1,static_cast<int>(devs.size()))), cell_w=320;
    int cell_h=500;
    for(const auto& d:devs)cell_h=std::max(cell_h,200+static_cast<int>(d.pins.size())*34);
    const int rows=(static_cast<int>(devs.size())+cols-1)/cols;
    s.width=std::max(720,40+cols*cell_w);s.height=80+rows*cell_h;
    s.begin("电路图（"+board.name+"）");
    s.text(20,46,"信号按最终源码；未知器件绘制完整模块接口。供电/驱动级按标注的参考方案核对。",11,"#64748b");
    for(size_t i=0;i<devs.size();++i) {
        const auto& d=devs[i];
        const double x=(s.width-cols*cell_w)/2.0+(i%cols)*cell_w,y=62+(i/cols)*cell_h;
        s.os<<"<g transform=\"translate("<<x<<" "<<y<<")\">\n";
        s.text(160,18,d.title,13,"#0f172a","middle","700");
        const auto* sig=signal_pin(d);
        const auto pin=sig?sig->mcu_pin:"GPIO";
        const auto supply=d.voltage.empty()?board.voltage:d.voltage;
        const double ground=cell_h-65;
        if(d.kind==DevKind::Led) {
            const bool low=led_active_low(d);
            if(low){draw_vcc_flag(s,160,40,"VCC "+supply);s.line(160,40,160,130,"#b45309");}
            else {mcu_port(s,76,100,pin);s.line(76,100,160,100,"#2563eb");s.line(160,100,160,130,"#334155");}
            s.rect(150,130,20,40,"#fff7ed","#334155",1.4,2);
            s.text(184,155,"220Ω~1k",10,"#9a3412");
            s.line(160,170,160,210,"#334155");
            s.poly("150,210 170,210 160,230","#fee2e2","#b91c1c",1.5);
            s.line(149,232,171,232,"#b91c1c",1.6);
            s.text(184,225,"LED",11,"#b91c1c");
            s.line(160,234,160,300,"#334155");
            if(low){mcu_port(s,76,300,pin);s.line(76,300,160,300,"#2563eb");}
            else {s.line(160,300,160,ground,"#111827");draw_gnd(s,160,ground);}
            s.text(160,360,low?"低电平点亮；K接GPIO":"高电平点亮；A经限流电阻接GPIO",10,"#64748b","middle");
        } else if(d.kind==DevKind::Button) {
            const bool up=button_pull(d)==Pull::Up;
            draw_vcc_flag(s,160,40,"VCC "+supply);
            mcu_port(s,76,250,pin);s.line(76,250,160,250,"#2563eb");s.pin_dot(160,250,"#334155");
            if(up) {
                s.line(160,40,160,130,"#b45309");s.rect(150,130,20,40,"#fff7ed","#334155",1.4,2);
                s.line(160,170,160,312,"#334155");
                s.os<<"<g transform=\"rotate(90 160 330)\">";draw_button(s,160,330);s.os<<"</g>";
                s.line(160,348,160,380,"#111827");
            } else {
                s.line(160,40,160,142,"#b45309");
                s.os<<"<g transform=\"rotate(90 160 160)\">";draw_button(s,160,160);s.os<<"</g>";
                s.line(160,178,160,300,"#334155");s.rect(150,300,20,40,"#fff7ed","#334155",1.4,2);
                s.line(160,340,160,380,"#111827");
            }
            draw_gnd(s,160,380);s.text(192,up?155:325,up?"10k 上拉":"10k 下拉",10,"#9a3412");
            s.text(160,420,up?"按下低电平":"按下高电平",10,"#64748b","middle");
        } else if(d.kind==DevKind::Dht11) {
            s.rect(100,170,140,90,"#ffffff","#334155",1.5,6);
            s.text(170,196,"DHT11",13,"#0f172a","middle","700");
            s.text(145,184,"VCC",9,"#9a3412");s.text(106,224,"DATA",10,"#334155");s.text(218,250,"GND",9,"#334155","end");
            draw_vcc_flag(s,140,40,"VCC "+supply);s.line(140,40,140,170,"#b45309");
            mcu_port(s,60,220,pin);s.line(60,220,100,220,"#2563eb");
            s.line(80,40,140,40,"#b45309");s.line(80,40,80,110,"#b45309");
            s.rect(70,110,20,40,"#fff7ed","#334155",1.4,2);s.line(80,150,80,220,"#334155");s.pin_dot(80,220,"#334155");
            s.text(100,135,"4.7k~10k 上拉",10,"#9a3412");
            s.line(220,260,220,300,"#111827");draw_gnd(s,220,300);
            s.text(160,330,"模块已带上拉时无需重复添加",10,"#64748b","middle");
        } else if(d.kind==DevKind::Buzzer) {
            mcu_port(s,70,245,pin);draw_resistor(s,70,172,245,"1k 基极电阻");draw_npn(s,200,245,"S8050");
            s.line(210,271,210,310,"#111827");draw_gnd(s,210,310);
            s.line(210,219,210,170,"#334155");s.line(210,170,260,170,"#334155");s.line(260,170,260,145,"#334155");
            s.rect(238,115,44,30,"#fef9c3","#854d0e",1.4,4);s.text(260,134,"蜂鸣器",10,"#854d0e","middle","700");
            draw_vcc_flag(s,260,40,"VCC "+supply);s.line(260,40,260,115,"#b45309");
            s.line(260,85,295,85,"#0e7490");s.line(295,85,295,119,"#0e7490");
            s.poly("295,121 287,133 303,133","#ecfeff","#0e7490",1.4);s.line(287,119,303,119,"#0e7490");
            s.line(295,133,295,170,"#0e7490");s.line(295,170,260,170,"#0e7490");
            s.text(304,110,"K",10,"#0e7490");s.text(160,345,"磁性负载：续流二极管K接正电源",10,"#64748b","middle");
            s.text(160,370,"不可 GPIO 直驱；基极串1k为参考",10,"#64748b","middle");
        } else {
            const double height=44+d.pins.size()*34;
            s.rect(112,65,192,height,"#ffffff","#334155",1.5,6);
            s.text(208,87,d.title,12,"#0f172a","middle","700");
            for(size_t n=0;n<d.pins.size();++n) {
                const auto& p=d.pins[n];const double py=105+n*34;
                mcu_port(s,80,py,p.mcu_pin);
                const auto color=is_power_name(p.mcu_pin)||p.type=="power"?"#b45309":"#2563eb";
                s.line(80,py,112,py,color);s.pin_dot(112,py,color);
                s.text(124,py+4,p.device_pin,11,"#334155","start","600");
            }
            s.text(160,height+100,"按模块端子名连接；核对实际丝印",10,"#64748b","middle");
        }
        s.os<<"</g>\n";
    }
    s.footer_note("同名网络相连；信号/供电取自连接清单。模块内部电路不作虚构；参考元件参数需按实际负载核对。");
    s.end();return s.str();
}

} // namespace

json resolve_hardware_connections(const json& proposed, const json& codefiles,
                                  const json& board, const json& spec) {
    json observed=json::array(), warnings=json::array();
    std::map<std::string,std::string> units;
    if (codefiles.is_array()) for (const auto& file:codefiles) {
        if (!file.is_object() || !file.contains("content") || !file["content"].is_string()) continue;
        const auto path=file.value("name",file.value("path",std::string()));
        if (!std::regex_search(path,std::regex("\\.(c|h|cpp|hpp|ino)$",std::regex::icase)) ||
            path.rfind("Libraries/",0)==0 || path.find("/vendor/")!=std::string::npos) continue;
        units[path]=code_tokens(file["content"].get<std::string>());
    }
    const std::regex define(R"((?:^|\n)[ \t]*#[ \t]*define[ \t]+([A-Za-z_]\w*)[ \t]+([^\n]+))");
    std::map<std::string,std::set<std::string>> definitions;
    for (const auto& unit:units)
        for (std::sregex_iterator it(unit.second.begin(),unit.second.end(),define),end;it!=end;++it)
            definitions[(*it)[1].str()].insert((*it)[2].str());
    std::map<std::string,std::string> shared;
    for (const auto& item:definitions) if(item.second.size()==1)shared[item.first]=*item.second.begin();
    auto warn=[&](const std::string& message) {
        if(std::find(warnings.begin(),warnings.end(),json(message))==warnings.end())warnings.push_back(message);
    };
    const auto voltage=read_board(board).voltage;
    auto text=[](const json& j,const char* key,const std::string& fallback=std::string()) {
        return j.contains(key) && j[key].is_string()?j[key].get<std::string>():fallback;
    };
    // A non-ground power terminal must not be reported as 0V; the plan may leave it blank/0.
    auto sane_voltage=[&](const std::string& terminal, std::string v) {
        const std::string t=lower_copy(terminal);
        const std::string lv=lower_copy(v);
        if(t.find("gnd")!=std::string::npos || t=="vss" || t=="ground") return std::string("0V");
        if(lv=="0v" || lv=="0" || lv.empty()) return voltage;
        return v;
    };
    // Classify a power terminal by meaning so "VCC（红）" and "VCC" / "GND（棕/黑）" and "GND" are treated as the same terminal.
    auto terminal_class=[](const std::string& t) {
        const std::string l=lower_copy(t);
        if(l.find("gnd")!=std::string::npos || l.find("vss")!=std::string::npos ||
           l.find("ground")!=std::string::npos || l.find("地")!=std::string::npos) return std::string("gnd");
        if(l.find("vcc")!=std::string::npos || l.find("vdd")!=std::string::npos ||
           l.find("3v3")!=std::string::npos || l.find("3.3v")!=std::string::npos ||
           l.find("5v")!=std::string::npos || l.find("vin")!=std::string::npos ||
           l.find("com")!=std::string::npos || l.find("vm")!=std::string::npos) return std::string("vcc");
        return std::string();
    };
    for (const auto& unit:units) {
        if (std::regex_search(unit.first,std::regex("\\.(h|hpp)$",std::regex::icase)))continue;
        auto macros=shared;
        for (std::sregex_iterator it(unit.second.begin(),unit.second.end(),define),end;it!=end;++it)
            if(definitions[(*it)[1].str()].size()==1)macros[(*it)[1].str()]=(*it)[2].str();
        const std::regex constant(R"(\b(?:const\s+)?(?:uint8_t|uint16_t|int|byte)\s+([A-Za-z_]\w*)\s*=\s*([0-9]+|[DA][0-9]+)\s*;)");
        for(std::sregex_iterator it(unit.second.begin(),unit.second.end(),constant),end;it!=end;++it)
            macros[(*it)[1].str()]=(*it)[2].str();
        macros["LED_BUILTIN"]="13";
        auto expand=[&](std::string value) {
            const std::regex token(R"(\b[A-Za-z_]\w*\b)");
            for(int pass=0;pass<8;++pass) {
                std::string next;size_t endpos=0;
                for(std::sregex_iterator it(value.begin(),value.end(),token),end;it!=end;++it) {
                    next+=value.substr(endpos,it->position()-endpos);
                    const auto found=macros.find(it->str());
                    next+=found==macros.end()?it->str():found->second;
                    endpos=it->position()+it->length();
                }
                next+=value.substr(endpos);
                if(next==value)break;
                if(next.size()>32768)return std::string();
                value=std::move(next);
            }
            return value;
        };
        auto add=[&](const std::string& pin,const std::string& expression,const std::string& mode) {
            std::string base=unit.first.substr(unit.first.find_last_of('/')==std::string::npos?0:unit.first.find_last_of('/')+1);
            base=lower_copy(base.substr(0,base.find_last_of('.')));
            std::string name=base, role, type="digital";
            const std::regex signal(R"((?:^|_)(SCL|SDA|AIN[12]|BIN[12]|PWMA|PWMB|STBY|TX|RX|MOSI|MISO|SCK|CS|DC|RST|RESET|DATA|DQ)(?:_|$))");
            const std::regex token(R"(\b[A-Za-z_]\w*\b)");
            for(std::sregex_iterator it(expression.begin(),expression.end(),token),end;it!=end;++it) {
                const auto resolved=expand(it->str());
                std::smatch found;
                if (std::regex_search(resolved,found,std::regex(R"(GPIO_(?:Pin|PIN)_([0-9]+)\b)")) &&
                    pin.size()>2 && found[1].str()!=pin.substr(2))continue;
                const auto label=upper_copy(it->str());
                if(std::regex_search(label,found,signal)) {role=found[1].str();break;}
            }
            if (base.find("beep")!=std::string::npos || base.find("buzzer")!=std::string::npos) {
                name="buzzer";role="SIG";
                if(unit.second.find("TIM_OC")!=std::string::npos || unit.second.find("tone(")!=std::string::npos)type="pwm";
            } else if(base.find("dht")!=std::string::npos) {name=base.find("22")!=std::string::npos?"DHT22":"DHT11";role="DATA";}
            else if(base.find("oled")!=std::string::npos || base.find("ssd1306")!=std::string::npos) {name="OLED";}
            else if(is_led_name(base)) {name="LED";role=pin=="PC13"?"K":"A";}
            else if(base.find("tb6612")!=std::string::npos)name="TB6612FNG";
            else if(base.find("i2c")!=std::string::npos) {
                type="i2c";
                if(spec.contains("required_devices") && spec["required_devices"].is_array() && spec["required_devices"].size()==1 && spec["required_devices"][0].is_string())
                    name=spec["required_devices"][0].get<std::string>();
            }
            std::smatch serial;
            if ((base.find("uart")!=std::string::npos || base.find("usart")!=std::string::npos || base=="app" || base=="main") &&
                std::regex_search(unit.second,serial,std::regex(R"(\b(?:USART|UART)[1-6]\b)")) &&
                (mode.find("AF_PP")!=std::string::npos || mode.find("IN_FLOATING")!=std::string::npos || mode.find("IPU")!=std::string::npos)) {
                name=serial.str();type="uart";
                role=mode.find("AF_PP")!=std::string::npos?"RX":"TX"; // peer-side label
            } else if(type!="uart") {
                if(role=="TX")role="RX";else if(role=="RX")role="TX";
            }
            if(mode.find("AIN")!=std::string::npos || mode.find("ANALOG")!=std::string::npos) {
                type="analog";name="模拟信号源_"+pin;role="OUT";
            }
            if(role.empty())role="SIG_"+pin;
            for(const auto& old:observed)if(old["name"]==name && old["pin"]==pin && old["device_pin"]==role)return;
            std::string desc="源码 GPIO 初始化："+unit.first;
            if(name=="buzzer")desc+="；经外部驱动级，不直接连接负载";
            if(name=="LED" && pin=="PC13")desc+="；Blue Pill板载LED假设，低电平点亮";
            json row={{ "name",name},{"pin",pin},{"device_pin",role},{"type",type},
                {"voltage",voltage},{"load",name=="buzzer"?"high":"low"},{"desc",desc},{"source","code"}};
            if(name=="LED" && pin=="PC13") row["active_low"]=true;
            observed.push_back(std::move(row));
        };
        struct Config {std::string pin,mode;};
        std::map<std::string,Config> variables;
        size_t scanned=0;int scope_depth=0;
        const std::regex actions(R"((\b[A-Za-z_]\w*)\.(GPIO_Pin|GPIO_Mode|Pin|Mode)\s*=\s*([^;]+);|(?:HAL_)?GPIO_Init\s*\(([^,;]+),\s*&\s*([A-Za-z_]\w*)\s*\))");
        for(std::sregex_iterator it(unit.second.begin(),unit.second.end(),actions),end;it!=end;++it) {
            for(size_t pos=scanned;pos<static_cast<size_t>(it->position());++pos) {
                if(unit.second[pos]=='{')++scope_depth;
                else if(unit.second[pos]=='}' && scope_depth>0 && --scope_depth==0)variables.clear();
            }
            scanned=it->position()+it->length();
            if((*it)[1].matched) {
                auto& config=variables[(*it)[1].str()];
                if((*it)[2].str().find("Pin")!=std::string::npos)config.pin=(*it)[3].str();else config.mode=expand((*it)[3].str());
                continue;
            }
            const auto port=expand((*it)[4].str());
            const auto config=variables.find((*it)[5].str());
            std::smatch pm;
            if(config==variables.end() || !std::regex_match(port,pm,std::regex(R"(\s*\(*\s*GPIO([A-G])\s*\)*\s*)")))continue;
            const auto mask=expand(config->second.pin);
            if(mask.find_first_of("~^")!=std::string::npos) {warn("跳过取反或异或 GPIO 掩码，需人工确认："+unit.first);continue;}
            const std::regex pin(R"(\bGPIO_(?:Pin|PIN)_([0-9]+)\b)");
            for(std::sregex_iterator pi(mask.begin(),mask.end(),pin),pe;pi!=pe;++pi) {
                if(std::stoi((*pi)[1].str())>15)continue;
                add("P"+pm[1].str()+(*pi)[1].str(),config->second.pin,config->second.mode);
            }
        }
        const std::regex pinmode(R"(\bpinMode\s*\(\s*([^,;]+),\s*([A-Za-z_]\w*)\s*\))");
        for(std::sregex_iterator it(unit.second.begin(),unit.second.end(),pinmode),end;it!=end;++it) {
            const auto pin=expand((*it)[1].str());std::smatch pm;
            if(std::regex_match(pin,pm,std::regex(R"(\s*(?:\(\s*)?([0-9]{1,2}|[DA][0-9]{1,2})(?:\s*\))?\s*)"))) {
                auto value=pm[1].str();if(std::isdigit(static_cast<unsigned char>(value[0])))
                    value=(contains_ci(read_board(board).mcu,"esp32")?"GPIO":"D")+value;
                add(value,(*it)[1].str(),(*it)[2].str());
            }
        }
        // Helper-style pin configuration: e.g. KEY_INC_GPIO_PORT=GPIOB + KEY_INC_GPIO_PIN=GPIO_Pin_12 passed to Key_ConfigPin().
        for (const auto& kv : definitions) {
            const std::string& port_macro=kv.first;
            if (port_macro.size()<=5 || port_macro.compare(port_macro.size()-5,5,"_PORT")!=0) continue;
            const std::string pin_macro=port_macro.substr(0,port_macro.size()-5)+"_PIN";
            const auto pit=definitions.find(pin_macro);
            if (pit==definitions.end() || kv.second.size()!=1 || pit->second.size()!=1) continue;
            const std::string port_expr=expand(*kv.second.begin());
            const std::string pin_expr=expand(*pit->second.begin());
            std::smatch pm, nm;
            if (!std::regex_match(port_expr,pm,std::regex(R"(\s*GPIO([A-G])\s*)"))) continue;
            const std::regex pin_re(R"(\bGPIO_(?:Pin|PIN)_([0-9]+)\b)");
            if (!std::regex_search(pin_expr,nm,pin_re)) continue;
            const int num=std::stoi(nm[1].str());
            if (num<0 || num>15) continue;
            if (unit.second.find(port_macro)==std::string::npos || unit.second.find(pin_macro)==std::string::npos) continue;
            add("P"+pm[1].str()+std::to_string(num), pin_macro, "");
        }
    }
    auto name_alias=[](const std::string& a,const std::string& b) {
        auto norm=[](const std::string& s) {
            std::string out;
            for (char c : s) if (std::isalnum(static_cast<unsigned char>(c))) out+=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return out;
        };
        const std::string na=norm(a), nb=norm(b);
        if (na.empty() || nb.empty()) return false;
        if (na==nb) return true;
        const std::string& shorter=na.size()<nb.size()?na:nb;
        const std::string& longer=na.size()<nb.size()?nb:na;
        return shorter.size()>=4 && longer.rfind(shorter,0)==0;
    };
    // I2C devices can share the same bus pins (e.g. MPU6050 + SSD1306 on PB6/PB7).
    // Record which device names the plan expects on each pin/role so a shared pin does not overwrite the first device.
    std::map<std::string,std::set<std::string>> planned_bus_names;
    if(proposed.is_array()) for(const auto& item:proposed) {
        if(!item.is_object())continue;
        const std::string it_type=lower_copy(text(item,"type"));
        if(it_type!="i2c")continue;
        const auto it_pin=upper_copy(text(item,"pin")), it_role=upper_copy(text(item,"device_pin"));
        planned_bus_names[it_pin+"|"+it_role].insert(lower_copy(text(item,"name")));
    }
    json assigns=observed;
    if(proposed.is_array())for(const auto& item:proposed) {
        if(!item.is_object())continue;
        const auto pin=upper_copy(text(item,"pin")), name=text(item,"name"), role=text(item,"device_pin");
        if(name.empty() || role.empty() || !std::regex_match(pin,std::regex(R"(P[A-G](?:1[0-5]|[0-9])|[DA][0-9]{1,2}|GPIO[0-9]{1,2}|3\.3V|3V3|5V|GND|VCC|VM_EXT|MOTOR_[AB][12])")))continue;
        const bool bus_item=lower_copy(text(item,"type"))=="i2c";
        bool already=false;
        for(const auto& actual:assigns)
            if(lower_copy(text(actual,"name"))==lower_copy(name) && text(actual,"pin")==pin &&
               lower_copy(text(actual,"device_pin"))==lower_copy(role)) { already=true; break; }
        if(already)continue;
        bool conflict=false, matched=false, shared_bus=false;
        for(auto& actual:assigns) {
            const bool same_device=lower_copy(text(actual,"name"))==lower_copy(name);
            if(same_device && text(actual,"device_pin")==role && text(actual,"pin")!=pin) {
                warn(name+" "+role+"规划引脚"+pin+"与源码"+text(actual,"pin")+"不一致，图纸采用源码引脚");conflict=true;break;
            }
            const bool role_matches = lower_copy(text(actual,"device_pin"))==lower_copy(role);
            if (text(actual,"pin")==pin && role_matches && !same_device && bus_item) {
                const auto pn=planned_bus_names.find(pin+"|"+upper_copy(role));
                if (pn!=planned_bus_names.end() && pn->second.count(lower_copy(text(actual,"name")))) {
                    shared_bus=true; continue;  // keep the other bus device and add this one as a separate row
                }
            }
            const bool analog_pair = text(actual,"type")=="analog" && text(item,"type")=="analog";
            if(text(actual,"pin")==pin && analog_pair && !same_device) {
                // ADC/analog source: the plan gives the source a descriptive name; keep the code-derived terminal.
                actual["name"]=name;
                actual["desc"]=text(item,"desc",text(actual,"desc"));
                actual["voltage"]=sane_voltage(pin,text(item,"voltage",voltage));
                matched=true;break;
            }
            if(text(actual,"pin")==pin && (same_device || role_matches || text(actual,"device_pin").rfind("SIG_",0)==0)) {
                const std::string observed_name=lower_copy(text(actual,"name"));
                const std::string proposed_name=lower_copy(name);
                // Keep the code-derived device name when the plan only appends a signal suffix to a peripheral instance name
                // (USART1 vs USART1_TX); filename-derived generic names (key vs KEY_INC) should adopt the plan's device name.
                const bool interface_instance=std::regex_match(observed_name,std::regex("(?:usart|uart|i2c|spi|tim|timer|adc)[0-9]*"));
                const bool suffix_only=!same_device && interface_instance && proposed_name.rfind(observed_name+"_",0)==0;
                if(same_device || !suffix_only) actual["name"]=name;
                actual["device_pin"]=role;
                actual["desc"]=text(item,"desc",text(actual,"desc"));
                actual["voltage"]=sane_voltage(pin,text(item,"voltage",voltage));
                actual["type"]=text(item,"type",text(actual,"type"));
                if(item.contains("active_low")) actual["active_low"]=item["active_low"];
                matched=true;break;
            }
        }
        if(conflict || matched)continue;
        if(shared_bus || observed.empty() || is_power_name(pin) || pin=="VM_EXT" || pin.rfind("MOTOR_",0)==0) {
            std::string row_name=name;
            if (!shared_bus && (is_power_name(pin) || pin=="VM_EXT" || pin.rfind("MOTOR_",0)==0)) {
                // Power rows of the same device sometimes use a different spelling (OLED vs OLED_SSD1306).
                for (const auto& actual:assigns) {
                    const std::string an=text(actual,"name");
                    if (an!=name && name_alias(an,name)) { row_name=an; break; }
                }
            }
            auto value=item;value["name"]=row_name;value["pin"]=pin;value["source"]="assigned";
            if(!value.contains("type") || !value["type"].is_string())value["type"]="digital";
            if(!value.contains("desc") || !value["desc"].is_string())value["desc"]="已分配连接";
            if(!value.contains("voltage") || !value["voltage"].is_string())value["voltage"]=voltage;
            else value["voltage"]=sane_voltage(pin, value["voltage"].get<std::string>());
            assigns.push_back(value);
        } else warn("规划连接未在静态 GPIO 初始化中确认："+name+" "+role+"="+pin+"，未擅自绘制");
    }
    if(observed.empty() && !assigns.empty() && !units.empty())warn("源码使用库封装或动态初始化；图纸采用已分配连接，需核对驱动内部配置");
    if(assigns.empty())warn("没有可确认的静态引脚；未生成虚构的接线图，请提供明确引脚或静态GPIO配置");
    for(auto& row:assigns) if(row.is_object()) normalize_led_assign(row);
    const auto devices=collect_devices(assigns,read_board(board));
    for(const auto& device:devices)for(const auto& pin:device.pins) {
        bool found=false;
        for(const auto& item:assigns) {
            if(text(item,"name")!=pin.name) continue;
            if(text(item,"device_pin")==pin.device_pin && text(item,"pin")==pin.mcu_pin) { found=true; break; }
            // Do not append a conflicting reference row when this device already has the same power terminal (VCC/GND).
            if(text(item,"type")=="power" && pin.type=="power") {
                const std::string have_pin_class=terminal_class(text(item,"device_pin"));
                if(!have_pin_class.empty() && have_pin_class==terminal_class(pin.device_pin)) { found=true; break; }
            }
        }
        if(!found)assigns.push_back({{"name",pin.name},{"pin",pin.mcu_pin},{"device_pin",pin.device_pin},
            {"type",pin.type},{"voltage",sane_voltage(pin.mcu_pin,pin.voltage)},{"load","low"},{"desc",pin.desc+"（参考连接，核对模块额定值）"},{"source","reference"}});
    }
    return {{"assigns",assigns},{"warnings",warnings},{"source",observed.empty()?"assigned":"code"}};
}

std::string generate_wiring_svg(const json& assigns, const json& board, const json& /*spec*/) {
    BoardInfo b = read_board(board);
    auto devs = collect_devices(assigns, b);
    if (devs.empty()) return {};
    return make_wiring(devs, b);
}

std::string generate_circuit_svg(const json& assigns, const json& board, const json& /*spec*/) {
    BoardInfo b = read_board(board);
    auto devs = collect_devices(assigns, b);
    if (devs.empty()) return {};
    return make_circuit(devs, b);
}

std::pair<std::string, std::string> generate_diagrams(const json& assigns,
                                                      const json& board,
                                                      const json& spec) {
    if (!assigns.is_array() || assigns.empty())
        return {{}, {}};
    return {generate_wiring_svg(assigns, board, spec),
            generate_circuit_svg(assigns, board, spec)};
}

} // namespace mwb
