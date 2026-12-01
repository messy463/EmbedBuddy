#include "diagram.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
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

enum class DevKind { Led, Button, Dht11, Buzzer, Uart, Pwm, Generic };

struct PinConn {
    std::string name;
    std::string mcu_pin;
    std::string device_pin;
    std::string desc;
    std::string voltage;
    std::string type;
};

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

DevKind classify(const PinConn& p) {
    std::string n = lower_copy(p.name);
    std::string t = lower_copy(p.type);
    std::string d = lower_copy(p.desc);
    if (n.find("dht") != std::string::npos) return DevKind::Dht11;
    if (n.find("buzzer") != std::string::npos || d.find("蜂鸣") != std::string::npos)
        return DevKind::Buzzer;
    if (n.find("led") != std::string::npos) return DevKind::Led;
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
    case DevKind::Led:    return "LED";
    case DevKind::Button: return "按键";
    case DevKind::Dht11:  return "DHT11";
    case DevKind::Buzzer: return "蜂鸣器";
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

std::vector<Device> collect_devices(const json& assigns, const BoardInfo& board) {
    std::vector<Device> devs;
    std::map<std::string, size_t> index;
    if (!assigns.is_array()) return devs;
    for (const auto& a : assigns) {
        if (!a.is_object()) continue;
        PinConn p;
        p.name = a.value("name", std::string("?"));
        p.mcu_pin = a.value("pin", std::string(""));
        p.device_pin = a.value("device_pin", std::string("-"));
        p.desc = a.value("desc", std::string(""));
        p.voltage = a.value("voltage", board.voltage);
        p.type = a.value("type", std::string(""));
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
            p.name = d.title;
            p.mcu_pin = mcu;
            p.device_pin = dp;
            p.desc = (dp == "GND") ? "电源地"
                                   : ("电源 " + d.voltage);
            p.voltage = d.voltage;
            p.type = "power";
            d.pins.push_back(p);
        };
        if (d.kind == DevKind::Uart) {
            if (!has_gnd) add_pwr("GND", "GND");
        } else {
            if (!has_vcc) add_pwr("VCC", d.voltage.empty() ? board.voltage : d.voltage);
            if (!has_gnd) add_pwr("GND", "GND");
        }
    }
    return devs;
}

bool led_active_low(const Device& d) {
    for (const auto& p : d.pins)
        if (contains_ci(p.desc, "低电平点亮") ||
            contains_ci(p.desc, "低电平有效"))
            return true;
    return false;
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
    Svg s;
    std::vector<std::string> mcu_pins;
    auto add_mcu = [&](const std::string& lab) {
        if (lab.empty()) return;
        if (std::find(mcu_pins.begin(), mcu_pins.end(), lab) == mcu_pins.end())
            mcu_pins.push_back(lab);
    };
    std::string vcc = board.voltage.empty() ? "3.3V" : board.voltage;
    add_mcu(vcc);
    for (const auto& d : devs)
        for (const auto& p : d.pins)
            if (!is_power_name(p.mcu_pin) && p.type != "power")
                add_mcu(p.mcu_pin);
    add_mcu("GND");

    int pin_n = (int)mcu_pins.size();
    double mcu_x = 36, mcu_y = 62, mcu_w = 270;
    double mcu_h = std::max(220.0, 56.0 + pin_n * 26.0);

    struct DevBox {
        const Device* dev;
        double x, y, w, h;
        std::vector<double> pin_y;
    };
    std::vector<DevBox> boxes;
    double dev_x = 640;
    double dev_y = 62;
    double max_bottom = mcu_y + mcu_h;
    for (const auto& d : devs) {
        DevBox b;
        b.dev = &d;
        b.x = dev_x;
        b.y = dev_y;
        b.w = 250;
        b.h = std::max(78.0, 44.0 + (double)d.pins.size() * 24.0);
        boxes.push_back(b);
        dev_y += b.h + 22;
        max_bottom = std::max(max_bottom, b.y + b.h);
    }

    s.width = 960;
    s.height = (int)std::ceil(max_bottom + 56);
    s.begin("接线图（" + board.name + "）");
    s.text(20, 46, "板卡模块 — " + board.mcu +
                       "    导线连接 MCU 引脚与器件引脚",
           11, "#6b7280");

    s.rect(mcu_x, mcu_y, mcu_w, mcu_h, "#e8f1fb", "#185fa5", 2.0, 10);
    s.text(mcu_x + mcu_w / 2, mcu_y + 22, board.name, 14, "#185fa5", "middle", "700");
    s.text(mcu_x + mcu_w / 2, mcu_y + 40, board.mcu, 11, "#3b5b7a", "middle");

    std::map<std::string, double> mcu_py;
    for (int i = 0; i < pin_n; ++i) {
        double y = mcu_y + 58 + i * 26;
        mcu_py[mcu_pins[i]] = y;
        s.line(mcu_x + mcu_w - 18, y, mcu_x + mcu_w, y, "#185fa5", 1.6);
        s.pin_dot(mcu_x + mcu_w, y, "#185fa5");
        s.text(mcu_x + mcu_w - 24, y + 4, mcu_pins[i], 11, "#0f172a", "end", "600");
    }

    for (auto& b : boxes) {
        s.rect(b.x, b.y, b.w, b.h, "#ffffff", "#334155", 1.6, 8);
        s.text(b.x + b.w / 2, b.y + 18, b.dev->title, 13, "#0f172a", "middle", "700");
        b.pin_y.resize(b.dev->pins.size());
        for (size_t i = 0; i < b.dev->pins.size(); ++i) {
            const auto& p = b.dev->pins[i];
            double y = b.y + 40 + i * 24;
            b.pin_y[i] = y;
            s.line(b.x, y, b.x + 16, y, "#334155", 1.5);
            s.pin_dot(b.x, y, "#334155");
            std::string lab = p.device_pin;
            if (lab == "-" || lab.empty()) lab = p.name;
            s.text(b.x + 22, y + 4, lab, 11, "#0f172a", "start", "600");
        }
    }

    size_t wi = 0;
    for (const auto& b : boxes) {
        for (size_t i = 0; i < b.dev->pins.size(); ++i) {
            const auto& p = b.dev->pins[i];
            if (p.mcu_pin.empty()) continue;
            auto mit = mcu_py.find(p.mcu_pin);
            if (mit == mcu_py.end()) continue;
            double x1 = mcu_x + mcu_w, y1 = mit->second;
            double x2 = b.x, y2 = b.pin_y[i];
            const char* col = wire_color(wi++);
            double c1x = x1 + (x2 - x1) * 0.4;
            double c2x = x1 + (x2 - x1) * 0.6;
            std::ostringstream dth;
            dth << "M " << x1 << " " << y1 << " C " << c1x << " " << y1 << " "
                << c2x << " " << y2 << " " << x2 << " " << y2;
            s.path(dth.str(), col, 1.7);
            double mx = (x1 + x2) / 2.0;
            double my = (y1 + y2) / 2.0 - 6;
            std::string lab = p.name + "  " + p.mcu_pin + " — " + p.device_pin;
            s.text(mx, my, lab, 10, col, "middle", "600");
            if (!p.desc.empty())
                s.text(mx, my + 13, p.desc, 9, "#6b7280", "middle");
        }
    }

    s.footer_note("由已分配引脚 assigns 绘制；标签含 name / pin / device_pin / desc。无专用丝印时使用通用 MCU 框图。");
    s.end();
    return s.str();
}


void mcu_port(Svg& s, double x, double y, const std::string& pin) {
    s.rect(x - 52, y - 14, 52, 28, "#e8f1fb", "#185fa5", 1.4, 4);
    s.text(x - 26, y + 4, pin.empty() ? "GPIO" : pin, 10, "#185fa5", "middle", "700");
}

std::string make_circuit(const std::vector<Device>& devs, const BoardInfo& board) {
    const int col_w = 300;
    int cols = std::max(1, (int)devs.size());
    Svg s;
    s.width = std::max(720, 40 + cols * col_w);
    s.height = 520;
    std::string vcc = board.voltage.empty() ? "3.3V" : board.voltage;
    s.begin("电路图（" + board.name + "）");
    s.text(20, 46, "仅根据已分配引脚与已知约束绘制，不发明未约定电路",
           11, "#6b7280");

    double rail_y = 70;
    double gnd_y = 455;
    s.line(24, rail_y, s.width - 24, rail_y, "#b45309", 2.0);
    s.text(24, rail_y - 8, "VCC " + vcc, 11, "#b45309", "start", "700");
    s.line(24, gnd_y, s.width - 24, gnd_y, "#111827", 2.0);
    s.text(24, gnd_y + 16, "GND", 11, "#111827", "start", "700");

    for (int i = 0; i < (int)devs.size(); ++i) {
        const Device& d = devs[i];
        double cx = 40.0 + i * col_w + col_w / 2.0;
        double left = 40.0 + i * col_w;
        s.text(cx, 88, d.title, 13, "#0f172a", "middle", "700");
        const PinConn* sig = signal_pin(d);

        if (d.kind == DevKind::Led) {
            bool active_low = led_active_low(d);
            std::string pin = sig ? sig->mcu_pin : "GPIO";
            if (active_low) {
                // VCC -- R -- LED -- MCU  (低电平点亮)
                draw_vcc_flag(s, cx, rail_y - 2, vcc);
                s.line(cx, rail_y + 10, cx, 150, "#334155", 1.5);
                s.rect(cx - 10, 150, 20, 40, "#fff7ed", "#334155", 1.4, 2);
                s.text(cx + 16, 174, "220Ω~1k", 10, "#9a3412", "start");
                s.line(cx, 190, cx, 215, "#334155", 1.5);
                draw_led_symbol(s, cx, 230, false); // cathode toward MCU (down)
                s.line(cx, 245, cx, 310, "#334155", 1.5);
                mcu_port(s, cx + 26, 330, pin);
                s.line(cx, 310, cx, 316, "#334155", 1.5);
                s.text(cx, 365, "限流电阻：220Ω~1k；低电平点亮",
                       10, "#6b7280", "middle");
            } else {
                mcu_port(s, cx + 26, 140, pin);
                s.line(cx, 154, cx, 180, "#334155", 1.5);
                s.rect(cx - 10, 180, 20, 40, "#fff7ed", "#334155", 1.4, 2);
                s.text(cx + 16, 204, "220Ω~1k", 10, "#9a3412", "start");
                s.line(cx, 220, cx, 245, "#334155", 1.5);
                draw_led_symbol(s, cx, 260, true); // anode up, cathode to GND
                s.line(cx, 275, cx, gnd_y, "#334155", 1.5);
                draw_gnd(s, cx, gnd_y);
                s.text(cx, 365, "限流电阻：220Ω~1k；高电平点亮",
                       10, "#6b7280", "middle");
            }
            (void)left;
        } else if (d.kind == DevKind::Button) {
            Pull pull = button_pull(d);
            std::string pin = sig ? sig->mcu_pin : "GPIO";
            if (pull == Pull::Down) {
                // VCC -- SW -- MCU -- R pulldown -- GND
                draw_vcc_flag(s, cx, rail_y - 2, vcc);
                s.line(cx, rail_y + 10, cx, 150, "#334155", 1.5);
                draw_button(s, cx, 168);
                s.line(cx, 186, cx, 250, "#334155", 1.5);
                mcu_port(s, cx + 26, 268, pin);
                s.line(cx, 282, cx, 310, "#334155", 1.5);
                s.rect(cx - 10, 310, 20, 40, "#fff7ed", "#334155", 1.4, 2);
                s.text(cx + 16, 334, "下拉", 10, "#9a3412", "start");
                s.line(cx, 350, cx, gnd_y, "#334155", 1.5);
                draw_gnd(s, cx, gnd_y);
                s.text(cx, 400, "按键：下拉，按下高电平",
                       10, "#6b7280", "middle");
            } else {
                draw_vcc_flag(s, cx, rail_y - 2, vcc);
                s.line(cx, rail_y + 10, cx, 150, "#334155", 1.5);
                s.rect(cx - 10, 150, 20, 40, "#fff7ed", "#334155", 1.4, 2);
                s.text(cx + 16, 174, "上拉", 10, "#9a3412", "start");
                s.line(cx, 190, cx, 250, "#334155", 1.5);
                mcu_port(s, cx + 26, 268, pin);
                s.line(cx, 282, cx, 320, "#334155", 1.5);
                draw_button(s, cx, 340);
                s.line(cx, 358, cx, gnd_y, "#334155", 1.5);
                draw_gnd(s, cx, gnd_y);
                s.text(cx, 400, "按键：上拉，按下低电平",
                       10, "#6b7280", "middle");
            }
        } else if (d.kind == DevKind::Dht11) {
            std::string pin = sig ? sig->mcu_pin : "GPIO";
            s.rect(cx - 60, 170, 120, 90, "#ffffff", "#334155", 1.6, 6);
            s.text(cx, 198, "DHT11", 14, "#0f172a", "middle", "700");
            s.text(cx, 218, "VCC / DATA / GND", 10, "#6b7280", "middle");
            // VCC
            s.line(cx - 30, rail_y, cx - 30, 170, "#b45309", 1.5);
            s.text(cx - 36, 160, "VCC", 9, "#b45309", "end");
            draw_vcc_flag(s, cx - 30, rail_y - 2, vcc);
            // DATA + pull-up
            s.line(cx, 260, cx, 300, "#334155", 1.5);
            mcu_port(s, cx + 26, 318, pin);
            // pull-up 4.7k~10k from DATA node to VCC
            s.line(cx, 150, cx, rail_y, "#b45309", 1.2);
            s.rect(cx + 40, 118, 20, 40, "#fff7ed", "#334155", 1.4, 2);
            s.line(cx, 138, cx + 40, 138, "#334155", 1.4);
            s.line(cx + 50, 118, cx + 50, rail_y, "#b45309", 1.4);
            s.text(cx + 66, 142, "4.7k~10k 上拉", 10, "#9a3412", "start");
            // GND
            s.line(cx + 30, 260, cx + 30, gnd_y, "#111827", 1.5);
            s.text(cx + 36, 280, "GND", 9, "#374151", "start");
            draw_gnd(s, cx + 30, gnd_y);
            s.text(cx, 400, "DATA 需 4.7k~10k 上拉", 10, "#6b7280", "middle");
        } else if (d.kind == DevKind::Buzzer) {
            std::string pin = sig ? sig->mcu_pin : "GPIO";
            // MCU -- 1k -- base of S8050; emitter GND;
            // VCC -- buzzer -- collector; flyback diode across buzzer
            mcu_port(s, left + 70, 200, pin);
            double bx = cx + 20;
            double by = 250;
            s.line(left + 70, 200, left + 90, 200, "#334155", 1.5);
            s.line(left + 90, 200, left + 90, by, "#334155", 1.5);
            s.line(left + 90, by, bx - 28, by, "#334155", 1.5);
            s.rect(left + 80, 214, 36, 16, "#fff7ed", "#334155", 1.3, 2);
            s.text(left + 98, 226, "1k", 10, "#9a3412", "middle");
            draw_npn(s, bx, by, "S8050");
            // emitter to GND
            s.line(bx + 10, by + 26, bx + 10, gnd_y, "#111827", 1.5);
            draw_gnd(s, bx + 10, gnd_y);
            // collector to buzzer to VCC
            double bz_x = bx + 70;
            s.line(bx + 10, by - 26, bx + 10, 150, "#334155", 1.5);
            s.line(bx + 10, 150, bz_x, 150, "#334155", 1.5);
            s.rect(bz_x - 22, 128, 44, 24, "#fef9c3", "#854d0e", 1.4, 4);
            s.text(bz_x, 144, "蜂鸣器", 10, "#854d0e", "middle", "700");
            s.line(bz_x, 128, bz_x, rail_y, "#b45309", 1.5);
            draw_vcc_flag(s, bz_x, rail_y - 2, vcc);
            // flyback diode across buzzer (cathode at VCC / top)
            s.line(bx + 10, 150, bx + 10, 110, "#0e7490", 1.2);
            s.line(bx + 10, 110, bz_x, 110, "#0e7490", 1.2);
            draw_diode(s, (bx + 10 + bz_x) / 2.0, 110, "续流二极管");
            s.text(cx, 400, "不可 GPIO 直驱；S8050 + 1k 基极电阻 + 续流二极管",
                   10, "#6b7280", "middle");
        } else if (d.kind == DevKind::Uart) {
            const PinConn* rx = uart_role(d, "RX");
            const PinConn* tx = uart_role(d, "TX");
            s.rect(cx - 70, 180, 140, 110, "#ffffff", "#334155", 1.6, 6);
            s.text(cx, 204, d.title, 13, "#0f172a", "middle", "700");
            s.text(cx, 222, "USB-TTL", 10, "#6b7280", "middle");
            if (tx) {
                s.text(cx - 60, 250, "RX", 10, "#334155", "start", "600");
                mcu_port(s, left + 56, 250, tx->mcu_pin);
                s.line(left + 56, 250, cx - 70, 246, "#2563eb", 1.5);
                s.text(cx, 246, "← " + tx->name, 9, "#2563eb", "middle");
            }
            if (rx) {
                s.text(cx - 60, 274, "TX", 10, "#334155", "start", "600");
                mcu_port(s, left + 56, 300, rx->mcu_pin);
                s.line(left + 56, 300, cx - 70, 270, "#059669", 1.5);
                s.text(cx, 292, "← " + rx->name, 9, "#059669", "middle");
            }
            s.line(cx, 290, cx, gnd_y, "#111827", 1.5);
            draw_gnd(s, cx, gnd_y);
        } else if (d.kind == DevKind::Pwm) {
            std::string pin = sig ? sig->mcu_pin : "GPIO";
            s.rect(cx - 55, 200, 110, 70, "#ffffff", "#334155", 1.6, 6);
            s.text(cx, 224, "PWM", 13, "#0f172a", "middle", "700");
            std::string dp = sig ? sig->device_pin : "SIG";
            s.text(cx, 244, dp, 11, "#6b7280", "middle");
            mcu_port(s, cx + 26, 160, pin);
            s.line(cx, 174, cx, 200, "#7c3aed", 1.5);
            if (sig && !sig->desc.empty())
                s.text(cx, 290, sig->desc, 10, "#6b7280", "middle");
            s.line(cx - 30, 200, cx - 30, rail_y, "#b45309", 1.4);
            draw_vcc_flag(s, cx - 30, rail_y - 2, vcc);
            s.line(cx + 30, 270, cx + 30, gnd_y, "#111827", 1.4);
            draw_gnd(s, cx + 30, gnd_y);
        } else {
            std::string pin = sig ? sig->mcu_pin : "GPIO";
            s.rect(cx - 55, 200, 110, 80, "#ffffff", "#334155", 1.6, 6);
            s.text(cx, 230, d.title, 13, "#0f172a", "middle", "700");
            if (sig) s.text(cx, 250, sig->device_pin, 10, "#6b7280", "middle");
            mcu_port(s, cx + 26, 160, pin);
            s.line(cx, 174, cx, 200, "#334155", 1.5);
            s.line(cx - 30, 200, cx - 30, rail_y, "#b45309", 1.4);
            draw_vcc_flag(s, cx - 30, rail_y - 2, vcc);
            s.line(cx + 30, 280, cx + 30, gnd_y, "#111827", 1.4);
            draw_gnd(s, cx + 30, gnd_y);
        }
    }

    s.footer_note("约束：LED 串 220Ω~1k；DHT11 DATA 4.7k~10k 上拉；蜂鸣器经 S8050 + 1k + 续流二极管，不可 GPIO 直驱；按键依 assigns 说明绘制上拉/下拉。");
    s.end();
    return s.str();
}

} // namespace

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
