// ============================================================
// 外设组件库 + STM32F1 平台适配 + 工程组合生成
// ============================================================
#include "periph.h"
#include "coursework.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <map>
#include <regex>
#include <set>
#include <sstream>

namespace mwb {

namespace {

// ---------------- 字符串辅助 ----------------
std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}

bool contains(const std::string& s, const std::string& sub) {
    return s.find(sub) != std::string::npos;
}

// ---------------- STM32F1 引脚 ----------------
struct PinRef {
    char port = 0;
    int number = -1;
    bool valid = false;
};

PinRef parse_pin(const std::string& pin) {
    PinRef p;
    if (pin.size() < 3) return p;
    if (pin[0] != 'P' && pin[0] != 'p') return p;
    char port = (char)std::toupper((unsigned char)pin[1]);
    if (port < 'A' || port > 'E') return p;
    int n = 0;
    for (size_t i = 2; i < pin.size(); ++i) {
        if (!std::isdigit((unsigned char)pin[i])) return p;
        n = n * 10 + (pin[i] - '0');
    }
    p.port = port;
    p.number = n;
    p.valid = true;
    return p;
}

// STM32F103C8T6 可用 GPIO：PA0-15 / PB0-1、PB3-15 / PC13-15（PB2=BOOT1 不可用）
bool pin_exists_on_chip(const PinRef& p) {
    if (!p.valid) return false;
    if (p.port == 'A') return p.number >= 0 && p.number <= 15;
    if (p.port == 'B') return (p.number >= 0 && p.number <= 1) || (p.number >= 3 && p.number <= 15);
    if (p.port == 'C') return p.number >= 13 && p.number <= 15;
    return false;
}

bool pin_is_swd(const PinRef& p) {
    return p.port == 'A' && (p.number == 13 || p.number == 14);
}

bool pin_is_jtag(const PinRef& p) {
    return (p.port == 'A' && p.number == 15) || (p.port == 'B' && (p.number == 3 || p.number == 4));
}

std::string port_macro(const PinRef& p) { return std::string("GPIO") + p.port; }
std::string pin_macro(const PinRef& p) { return "GPIO_PIN_" + std::to_string(p.number); }
std::string port_clock(const PinRef& p) {
    return std::string("__HAL_RCC_GPIO") + p.port + "_CLK_ENABLE()";
}

struct UsartMap { const char* inst; const char* tx; const char* rx; };
const UsartMap kUsarts[] = {
    {"USART1", "PA9", "PA10"},
    {"USART2", "PA2", "PA3"},
    {"USART3", "PB10", "PB11"},
};

struct PwmMap { const char* tim; int channel; const char* pin; };
const PwmMap kPwmPins[] = {
    {"TIM2", 1, "PA0"}, {"TIM2", 2, "PA1"}, {"TIM2", 3, "PA2"}, {"TIM2", 4, "PA3"},
    {"TIM3", 1, "PA6"}, {"TIM3", 2, "PA7"}, {"TIM3", 3, "PB0"}, {"TIM3", 4, "PB1"},
    {"TIM4", 1, "PB6"}, {"TIM4", 2, "PB7"}, {"TIM4", 3, "PB8"}, {"TIM4", 4, "PB9"},
};

bool valid_timer_instance(const std::string& inst) {
    return inst == "TIM2" || inst == "TIM3" || inst == "TIM4";
}

std::string timer_irq(const std::string& inst) { return inst + "_IRQn"; }
std::string timer_irq_handler(const std::string& inst) { return inst + "_IRQHandler"; }
std::string timer_clock(const std::string& inst) {
    return "__HAL_RCC_" + inst + "_CLK_ENABLE()";
}

std::string usart_irq(const std::string& inst) { return inst + "_IRQn"; }
std::string usart_irq_handler(const std::string& inst) { return inst + "_IRQHandler"; }
std::string usart_clock(const std::string& inst) {
    return "__HAL_RCC_" + inst + "_CLK_ENABLE()";
}

std::string channel_macro(int ch) { return "TIM_CHANNEL_" + std::to_string(ch); }

// EXTI 线 = 引脚号，中断向量按线号分组
int exti_line(const PinRef& p) { return p.number; }
std::string exti_irq(const PinRef& p) {
    int n = p.number;
    if (n <= 4) return "EXTI" + std::to_string(n) + "_IRQn";
    if (n <= 9) return "EXTI9_5_IRQn";
    return "EXTI15_10_IRQn";
}
std::string exti_irq_handler(const PinRef& p) {
    int n = p.number;
    if (n <= 4) return "EXTI" + std::to_string(n) + "_IRQHandler";
    if (n <= 9) return "EXTI9_5_IRQHandler";
    return "EXTI15_10_IRQHandler";
}

// 定时器分频/重载计算（TIMxCLK = 72MHz，16 位）
bool compute_timer_ticks(int period_ms, int& psc, int& arr) {
    static const long long kTicks[] = {1000000, 500000, 200000, 100000, 50000,
                                       20000, 10000, 5000, 2000};
    for (long long tick_hz : kTicks) {
        long long ticks = (long long)period_ms * tick_hz / 1000;
        if (((long long)period_ms * tick_hz) % 1000 != 0) continue;
        if (ticks < 1 || ticks > 65536) continue;
        long long p = 72000000LL / tick_hz - 1;
        if (p < 0 || p > 65535) continue;
        psc = (int)p;
        arr = (int)(ticks - 1);
        return true;
    }
    return false;
}

bool compute_pwm_ticks(int freq_hz, int& psc, int& arr) {
    if (freq_hz <= 0) return false;
    static const long long kTicks[] = {1000000, 100000, 10000, 1000};
    for (long long tick_hz : kTicks) {
        if (tick_hz % freq_hz != 0) continue;
        long long period = tick_hz / freq_hz;
        if (period < 2 || period > 65536) continue;
        long long p = 72000000LL / tick_hz - 1;
        if (p < 0 || p > 65535) continue;
        psc = (int)p;
        arr = (int)(period - 1);
        return true;
    }
    return false;
}

} // namespace

// ============================================================
// JSON 序列化
// ============================================================
json PeriphIssue::to_json() const {
    return json{{"severity", severity}, {"code", code},
                {"message", message}, {"suggestion", suggestion}};
}

json ComponentInstance::to_json() const {
    return json{{"id", id}, {"name", name}, {"role", role},
                {"params", params}, {"pins", pins}, {"resources", resources}};
}

json ComponentSpec::to_json() const {
    json arr = json::array();
    for (const auto& c : components) arr.push_back(c.to_json());
    return json{{"platform", platform}, {"mcu", mcu}, {"logic", logic},
                {"params", params}, {"components", arr}, {"issues", issues}};
}

ComponentInstance* ComponentSpec::find(const std::string& id) {
    for (auto& c : components) if (c.id == id) return &c;
    return nullptr;
}

const ComponentInstance* ComponentSpec::find(const std::string& id) const {
    for (const auto& c : components) if (c.id == id) return &c;
    return nullptr;
}

bool ComponentSpec::has(const std::string& id) const { return find(id) != nullptr; }

// ============================================================
// 组件库
// ============================================================
ComponentLibrary& ComponentLibrary::instance() {
    static ComponentLibrary lib = [] {
        ComponentLibrary l;
        {
            ComponentDef d;
            d.id = "gpio_out";
            d.name = "GPIO 输出";
            d.category = "gpio";
            d.description = "推挽输出，用于 LED、继电器等开关量控制";
            d.defaults = json{{"active_low", false}, {"initial", 0}};
            d.resources = json::array({"1 个 GPIO 引脚", "GPIOx 时钟"});
            l.add(d);
        }
        {
            ComponentDef d;
            d.id = "gpio_in";
            d.name = "GPIO 输入";
            d.category = "gpio";
            d.description = "数字输入，支持上拉/下拉，用于按键、开关";
            d.defaults = json{{"pull", "down"}};
            d.resources = json::array({"1 个 GPIO 引脚", "GPIOx 时钟"});
            l.add(d);
        }
        {
            ComponentDef d;
            d.id = "exti";
            d.name = "外部中断 EXTI";
            d.category = "interrupt";
            d.description = "按键/信号边沿触发中断，依赖 gpio_in，含软件消抖";
            d.depends_on = {"gpio_in"};
            d.defaults = json{{"trigger", "rising"}, {"debounce_ms", 20}};
            d.resources = json::array({"EXTI 线（与引脚号相同）", "NVIC 中断通道"});
            l.add(d);
        }
        {
            ComponentDef d;
            d.id = "usart";
            d.name = "USART 串口";
            d.category = "serial";
            d.description = "异步串口收发（中断接收 + 轮询发送），用于状态输出/调试";
            d.defaults = json{{"instance", "USART1"}, {"baudrate", 115200}};
            d.resources = json::array({"1 个 USART 外设", "TX/RX 2 个引脚", "USARTx_IRQn"});
            l.add(d);
        }
        {
            ComponentDef d;
            d.id = "timer";
            d.name = "基础定时器";
            d.category = "timer";
            d.description = "周期性更新中断，产生 ms 级定时事件";
            d.defaults = json{{"instance", "TIM2"}, {"period_ms", 500}};
            d.resources = json::array({"1 个 TIMx 外设", "TIMx_IRQn", "APB1 定时器时钟 72MHz"});
            l.add(d);
        }
        {
            ComponentDef d;
            d.id = "pwm";
            d.name = "PWM 输出";
            d.category = "timer";
            d.description = "定时器 PWM 通道，可调频率与占空比（呼吸灯/电机调速）";
            d.defaults = json{{"instance", "TIM3"}, {"channel", 1},
                              {"freq_hz", 1000}, {"duty_pct", 50}};
            d.resources = json::array({"1 个 TIMx 通道", "1 个复用功能引脚"});
            l.add(d);
        }
        return l;
    }();
    return lib;
}

void ComponentLibrary::add(const ComponentDef& def) { defs_[def.id] = def; }

const ComponentDef* ComponentLibrary::find(const std::string& id) const {
    auto it = defs_.find(id);
    return it == defs_.end() ? nullptr : &it->second;
}

json ComponentLibrary::list() const {
    json arr = json::array();
    for (const auto& [id, d] : defs_) {
        arr.push_back(json{{"id", d.id}, {"name", d.name}, {"category", d.category},
                           {"description", d.description}, {"requires", d.depends_on},
                           {"defaults", d.defaults}, {"resources", d.resources}});
    }
    return arr;
}

std::vector<std::string> ComponentLibrary::ids() const {
    std::vector<std::string> v;
    for (const auto& kv : defs_) v.push_back(kv.first);
    return v;
}

// ============================================================
// STM32F1 平台后端
// ============================================================
namespace {

struct Cfg {
    bool led = false, key = false, exti = false, uart = false, timer = false, pwm = false;
    bool dht = false, buzzer = false;
    std::string dht_pin = "PB0", buzzer_pin = "PB1";
    double threshold = 35.0;
    std::string led_pin = "PC13";
    std::string key_pin = "PB5";
    std::string uart_tx = "PA9";
    std::string uart_rx = "PA10";
    std::string pwm_pin = "PA6";
    std::string uart_inst = "USART1";
    std::string timer_inst = "TIM2";
    std::string pwm_inst = "TIM3";
    int pwm_channel = 1;
    int period_ms = 500;
    int baudrate = 115200;
    int pwm_freq = 1000;
    int pwm_duty = 50;
    int timer_psc = 0, timer_arr = 0;
    int pwm_psc = 0, pwm_arr = 0;
    bool led_active_low = false;
    std::string logic = "manual";
    std::string serial_text = "hello";
};

Cfg resolve_cfg(const ComponentSpec& spec) {
    Cfg c;
    c.logic = spec.logic.empty() ? "manual" : spec.logic;
    if (spec.params.is_object()) {
        c.period_ms = spec.params.value("period_ms", 500);
        c.baudrate = spec.params.value("baudrate", 115200);
        c.pwm_freq = spec.params.value("pwm_freq_hz", 1000);
        c.pwm_duty = spec.params.value("pwm_duty_pct", 50);
        c.serial_text = coursework_sanitize_text(spec.params.value("text", "hello"));
    }
    for (const auto& comp : spec.components) {
        if (comp.id == "gpio_out") {
            c.led = true;
            c.led_pin = comp.pins.value("led", "PC13");
            c.led_active_low = comp.params.value("active_low", false);
        } else if (comp.id == "gpio_in") {
            c.key = true;
            c.key_pin = comp.pins.value("key", "PB5");
        } else if (comp.id == "exti") {
            c.exti = true;
        } else if (comp.id == "usart") {
            c.uart = true;
            c.uart_inst = comp.params.value("instance", "USART1");
            c.baudrate = comp.params.value("baudrate", c.baudrate);
            c.uart_tx = comp.pins.value("tx", "PA9");
            c.uart_rx = comp.pins.value("rx", "PA10");
        } else if (comp.id == "timer") {
            c.timer = true;
            c.timer_inst = comp.params.value("instance", "TIM2");
            c.period_ms = comp.params.value("period_ms", c.period_ms);
        } else if (comp.id == "pwm") {
            c.pwm = true;
            c.pwm_inst = comp.params.value("instance", "TIM3");
            c.pwm_channel = comp.params.value("channel", 1);
            c.pwm_freq = comp.params.value("freq_hz", c.pwm_freq);
            c.pwm_duty = comp.params.value("duty_pct", c.pwm_duty);
            c.pwm_pin = comp.pins.value("pwm", "PA6");
        }
    }
    if (c.exti) c.key = true;
    if (c.period_ms < 1) c.period_ms = 500;
    if (c.baudrate < 1200) c.baudrate = 115200;
    compute_timer_ticks(c.period_ms, c.timer_psc, c.timer_arr);
    compute_pwm_ticks(c.pwm_freq, c.pwm_psc, c.pwm_arr);
    return c;
}

// ---------------- 引脚分配 ----------------
struct Allocator {
    std::map<std::string, std::string> used;   // pin -> 组件
    std::vector<PeriphIssue>& issues;

    explicit Allocator(std::vector<PeriphIssue>& iss) : issues(iss) {}

    void err(const std::string& code, const std::string& msg, const std::string& sug) {
        issues.push_back({ "error", code, msg, sug });
    }
    void warn(const std::string& code, const std::string& msg, const std::string& sug) {
        issues.push_back({ "warning", code, msg, sug });
    }

    bool claim(const std::string& pin, const std::string& who, const std::string& what,
               std::string* out) {
        PinRef p = parse_pin(pin);
        if (!p.valid) {
            err("PIN_INVALID", who + " 的引脚 \"" + pin + "\" 不是合法引脚名",
                "使用 P<端口><编号> 形式，例如 PC13 / PA9");
            return false;
        }
        if (!pin_exists_on_chip(p)) {
            err("PIN_INVALID", "STM32F103C8T6 不存在引脚 " + pin,
                "该芯片可用：PA0-PA15、PB0/PB1、PB3-PB15、PC13-PC15（PB2 为 BOOT1）");
            return false;
        }
        if (pin_is_swd(p)) {
            err("PIN_RESERVED", pin + " 为 SWD 调试口（SWDIO/SWCLK），不可作为普通 GPIO",
                "更换引脚，例如 PC13 / PB5；如需释放需改变调试方式");
            return false;
        }
        auto it = used.find(pin);
        if (it != used.end()) {
            err("PIN_CONFLICT", "引脚冲突：" + pin + " 已被 " + it->second + " 占用，"
                                "又被 " + who + " 申请（" + what + "）",
                "为 " + who + " 改用一个未被占用的引脚，或减少重复使用该引脚的外设");
            return false;
        }
        if (pin_is_jtag(p))
            warn("PIN_JTAG", pin + " 为 JTAG 复用引脚，作普通 GPIO 需先关闭 JTAG",
                 "在初始化中调用 __HAL_AFIO_REMAP_SWJ_NOJTAG()，或改用其它引脚");
        if (p.port == 'C' && p.number == 13)
            warn("PIN_DRIVE", "PC13 驱动能力仅约 3mA/2MHz，不适合驱动大电流负载",
                 "只驱动 LED 等小电流负载，大电流请加三极管/MOSFET");
        used[pin] = who;
        if (out) *out = pin;
        return true;
    }
};

// ---------------- 代码生成 ----------------
#include "spl_codegen.inc"

// Legacy HAL templates are retained as reference only; new exports use SPL below.
[[maybe_unused]] std::string gen_config_h(const Cfg& c) {
    std::ostringstream o;
    o << "#ifndef MWB_CONFIG_H\n#define MWB_CONFIG_H\n\n";
    o << "/* ============================================================\n"
      << " * MiniEmbedBuddy 外设组件配置（自动生成，勿手工修改）\n"
      << " * MCU: STM32F103C8T6 / 平台: STM32F1 HAL\n"
      << " * 逻辑: " << c.logic << "\n"
      << " * ============================================================ */\n";
    o << "#include \"stm32f1xx_hal.h\"\n\n";
    o << "#define MWB_MCU_NAME          \"STM32F103C8T6\"\n";
    o << "#define MWB_LOGIC_KIND        \"" << c.logic << "\"\n\n";
    o << "/* ---- 业务参数 ---- */\n";
    o << "#define MWB_PERIOD_MS         " << c.period_ms << "U\n";
    if (c.timer) o << "#define MWB_TICK_PRESCALER    " << c.timer_psc << "U\n"
                   << "#define MWB_TICK_PERIOD       " << c.timer_arr << "U\n";
    if (c.uart) {
        o << "#define MWB_UART_BAUD         " << c.baudrate << "U\n";
        o << "#define MWB_UART_INSTANCE     " << c.uart_inst << "\n";
        o << "#define MWB_UART_IRQn         " << usart_irq(c.uart_inst) << "\n";
        PinRef tx = parse_pin(c.uart_tx), rx = parse_pin(c.uart_rx);
        o << "#define MWB_UART_TX_PORT      " << port_macro(tx) << "\n"
          << "#define MWB_UART_TX_PIN       " << pin_macro(tx) << "\n"
          << "#define MWB_UART_RX_PORT      " << port_macro(rx) << "\n"
          << "#define MWB_UART_RX_PIN       " << pin_macro(rx) << "\n";
        o << "#define MWB_HAS_UART          1\n";
    }
    if (c.pwm) {
        o << "#define MWB_PWM_INSTANCE      " << c.pwm_inst << "\n"
          << "#define MWB_PWM_CHANNEL       " << channel_macro(c.pwm_channel) << "\n"
          << "#define MWB_PWM_PRESCALER     " << c.pwm_psc << "U\n"
          << "#define MWB_PWM_PERIOD        " << c.pwm_arr << "U\n"
          << "#define MWB_PWM_FREQ_HZ       " << c.pwm_freq << "U\n"
          << "#define MWB_PWM_DUTY_PCT      " << c.pwm_duty << "U\n"
          << "#define MWB_PWM_PULSE_INIT    " << ((long long)(c.pwm_arr + 1) * c.pwm_duty / 100) << "U\n";
        PinRef pp = parse_pin(c.pwm_pin);
        o << "#define MWB_PWM_PORT          " << port_macro(pp) << "\n"
          << "#define MWB_PWM_PIN           " << pin_macro(pp) << "\n"
          << "#define MWB_HAS_PWM           1\n";
    }
    if (c.timer) {
        o << "#define MWB_TICK_INSTANCE     " << c.timer_inst << "\n"
          << "#define MWB_TICK_IRQn         " << timer_irq(c.timer_inst) << "\n"
          << "#define MWB_HAS_TIMER         1\n";
    }
    if (c.led) {
        PinRef lp = parse_pin(c.led_pin);
        o << "#define MWB_LED_PORT          " << port_macro(lp) << "\n"
          << "#define MWB_LED_PIN           " << pin_macro(lp) << "\n"
          << "#define MWB_LED_ACTIVE_LOW    " << (c.led_active_low ? 1 : 0) << "\n"
          << "#define MWB_HAS_LED           1\n";
    }
    if (c.key) {
        PinRef kp = parse_pin(c.key_pin);
        o << "#define MWB_KEY_PORT          " << port_macro(kp) << "\n"
          << "#define MWB_KEY_PIN           " << pin_macro(kp) << "\n"
          << "#define MWB_KEY_IRQn          " << exti_irq(kp) << "\n"
          << "#define MWB_HAS_KEY           1\n";
    }
    o << "\n#endif /* MWB_CONFIG_H */\n";
    return o.str();
}

[[maybe_unused]] std::string gen_periph_h(const Cfg& c) {
    std::ostringstream o;
    o << "#ifndef MWB_PERIPH_H\n#define MWB_PERIPH_H\n\n";
    o << "#include \"mwb_config.h\"\n\n";
    o << "/* 外设初始化与驱动接口（由组件引擎生成） */\n";
    o << "void MWB_Periph_Init(void);\n";
    o << "void MWB_Periph_Process(void);\n\n";
    if (c.led) {
        o << "/* GPIO 输出 */\n"
          << "void MWB_LED_Write(uint8_t on);\n"
          << "void MWB_LED_Toggle(void);\n"
          << "uint8_t MWB_LED_IsOn(void);\n\n";
    }
    if (c.key) {
        o << "/* 按键输入 */\n"
          << "uint8_t MWB_KEY_IsPressed(void);\n\n";
    }
    if (c.uart) {
        o << "/* USART */\n"
          << "void MWB_USART_Send(const char *s);\n"
          << "void MWB_USART_Printf(const char *fmt, ...);\n"
          << "uint8_t MWB_USART_TryRead(uint8_t *byte);\n\n";
    }
    if (c.timer) {
        o << "/* 定时事件 */\n"
          << "uint8_t MWB_Timer_TakeFlag(void);\n"
          << "uint32_t MWB_Timer_GetMs(void);\n\n";
    }
    if (c.pwm) {
        o << "/* PWM */\n"
          << "void MWB_PWM_SetDuty(uint8_t percent);\n\n";
    }
    o << "/* 应用回调：由 main.c 实现，内核在主循环上下文调用 */\n";
    o << "void MWB_App_OnKeyPress(void);\n";
    o << "void MWB_App_OnTimer(void);\n\n";
    o << "#endif /* MWB_PERIPH_H */\n";
    return o.str();
}

[[maybe_unused]] std::string gen_periph_c(const Cfg& c) {
    std::ostringstream o;
    o << "#include \"mwb_periph.h\"\n\n";
    if (c.uart) o << "#include <stdarg.h>\n#include <stdio.h>\n#include <string.h>\n\n";
    o << "void Error_Handler(void);\n\n";

    o << "/* ---------------- 外设句柄 ---------------- */\n";
    if (c.uart) o << "#ifdef MWB_HAS_UART\nstatic UART_HandleTypeDef huart" << c.uart_inst.back() << ";\n#endif\n";
    if (c.timer) o << "#ifdef MWB_HAS_TIMER\nstatic TIM_HandleTypeDef htim" << c.timer_inst.back() << ";\n#endif\n";
    if (c.pwm) o << "#ifdef MWB_HAS_PWM\nstatic TIM_HandleTypeDef htim" << c.pwm_inst.back() << ";\n#endif\n";

    o << "\n/* ---------------- 运行状态 ---------------- */\n";
    if (c.led) o << "#ifdef MWB_HAS_LED\nstatic uint8_t s_led_on = 0;\n#endif\n";
    if (c.key) o << "#ifdef MWB_HAS_KEY\nstatic volatile uint8_t s_key_pressed = 0;\n#endif\n";
    if (c.timer) o << "#ifdef MWB_HAS_TIMER\nstatic volatile uint8_t s_timer_flag = 0;\n"
                   << "static volatile uint32_t s_tick_ms = 0;\n#endif\n";
    if (c.uart) o << "#ifdef MWB_HAS_UART\nstatic volatile uint8_t s_rx_byte = 0;\n"
                  << "static uint8_t s_rx_buf[64];\n"
                  << "static volatile uint8_t s_rx_head = 0;\n"
                  << "static volatile uint8_t s_rx_tail = 0;\n#endif\n";

    // ---- GPIO / EXTI ----
    o << "\n/* ---------------- GPIO / EXTI ---------------- */\n";
    o << "static void MWB_GPIO_Init(void)\n{\n";
    if (c.led) {
        PinRef lp = parse_pin(c.led_pin);
        o << "#ifdef MWB_HAS_LED\n"
          << "    {\n"
          << "        GPIO_InitTypeDef gpio = {0};\n"
          << "        " << port_clock(lp) << ";\n"
          << "        gpio.Pin = MWB_LED_PIN;\n"
          << "        gpio.Mode = GPIO_MODE_OUTPUT_PP;\n"
          << "        gpio.Pull = GPIO_NOPULL;\n"
          << "        gpio.Speed = GPIO_SPEED_FREQ_LOW;\n"
          << "        HAL_GPIO_Init(MWB_LED_PORT, &gpio);\n"
          << "    }\n"
          << "#endif\n";
    }
    if (c.key) {
        PinRef kp = parse_pin(c.key_pin);
        o << "#ifdef MWB_HAS_KEY\n"
          << "    {\n"
          << "        GPIO_InitTypeDef gpio = {0};\n"
          << "        " << port_clock(kp) << ";\n";
        if (c.exti) {
            o << "        __HAL_RCC_AFIO_CLK_ENABLE();\n"
              << "        gpio.Pin = MWB_KEY_PIN;\n"
              << "        gpio.Mode = GPIO_MODE_IT_RISING;\n"
              << "        gpio.Pull = GPIO_PULLDOWN;\n"
              << "        HAL_GPIO_Init(MWB_KEY_PORT, &gpio);\n"
              << "        HAL_NVIC_SetPriority(MWB_KEY_IRQn, 2, 0);\n"
              << "        HAL_NVIC_EnableIRQ(MWB_KEY_IRQn);\n";
        } else {
            o << "        gpio.Pin = MWB_KEY_PIN;\n"
              << "        gpio.Mode = GPIO_MODE_INPUT;\n"
              << "        gpio.Pull = GPIO_PULLDOWN;\n"
              << "        HAL_GPIO_Init(MWB_KEY_PORT, &gpio);\n";
        }
        o << "    }\n#endif\n";
    }
    if (!c.led && !c.key) o << "    /* 无 GPIO 组件 */\n";
    o << "}\n\n";

    if (c.key && c.exti) {
        PinRef kp = parse_pin(c.key_pin);
        o << "void " << exti_irq_handler(kp) << "(void)\n{\n"
          << "    HAL_GPIO_EXTI_IRQHandler(MWB_KEY_PIN);\n"
          << "}\n\n";
        o << "void HAL_GPIO_EXTI_Callback(uint16_t GPIO_Pin)\n{\n"
          << "    if (GPIO_Pin == MWB_KEY_PIN) {\n"
          << "        static uint32_t last = 0;\n"
          << "        uint32_t now = HAL_GetTick();\n"
          << "        if (now - last < 20U) return;   /* 软件消抖 */\n"
          << "        last = now;\n"
          << "        s_key_pressed = 1;\n"
          << "    }\n"
          << "}\n\n";
    }

    // ---- USART ----
    if (c.uart) {
        PinRef tx = parse_pin(c.uart_tx), rx = parse_pin(c.uart_rx);
        std::string un = std::string(1, c.uart_inst.back());
        o << "/* ---------------- USART ---------------- */\n"
          << "#ifdef MWB_HAS_UART\n"
          << "static void MWB_UART_Init(void)\n{\n"
          << "    huart" << un << ".Instance = MWB_UART_INSTANCE;\n"
          << "    huart" << un << ".Init.BaudRate = MWB_UART_BAUD;\n"
          << "    huart" << un << ".Init.WordLength = UART_WORDLENGTH_8B;\n"
          << "    huart" << un << ".Init.StopBits = UART_STOPBITS_1;\n"
          << "    huart" << un << ".Init.Parity = UART_PARITY_NONE;\n"
          << "    huart" << un << ".Init.Mode = UART_MODE_TX_RX;\n"
          << "    huart" << un << ".Init.HwFlowCtl = UART_HWCONTROL_NONE;\n"
          << "    huart" << un << ".Init.OverSampling = UART_OVERSAMPLING_16;\n"
          << "    if (HAL_UART_Init(&huart" << un << ") != HAL_OK) Error_Handler();\n"
          << "    if (HAL_UART_Receive_IT(&huart" << un << ", (uint8_t *)&s_rx_byte, 1) != HAL_OK) Error_Handler();\n"
          << "}\n\n";
        o << "void HAL_UART_MspInit(UART_HandleTypeDef *huart)\n{\n"
          << "    if (huart->Instance == MWB_UART_INSTANCE) {\n"
          << "        " << usart_clock(c.uart_inst) << ";\n"
          << "        " << port_clock(tx) << ";\n";
        if (tx.port != rx.port) o << "        " << port_clock(rx) << ";\n";
        o << "        GPIO_InitTypeDef gpio = {0};\n"
          << "        gpio.Pin = MWB_UART_TX_PIN;\n"
          << "        gpio.Mode = GPIO_MODE_AF_PP;\n"
          << "        gpio.Speed = GPIO_SPEED_FREQ_HIGH;\n"
          << "        HAL_GPIO_Init(MWB_UART_TX_PORT, &gpio);\n"
          << "        gpio.Pin = MWB_UART_RX_PIN;\n"
          << "        gpio.Mode = GPIO_MODE_INPUT;\n"
          << "        gpio.Pull = GPIO_PULLUP;\n"
          << "        HAL_GPIO_Init(MWB_UART_RX_PORT, &gpio);\n"
          << "        HAL_NVIC_SetPriority(MWB_UART_IRQn, 1, 0);\n"
          << "        HAL_NVIC_EnableIRQ(MWB_UART_IRQn);\n"
          << "    }\n"
          << "}\n\n";
        o << "void " << usart_irq_handler(c.uart_inst) << "(void)\n{\n"
          << "    HAL_UART_IRQHandler(&huart" << un << ");\n"
          << "}\n\n";
        o << "void HAL_UART_RxCpltCallback(UART_HandleTypeDef *huart)\n{\n"
          << "    if (huart->Instance == MWB_UART_INSTANCE) {\n"
          << "        uint8_t next = (uint8_t)((s_rx_head + 1U) % sizeof(s_rx_buf));\n"
          << "        if (next != s_rx_tail) {\n"
          << "            s_rx_buf[s_rx_head] = s_rx_byte;\n"
          << "            s_rx_head = next;\n"
          << "        }\n"
          << "        HAL_UART_Receive_IT(&huart" << un << ", (uint8_t *)&s_rx_byte, 1);\n"
          << "    }\n"
          << "}\n\n";
        o << "void MWB_USART_Send(const char *s)\n{\n"
          << "    if (s == NULL || *s == '\\0') return;\n"
          << "    HAL_UART_Transmit(&huart" << un << ", (uint8_t *)s,\n"
          << "                      (uint16_t)strlen(s), 100U);\n"
          << "}\n\n";
        o << "void MWB_USART_Printf(const char *fmt, ...)\n{\n"
          << "    char buf[128];\n"
          << "    va_list ap;\n"
          << "    va_start(ap, fmt);\n"
          << "    (void)vsnprintf(buf, sizeof(buf), fmt, ap);\n"
          << "    va_end(ap);\n"
          << "    MWB_USART_Send(buf);\n"
          << "}\n\n";
        o << "uint8_t MWB_USART_TryRead(uint8_t *byte)\n{\n"
          << "    if (s_rx_head == s_rx_tail) return 0;\n"
          << "    if (byte) *byte = s_rx_buf[s_rx_tail];\n"
          << "    s_rx_tail = (uint8_t)((s_rx_tail + 1U) % sizeof(s_rx_buf));\n"
          << "    return 1;\n"
          << "}\n"
          << "#endif /* MWB_HAS_UART */\n\n";
    }

    // ---- Timer ----
    if (c.timer) {
        std::string tn = std::string(1, c.timer_inst.back());
        o << "/* ---------------- 基础定时器 ---------------- */\n"
          << "#ifdef MWB_HAS_TIMER\n"
          << "static void MWB_TIM_Init(void)\n{\n"
          << "    htim" << tn << ".Instance = MWB_TICK_INSTANCE;\n"
          << "    htim" << tn << ".Init.Prescaler = MWB_TICK_PRESCALER;\n"
          << "    htim" << tn << ".Init.CounterMode = TIM_COUNTERMODE_UP;\n"
          << "    htim" << tn << ".Init.Period = MWB_TICK_PERIOD;\n"
          << "    htim" << tn << ".Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;\n"
          << "    htim" << tn << ".Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;\n"
          << "    if (HAL_TIM_Base_Init(&htim" << tn << ") != HAL_OK) Error_Handler();\n"
          << "    if (HAL_TIM_Base_Start_IT(&htim" << tn << ") != HAL_OK) Error_Handler();\n"
          << "}\n\n"
          << "void HAL_TIM_Base_MspInit(TIM_HandleTypeDef *htim)\n{\n"
          << "    if (htim->Instance == MWB_TICK_INSTANCE) {\n"
          << "        " << timer_clock(c.timer_inst) << ";\n"
          << "        HAL_NVIC_SetPriority(MWB_TICK_IRQn, 3, 0);\n"
          << "        HAL_NVIC_EnableIRQ(MWB_TICK_IRQn);\n"
          << "    }\n"
          << "}\n\n"
          << "void " << timer_irq_handler(c.timer_inst) << "(void)\n{\n"
          << "    HAL_TIM_IRQHandler(&htim" << tn << ");\n"
          << "}\n\n"
          << "void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim)\n{\n"
          << "    if (htim->Instance == MWB_TICK_INSTANCE) {\n"
          << "        s_tick_ms += MWB_PERIOD_MS;\n"
          << "        s_timer_flag = 1;\n"
          << "    }\n"
          << "}\n\n"
          << "uint8_t MWB_Timer_TakeFlag(void)\n{\n"
          << "    uint8_t f = s_timer_flag;\n"
          << "    s_timer_flag = 0;\n"
          << "    return f;\n"
          << "}\n\n"
          << "uint32_t MWB_Timer_GetMs(void)\n{\n"
          << "    return s_tick_ms;\n"
          << "}\n"
          << "#endif /* MWB_HAS_TIMER */\n\n";
    }

    // ---- PWM ----
    if (c.pwm) {
        std::string pn = std::string(1, c.pwm_inst.back());
        PinRef pp = parse_pin(c.pwm_pin);
        o << "/* ---------------- PWM ---------------- */\n"
          << "#ifdef MWB_HAS_PWM\n"
          << "static void MWB_PWM_Init(void)\n{\n"
          << "    TIM_OC_InitTypeDef oc = {0};\n"
          << "    htim" << pn << ".Instance = MWB_PWM_INSTANCE;\n"
          << "    htim" << pn << ".Init.Prescaler = MWB_PWM_PRESCALER;\n"
          << "    htim" << pn << ".Init.CounterMode = TIM_COUNTERMODE_UP;\n"
          << "    htim" << pn << ".Init.Period = MWB_PWM_PERIOD;\n"
          << "    htim" << pn << ".Init.ClockDivision = TIM_CLOCKDIVISION_DIV1;\n"
          << "    htim" << pn << ".Init.AutoReloadPreload = TIM_AUTORELOAD_PRELOAD_DISABLE;\n"
          << "    if (HAL_TIM_PWM_Init(&htim" << pn << ") != HAL_OK) Error_Handler();\n"
          << "    oc.OCMode = TIM_OCMODE_PWM1;\n"
          << "    oc.Pulse = MWB_PWM_PULSE_INIT;\n"
          << "    oc.OCPolarity = TIM_OCPOLARITY_HIGH;\n"
          << "    oc.OCFastMode = TIM_OCFAST_DISABLE;\n"
          << "    if (HAL_TIM_PWM_ConfigChannel(&htim" << pn << ", &oc, MWB_PWM_CHANNEL) != HAL_OK) Error_Handler();\n"
          << "    if (HAL_TIM_PWM_Start(&htim" << pn << ", MWB_PWM_CHANNEL) != HAL_OK) Error_Handler();\n"
          << "}\n\n"
          << "void HAL_TIM_PWM_MspInit(TIM_HandleTypeDef *htim)\n{\n"
          << "    if (htim->Instance == MWB_PWM_INSTANCE) {\n"
          << "        " << timer_clock(c.pwm_inst) << ";\n"
          << "        " << port_clock(pp) << ";\n"
          << "        GPIO_InitTypeDef gpio = {0};\n"
          << "        gpio.Pin = MWB_PWM_PIN;\n"
          << "        gpio.Mode = GPIO_MODE_AF_PP;\n"
          << "        gpio.Speed = GPIO_SPEED_FREQ_HIGH;\n"
          << "        HAL_GPIO_Init(MWB_PWM_PORT, &gpio);\n"
          << "    }\n"
          << "}\n\n"
          << "void MWB_PWM_SetDuty(uint8_t percent)\n{\n"
          << "    uint32_t period = (uint32_t)MWB_PWM_PERIOD + 1U;\n"
          << "    if (percent > 100U) percent = 100U;\n"
          << "    __HAL_TIM_SET_COMPARE(&htim" << pn << ", MWB_PWM_CHANNEL,\n"
          << "                          (period * percent) / 100U);\n"
          << "}\n"
          << "#endif /* MWB_HAS_PWM */\n\n";
    }

    // ---- GPIO 输出 API ----
    if (c.led) {
        o << "/* ---------------- GPIO 输出接口 ---------------- */\n"
          << "#ifdef MWB_HAS_LED\n"
          << "void MWB_LED_Write(uint8_t on)\n{\n"
          << "    GPIO_PinState state = on ? GPIO_PIN_SET : GPIO_PIN_RESET;\n"
          << "    if (MWB_LED_ACTIVE_LOW) state = on ? GPIO_PIN_RESET : GPIO_PIN_SET;\n"
          << "    HAL_GPIO_WritePin(MWB_LED_PORT, MWB_LED_PIN, state);\n"
          << "    s_led_on = on ? 1U : 0U;\n"
          << "}\n\n"
          << "void MWB_LED_Toggle(void)\n{\n"
          << "    MWB_LED_Write(s_led_on ? 0U : 1U);\n"
          << "}\n\n"
          << "uint8_t MWB_LED_IsOn(void)\n{\n"
          << "    return s_led_on;\n"
          << "}\n"
          << "#endif /* MWB_HAS_LED */\n\n";
    }
    if (c.key) {
        o << "/* ---------------- 按键输入接口 ---------------- */\n"
          << "#ifdef MWB_HAS_KEY\n"
          << "uint8_t MWB_KEY_IsPressed(void)\n{\n"
          << "    return (HAL_GPIO_ReadPin(MWB_KEY_PORT, MWB_KEY_PIN) == GPIO_PIN_SET) ? 1U : 0U;\n"
          << "}\n"
          << "#endif /* MWB_HAS_KEY */\n\n";
    }

    // ---- 初始化 / 主循环处理 ----
    o << "/* ---------------- 初始化 ---------------- */\n"
      << "void MWB_Periph_Init(void)\n{\n"
      << "    MWB_GPIO_Init();\n";
    if (c.uart) o << "#ifdef MWB_HAS_UART\n    MWB_UART_Init();\n#endif\n";
    if (c.timer) o << "#ifdef MWB_HAS_TIMER\n    MWB_TIM_Init();\n#endif\n";
    if (c.pwm) o << "#ifdef MWB_HAS_PWM\n    MWB_PWM_Init();\n#endif\n";
    o << "}\n\n";
    o << "void MWB_Periph_Process(void)\n{\n";
    if (c.key && c.exti) {
        o << "#ifdef MWB_HAS_KEY\n"
          << "    if (s_key_pressed) {\n"
          << "        s_key_pressed = 0;\n"
          << "        MWB_App_OnKeyPress();\n"
          << "    }\n"
          << "#endif\n";
    }
    if (c.timer) {
        o << "#ifdef MWB_HAS_TIMER\n"
          << "    if (s_timer_flag) {\n"
          << "        s_timer_flag = 0;\n"
          << "        MWB_App_OnTimer();\n"
          << "    }\n"
          << "#endif\n";
    }
    if ((!c.key || !c.exti) && !c.timer) o << "    /* 无中断事件需要处理 */\n";
    o << "}\n";
    return o.str();
}

[[maybe_unused]] std::string gen_main_c(const Cfg& c) {
    std::ostringstream o;
    o << "#include \"mwb_periph.h\"\n\n";
    o << "static void SystemClock_Config(void);\n";
    o << "void Error_Handler(void);\n\n";

    o << "/* ---------------- 应用回调 ---------------- */\n";
    o << "void MWB_App_OnKeyPress(void)\n{\n";
    if (c.key && c.led) {
        o << "    MWB_LED_Toggle();\n";
        if (c.uart) {
            o << "    MWB_USART_Printf(\"[KEY] LED = %s\\r\\n\", MWB_LED_IsOn() ? \"ON\" : \"OFF\");\n";
        }
    } else if (c.key && c.uart) {
        o << "    MWB_USART_Send(\"[KEY] pressed\\r\\n\");\n";
    } else {
        o << "    /* 未使用 */\n";
    }
    o << "}\n\n";

    o << "void MWB_App_OnTimer(void)\n{\n";
    if (c.timer && c.led && c.logic == "timer_blink") {
        o << "    MWB_LED_Toggle();\n";
    } else if (c.timer) {
        o << "    /* 定时事件：可用于周期任务 */\n";
    } else {
        o << "    /* 未使用 */\n";
    }
    o << "}\n\n";

    o << "int main(void)\n{\n";
    o << "    HAL_Init();\n";
    o << "    SystemClock_Config();\n";
    o << "    MWB_Periph_Init();\n\n";
    if (c.uart)
        o << "    MWB_USART_Send(\"\\r\\n[MWB] firmware ready: " << c.logic << "\\r\\n\");\n\n";
    o << "    while (1) {\n";
    o << "        MWB_Periph_Process();\n";

    if (c.logic == "blink" && c.led) {
        if (c.timer) {
            o << "        /* LED 翻转由定时器周期事件驱动 */\n";
        } else {
            o << "        MWB_LED_Toggle();\n";
            o << "        HAL_Delay(MWB_PERIOD_MS);\n";
        }
    } else if ((c.logic == "poll_toggle" || c.logic == "poll_toggle_report") && c.key) {
        o << "        {\n"
          << "            static uint8_t last = 0;\n"
          << "            uint8_t now = MWB_KEY_IsPressed();\n"
          << "            if (now && !last) {\n";
        if (c.led) o << "                MWB_LED_Toggle();\n";
        if (c.uart && c.logic == "poll_toggle_report")
            o << "                MWB_USART_Printf(\"[KEY] LED = %s\\r\\n\", MWB_LED_IsOn() ? \"ON\" : \"OFF\");\n";
        o << "            }\n"
          << "            last = now;\n"
          << "        }\n"
          << "        HAL_Delay(10);\n";
    } else if (c.logic == "pwm_sweep" && c.pwm) {
        o << "        {\n"
          << "            int d;\n"
          << "            for (d = 0; d <= 100; d += 5) { MWB_PWM_SetDuty((uint8_t)d); HAL_Delay(20); }\n"
          << "            for (d = 100; d >= 0; d -= 5) { MWB_PWM_SetDuty((uint8_t)d); HAL_Delay(20); }\n"
          << "        }\n";
    } else if (c.uart && !c.led && !c.key) {
        o << "        {\n"
          << "            uint8_t ch;\n"
          << "            if (MWB_USART_TryRead(&ch)) {\n"
          << "                MWB_USART_Printf(\"RX: %c\\r\\n\", ch);\n"
          << "            }\n"
          << "        }\n";
    }
    o << "    }\n";
    o << "}\n\n";

    o << R"(void SystemClock_Config(void)
{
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

    clk.ClockType = RCC_CLOCKTYPE_HCLK | RCC_CLOCKTYPE_SYSCLK |
                    RCC_CLOCKTYPE_PCLK1 | RCC_CLOCKTYPE_PCLK2;
    clk.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
    clk.AHBCLKDivider = RCC_SYSCLK_DIV1;
    clk.APB1CLKDivider = RCC_HCLK_DIV2;
    clk.APB2CLKDivider = RCC_HCLK_DIV1;
    if (HAL_RCC_ClockConfig(&clk, FLASH_LATENCY_2) != HAL_OK) Error_Handler();
}

void Error_Handler(void)
{
    __disable_irq();
    while (1) {
    }
}
)";
    return o.str();
}

[[maybe_unused]] std::string gen_project_md(const Cfg& c, const ComponentSpec& spec) {
    std::ostringstream o;
    o << "# 工程配置说明（MiniEmbedBuddy 外设组件引擎）\n\n";
    o << "- 目标 MCU：STM32F103C8T6（Cortex-M3，64KB Flash / 20KB RAM）\n";
    o << "- 驱动体系：STM32F1 HAL（与 CubeF1 固件包一致）\n";
    o << "- 组合逻辑：`" << c.logic << "`\n\n";
    o << "## 外设组件\n\n| 组件 | 说明 | 引脚 | 参数 |\n|---|---|---|---|\n";
    for (const auto& comp : spec.components) {
        std::string pins;
        if (comp.pins.is_object()) {
            for (auto it = comp.pins.begin(); it != comp.pins.end(); ++it) {
                if (!pins.empty()) pins += "，";
                pins += it.key() + "=";
                pins += it.value().is_string() ? it.value().get<std::string>()
                                               : it.value().dump();
            }
        }
        std::string params;
        if (comp.params.is_object()) {
            for (auto it = comp.params.begin(); it != comp.params.end(); ++it) {
                if (!params.empty()) params += "，";
                params += it.key() + "=";
                params += it.value().is_string() ? it.value().get<std::string>()
                                                 : it.value().dump();
            }
        }
        o << "| " << comp.name << "（" << comp.id << "） | "
          << (comp.resources.is_object() ? comp.resources.value("note", "") : "") << " | "
          << pins << " | " << params << " |\n";
    }
    o << "\n## 引脚分配\n\n| 信号 | 引脚 | 说明 |\n|---|---|---|\n";
    if (c.led) o << "| LED | " << c.led_pin << " | 推挽输出"
                 << (c.led_active_low ? "（低电平点亮）" : "（高电平点亮）") << " |\n";
    if (c.key) o << "| 按键 | " << c.key_pin << " | "
                 << (c.exti ? "下拉输入 + EXTI 上升沿中断，软件消抖 20ms" : "下拉输入，轮询") << " |\n";
    if (c.uart) o << "| USART TX | " << c.uart_tx << " | " << c.uart_inst << " 复用推挽 |\n"
                   << "| USART RX | " << c.uart_rx << " | " << c.uart_inst << " 浮空/上拉输入 |\n";
    if (c.pwm) o << "| PWM | " << c.pwm_pin << " | " << c.pwm_inst
                 << " CH" << c.pwm_channel << " 复用推挽 |\n";
    o << "\n## 关键参数\n\n";
    o << "| 参数 | 值 |\n|---|---|\n";
    o << "| 闪烁/事件周期 | " << c.period_ms << " ms |\n";
    if (c.timer) o << "| 定时器 | " << c.timer_inst << "（PSC=" << c.timer_psc
                   << "，ARR=" << c.timer_arr << "，TIMxCLK=72MHz） |\n";
    if (c.uart) o << "| 串口 | " << c.uart_inst << " / " << c.baudrate << " 8N1 |\n";
    if (c.pwm) o << "| PWM | " << c.pwm_freq << " Hz，初始占空比 " << c.pwm_duty
                 << "%（PSC=" << c.pwm_psc << "，ARR=" << c.pwm_arr << "） |\n";
    o << "\n## 工程结构\n\n```\nCore/Inc/mwb_config.h    外设与引脚配置\n"
         "Core/Inc/mwb_periph.h    驱动接口\nCore/Src/mwb_periph.c    初始化/中断/驱动实现\n"
         "Core/Src/main.c          应用逻辑\n```\n";
    o << "\n## 构建与验证\n\n工程会交给 MiniEmbedBuddy 真实编译系统（arm-none-eabi-gcc + "
         "STM32CubeF1）编译链接，产出 ELF/HEX/BIN/MAP。\n\n"
         "> 编译通过 ≠ 已烧录或真机验证；烧录与真机验证需自行完成。\n";
    return o.str();
}

// ---------------- 平台后端 ----------------
class Stm32F1Backend : public PlatformBackend {
public:
    std::string id() const override { return "stm32f1"; }
    std::string display_name() const override { return "STM32F103 标准外设库（SPL / Keil）"; }

    bool match(const std::string& mcu) const override {
        std::string u = mcu;
        std::transform(u.begin(), u.end(), u.begin(),
                       [](unsigned char c) { return (char)std::toupper(c); });
        return u.find("STM32F1") != std::string::npos;
    }

    json capabilities() const override {
        json pins = json::array();
        for (char port : {'A'}) for (int i = 0; i <= 15; ++i)
            pins.push_back(std::string("P") + port + std::to_string(i));
        for (int i : {0, 1, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15})
            pins.push_back("PB" + std::to_string(i));
        for (int i = 13; i <= 15; ++i) pins.push_back("PC" + std::to_string(i));

        json usart = json::array();
        for (const auto& u : kUsarts)
            usart.push_back(json{{"instance", u.inst}, {"tx", u.tx}, {"rx", u.rx}});
        json pwm = json::array();
        for (const auto& p : kPwmPins)
            pwm.push_back(json{{"instance", p.tim}, {"channel", p.channel}, {"pin", p.pin}});

        return json{
            {"platform", "stm32f1"},
            {"mcu", "STM32F103C8T6"},
            {"core", "Cortex-M3"},
            {"flash_kb", 64}, {"ram_kb", 20},
            {"system_clock_hz", 72000000},
            {"timer_clock_hz", 72000000},
            {"pins", pins},
            {"usart", usart},
            {"pwm", pwm},
            {"timer_instances", json::array({"TIM2", "TIM3", "TIM4"})},
            {"constraints", json::array({
                "PA13/PA14 为 SWD 调试口，不分配为普通 GPIO",
                "PB2 为 BOOT1，不分配",
                "PA15/PB3/PB4 为 JTAG 复用，作 GPIO 需关闭 JTAG",
                "PC13 驱动能力约 3mA，仅适合小电流负载",
                "USART1=PA9/PA10，USART2=PA2/PA3，USART3=PB10/PB11",
                "TIM2/TIM3/TIM4 为 16 位定时器，TIMxCLK=72MHz"
            })}
        };
    }

    bool assign(ComponentSpec& spec, std::vector<PeriphIssue>& issues) override {
        Allocator alloc(issues);
        Cfg c;
        c.logic = spec.logic;
        if (spec.params.is_object()) {
            c.period_ms = spec.params.value("period_ms", 500);
            c.baudrate = spec.params.value("baudrate", 115200);
            c.pwm_freq = spec.params.value("pwm_freq_hz", 1000);
            c.pwm_duty = spec.params.value("pwm_duty_pct", 50);
        }
        // 用户显式指定引脚（可选）
        json user_pins = json::object();
        if (spec.params.is_object() && spec.params.contains("pins") &&
            spec.params["pins"].is_object())
            user_pins = spec.params["pins"];

        // 1) LED
        if (auto* led = spec.find("gpio_out")) {
            c.led = true;
            std::string pin = user_pins.value("led", led->params.value("pin", "PC13"));
            if (alloc.claim(pin, "LED", "输出", &c.led_pin)) {
                led->pins["led"] = pin;
                led->params["pin"] = pin;
                led->params["active_low"] = (pin == "PC13");
                led->resources = json{{"gpio", pin}, {"clock", "APB2 GPIO"}};
                c.led_active_low = (pin == "PC13");
            }
        }
        // 2) 按键
        if (auto* key = spec.find("gpio_in")) {
            c.key = true;
            std::string pin = user_pins.value("key", key->params.value("pin", "PB5"));
            if (alloc.claim(pin, "按键", "输入", &c.key_pin)) {
                key->pins["key"] = pin;
                key->params["pin"] = pin;
                key->resources = json{{"gpio", pin}, {"clock", "APB2 GPIO"}};
            }
        }
        // 3) EXTI
        if (auto* exti = spec.find("exti")) {
            c.exti = true;
            PinRef kp = parse_pin(c.key_pin);
            exti->pins["key"] = c.key_pin;
            exti->resources = json{{"exti_line", exti_line(kp)},
                                   {"irq", exti_irq(kp)},
                                   {"note", "EXTI 线号 = 引脚号"}};
        }
        // 4) USART
        if (auto* uart = spec.find("usart")) {
            c.uart = true;
            std::string inst = uart->params.value("instance", "USART1");
            bool found = false;
            for (const auto& u : kUsarts) {
                if (inst == u.inst) { found = true; break; }
            }
            if (!found) {
                alloc.err("PERIPH_INVALID", "STM32F103 不支持的串口实例: " + inst,
                          "可用 USART1（PA9/PA10）、USART2（PA2/PA3）、USART3（PB10/PB11）");
                return false;
            }
            std::string tx = user_pins.value("tx", "");
            std::string rx = user_pins.value("rx", "");
            for (const auto& u : kUsarts) {
                if (inst != u.inst) continue;
                if (tx.empty()) tx = u.tx;
                if (rx.empty()) rx = u.rx;
                if (tx != u.tx || rx != u.rx) {
                    alloc.err("PIN_MUX", inst + " 的引脚与复用映射不匹配（要求 TX=" +
                                             std::string(u.tx) + "，RX=" + u.rx + "）",
                              "使用该串口的默认引脚，或改用对应的 USART 实例");
                    return false;
                }
                break;
            }
            if (alloc.claim(tx, "USART TX", "复用推挽", &c.uart_tx) &&
                alloc.claim(rx, "USART RX", "复用输入", &c.uart_rx)) {
                uart->pins["tx"] = tx;
                uart->pins["rx"] = rx;
                uart->params["instance"] = inst;
                uart->params["baudrate"] = uart->params.value("baudrate", c.baudrate);
                uart->resources = json{{"peripheral", inst},
                                       {"tx", tx}, {"rx", rx},
                                       {"irq", usart_irq(inst)},
                                       {"clock", "APB2/APB1"}};
            } else {
                return false;
            }
        }
        // 5) 定时器
        if (auto* timer = spec.find("timer")) {
            c.timer = true;
            std::string inst = timer->params.value("instance", "TIM2");
            if (!valid_timer_instance(inst)) {
                alloc.err("PERIPH_INVALID", "不支持的基础定时器实例: " + inst,
                          "可用 TIM2 / TIM3 / TIM4（16 位定时器）");
                return false;
            }
            int psc = 0, arr = 0;
            int period = timer->params.value("period_ms", c.period_ms);
            if (!compute_timer_ticks(period, psc, arr)) {
                alloc.err("PARAM_INVALID",
                          "定时周期 " + std::to_string(period) + "ms 无法用 16 位定时器实现",
                          "请把周期设为 1~32768 ms");
                return false;
            }
            timer->params["instance"] = inst;
            timer->params["period_ms"] = period;
            timer->params["psc"] = psc;
            timer->params["arr"] = arr;
            timer->resources = json{{"peripheral", inst}, {"irq", timer_irq(inst)},
                                    {"clock_hz", 72000000}, {"note", "72MHz/(PSC+1)"}};
            c.timer_inst = inst;
            c.period_ms = period;
        }
        // 6) PWM
        if (auto* pwm = spec.find("pwm")) {
            c.pwm = true;
            std::string inst = pwm->params.value("instance", "TIM3");
            int ch = pwm->params.value("channel", 1);
            const PwmMap* hit = nullptr;
            for (const auto& p : kPwmPins)
                if (inst == p.tim && ch == p.channel) { hit = &p; break; }
            if (!hit) {
                alloc.err("PIN_MUX", "PWM 实例/通道组合不合法: " + inst + " CH" + std::to_string(ch),
                          "TIM3 CH1=PA6、CH2=PA7、CH3=PB0、CH4=PB1；TIM2/TIM4 同理见能力表");
                return false;
            }
            std::string pin = user_pins.value("pwm", hit->pin);
            if (pin != hit->pin) {
                alloc.err("PIN_MUX", "PWM 引脚与复用映射不匹配：" + inst + " CH" +
                                         std::to_string(ch) + " 只能使用 " + hit->pin,
                          "使用默认 PWM 引脚 " + std::string(hit->pin));
                return false;
            }
            int psc = 0, arr = 0;
            int freq = pwm->params.value("freq_hz", c.pwm_freq);
            if (!compute_pwm_ticks(freq, psc, arr)) {
                alloc.err("PARAM_INVALID", "PWM 频率 " + std::to_string(freq) + " Hz 无法实现",
                          "建议频率 2Hz~500kHz");
                return false;
            }
            if (alloc.claim(pin, "PWM", "复用推挽", &c.pwm_pin)) {
                pwm->pins["pwm"] = pin;
                pwm->params["instance"] = inst;
                pwm->params["channel"] = ch;
                pwm->params["freq_hz"] = freq;
                pwm->params["psc"] = psc;
                pwm->params["arr"] = arr;
                pwm->resources = json{{"peripheral", inst},
                                      {"channel", ch}, {"pin", pin},
                                      {"clock_hz", 72000000}};
                c.pwm_inst = inst;
                c.pwm_channel = ch;
                c.pwm_freq = freq;
            }
        }

        // 资源冲突：同一定时器既做基础定时又做 PWM
        if (c.timer && c.pwm && c.timer_inst == c.pwm_inst) {
            alloc.err("PERIPH_CONFLICT",
                      c.timer_inst + " 同时被基础定时器与 PWM 组件占用",
                      "为 PWM 换一个定时器（例如 TIM3），或把基础定时改为其它 TIMx");
        }
        spec.params["period_ms"] = c.period_ms;
        spec.params["baudrate"] = c.baudrate;
        spec.params["pwm_freq_hz"] = c.pwm_freq;
        spec.params["pwm_duty_pct"] = c.pwm_duty;
        spec.issues = json::array();
        for (const auto& i : issues) spec.issues.push_back(i.to_json());
        bool has_error = false;
        for (const auto& i : issues) if (i.severity == "error") has_error = true;
        return !has_error;
    }

    std::vector<PeriphIssue> validate(const ComponentSpec& spec) const override {
        std::vector<PeriphIssue> issues;
        Cfg c = resolve_cfg(spec);
        if (spec.mcu.empty()) {
            issues.push_back({"error", "MCU_INVALID", "未指定 MCU 型号", "指定 STM32F103C8T6"});
            return issues;
        }
        // 依赖关系
        if (spec.has("exti") && !spec.has("gpio_in"))
            issues.push_back({"error", "DEP_MISSING", "EXTI 组件依赖 gpio_in（按键输入）",
                              "同时添加 gpio_in 组件"});
        // 引脚合法性/冲突
        std::map<std::string, std::string> used;
        auto check_pin = [&](const std::string& pin, const std::string& who) {
            PinRef p = parse_pin(pin);
            if (!p.valid || !pin_exists_on_chip(p)) {
                issues.push_back({"error", "PIN_INVALID",
                                  who + " 使用了 STM32F103C8T6 不存在的引脚 " + pin,
                                  "可用 PA0-PA15、PB0/PB1、PB3-PB15、PC13-PC15"});
                return;
            }
            if (pin_is_swd(p))
                issues.push_back({"error", "PIN_RESERVED", pin + " 为 SWD 调试口，不可占用",
                                  "更换引脚"});
            if (pin_is_jtag(p))
                issues.push_back({"warning", "PIN_JTAG", pin + " 为 JTAG 复用引脚",
                                  "作 GPIO 前需关闭 JTAG"});
            auto it = used.find(pin);
            if (it != used.end()) {
                issues.push_back({"error", "PIN_CONFLICT",
                                  "引脚冲突：" + pin + " 同时被 " + it->second + " 与 " + who + " 使用",
                                  "为其中一个外设更换引脚"});
            } else {
                used[pin] = who;
            }
        };
        if (c.led) check_pin(c.led_pin, "LED");
        if (c.key) check_pin(c.key_pin, "按键");
        if (c.uart) { check_pin(c.uart_tx, "USART TX"); check_pin(c.uart_rx, "USART RX"); }
        if (c.pwm) check_pin(c.pwm_pin, "PWM");
        // 串口复用映射
        if (c.uart) {
            bool ok = false;
            for (const auto& u : kUsarts) {
                if (c.uart_inst == u.inst) {
                    ok = (c.uart_tx == u.tx && c.uart_rx == u.rx);
                    break;
                }
            }
            if (!ok)
                issues.push_back({"error", "PIN_MUX",
                                  c.uart_inst + " 的 TX/RX 引脚与芯片复用表不符",
                                  "USART1=PA9/PA10，USART2=PA2/PA3，USART3=PB10/PB11"});
        }
        // PWM 引脚复用
        if (c.pwm) {
            bool ok = false;
            for (const auto& p : kPwmPins)
                if (c.pwm_inst == p.tim && c.pwm_channel == p.channel && c.pwm_pin == p.pin)
                    ok = true;
            if (!ok)
                issues.push_back({"error", "PIN_MUX",
                                  "PWM 引脚与定时器通道复用表不符",
                                  "例如 TIM3 CH1=PA6、TIM2 CH1=PA0、TIM4 CH1=PB6"});
        }
        // 中断/外设资源
        if (c.timer && c.pwm && c.timer_inst == c.pwm_inst)
            issues.push_back({"error", "PERIPH_CONFLICT",
                              c.timer_inst + " 被基础定时器与 PWM 同时占用",
                              "改用不同 TIMx"});
        // 时钟/参数
        if (c.timer) {
            int psc = 0, arr = 0;
            if (!compute_timer_ticks(c.period_ms, psc, arr))
                issues.push_back({"error", "CLOCK_CONFLICT",
                                  "定时周期 " + std::to_string(c.period_ms) +
                                      "ms 超出 16 位定时器能力",
                                  "把周期设为 1~32768 ms"});
        }
        if (c.pwm) {
            int psc = 0, arr = 0;
            if (!compute_pwm_ticks(c.pwm_freq, psc, arr))
                issues.push_back({"error", "CLOCK_CONFLICT",
                                  "PWM 频率 " + std::to_string(c.pwm_freq) +
                                      "Hz 无法由 72MHz 分频得到",
                                  "建议 2Hz~500kHz"});
        }
        if (c.baudrate < 1200 || c.baudrate > 4608000)
            issues.push_back({"warning", "PARAM_INVALID", "波特率超出常规范围",
                              "建议 9600~921600"});
        return issues;
    }

    GeneratedProject generate(const ComponentSpec& spec) const override {
        return spl_project(resolve_cfg(spec), spec);
    }
};

} // namespace

// ============================================================
// 平台注册 / 查询
// ============================================================
PlatformBackend* find_platform(const std::string& mcu) {
    static Stm32F1Backend stm32f1;
    if (stm32f1.match(mcu)) return &stm32f1;
    // ESP32 / NXP / TI：实现 PlatformBackend 后在此注册即可
    return nullptr;
}

json platform_list_json() {
    json arr = json::array();
    json f1 = json{{"id", "stm32f1"}, {"name", "STM32F1 系列（HAL）"},
                   {"mcu", "STM32F103C8T6"}, {"implemented", true}};
    arr.push_back(f1);
    arr.push_back(json{{"id", "esp32"}, {"name", "ESP32（预留）"}, {"implemented", false}});
    arr.push_back(json{{"id", "nxp"}, {"name", "NXP（预留）"}, {"implemented", false}});
    arr.push_back(json{{"id", "ti"}, {"name", "TI（预留）"}, {"implemented", false}});
    return arr;
}

json component_library_json() { return ComponentLibrary::instance().list(); }

json peripherals_json(const std::string& mcu) {
    json out{{"platforms", platform_list_json()},
             {"components", component_library_json()}};
    PlatformBackend* b = find_platform(mcu);
    if (b) {
        out["capabilities"] = b->capabilities();
        out["matched_platform"] = b->id();
    } else {
        out["capabilities"] = json::object();
        out["matched_platform"] = "";
        out["note"] = "该 MCU 暂无组件化平台后端，将回退到通用模板生成";
    }
    return out;
}

// ============================================================
// 需求 → 组件
// ============================================================
bool build_component_spec(const std::string& mcu, const std::string& platform,
                          const json& features, const json& params,
                          const std::string& input, ComponentSpec& out) {
    if (platform != "stm32") return false;
    if (!find_platform(mcu)) return false;

    std::set<std::string> feats;
    if (features.is_array()) {
        for (const auto& f : features)
            if (f.is_string()) feats.insert(f.get<std::string>());
    }
    // 旧模板负责的外设，继续交给原生成器
    if (feats.count("dht11") || feats.count("buzzer") || feats.count("motor")) return false;

    bool led = feats.count("led") > 0;
    bool key = feats.count("key") > 0;
    bool uart = feats.count("usart") > 0 || feats.count("uart") > 0;
    bool timer = feats.count("timer") > 0;
    bool pwm = feats.count("pwm") > 0;
    if (!led && !key && !uart && !timer && !pwm) return false;

    std::string low = lower(input);
    bool key_exti = !(contains(low, "轮询") || contains(low, "查询") || contains(low, "poll"));
    if (key && led && coursework_key_hold_text(input)) key_exti = false;
    bool want_report = contains(low, "状态") || contains(low, "打印") ||
                       contains(low, "输出") || contains(low, "上报") ||
                       contains(low, "串口");

    ComponentSpec spec;
    spec.platform = platform;
    spec.mcu = mcu;

    // 逻辑组合
    if (pwm) {
        spec.logic = "pwm_sweep";
    } else if (key && led && coursework_key_hold_text(input)) {
        spec.logic = "key_hold";
    } else if (key && led) {
        if (!key_exti) spec.logic = (uart && want_report) ? "poll_toggle_report" : "poll_toggle";
        else spec.logic = (uart && want_report) ? "exti_toggle_report" : "exti_toggle";
    } else if (key && !led) {
        // 按键需要被控对象：当前仅支持按键控制 LED
        return false;
    } else if (led && timer) {
        spec.logic = "timer_blink";
    } else if (led) {
        spec.logic = "blink";
    } else if (uart && coursework_usart_periodic_text(input)) {
        spec.logic = "usart_periodic";
    } else if (uart) {
        spec.logic = "usart_only";
    } else {
        spec.logic = "manual";
    }

    // 周期/串口参数（保留调用方传入的 pins 等覆盖项）
    json final_params = params.is_object() ? params : json::object();
    int period = 500;
    if (final_params.contains("period_ms") && final_params["period_ms"].is_number())
        period = final_params["period_ms"].get<int>();
    int baud = 115200;
    if (final_params.contains("baudrate") && final_params["baudrate"].is_number())
        baud = final_params["baudrate"].get<int>();
    // 从文本补充
    std::smatch m;
    if (std::regex_search(input, m, std::regex("(\\d+)\\s*ms"))) period = std::stoi(m[1].str());
    else if (std::regex_search(input, m, std::regex("(\\d+)\\s*s\\b"))) period = std::stoi(m[1].str()) * 1000;
    else period = static_cast<int>(coursework_period_ms(input, period));
    if (std::regex_search(input, m, std::regex("(\\d{4,7})\\s*(?:bps|baud|波特)", std::regex::icase)))
        baud = std::stoi(m[1].str());
    else if (std::regex_search(input, m, std::regex("波特率\\s*[:：]?\\s*(\\d{4,7})")))
        baud = std::stoi(m[1].str());
    int pwm_freq = 1000, pwm_duty = 50;
    if (std::regex_search(input, m, std::regex("(\\d+)\\s*kHz", std::regex::icase)))
        pwm_freq = std::stoi(m[1].str()) * 1000;
    else if (std::regex_search(input, m, std::regex("(\\d+)\\s*Hz", std::regex::icase)))
        pwm_freq = std::stoi(m[1].str());
    if (std::regex_search(input, m, std::regex("(\\d+)\\s*%")))
        pwm_duty = std::stoi(m[1].str());
    if (pwm_duty < 0) pwm_duty = 0;
    if (pwm_duty > 100) pwm_duty = 100;

    std::string uart_inst = "USART1";
    if (std::regex_search(input, m, std::regex("USART\\s*([123])", std::regex::icase)))
        uart_inst = "USART" + m[1].str();
    else if (std::regex_search(input, m, std::regex("串口\\s*([123])")))
        uart_inst = "USART" + m[1].str();

    const auto& lib = ComponentLibrary::instance();
    auto push = [&](const std::string& id, const std::string& role) {
        const ComponentDef* def = lib.find(id);
        ComponentInstance inst;
        inst.id = id;
        inst.name = def ? def->name : id;
        inst.role = role;
        if (def) inst.params = def->defaults;
        spec.components.push_back(inst);
    };

    if (led) push("gpio_out", "led");
    if (key) push("gpio_in", "key");
    if (key && key_exti) push("exti", "key");
    if (uart) {
        push("usart", "console");
        spec.components.back().params["instance"] = uart_inst;
        spec.components.back().params["baudrate"] = baud;
    }
    if (timer) {
        push("timer", "tick");
        spec.components.back().params["period_ms"] = period;
    }
    if (pwm) {
        push("pwm", "pwm");
        spec.components.back().params["freq_hz"] = pwm_freq;
        spec.components.back().params["duty_pct"] = pwm_duty;
    }

    spec.params = final_params;
    spec.params["period_ms"] = period;
    spec.params["baudrate"] = baud;
    if (spec.logic == "usart_periodic" &&
        (!spec.params.contains("text") || !spec.params["text"].is_string() ||
         spec.params["text"].get<std::string>().empty()))
        spec.params["text"] = coursework_payload(input);
    spec.params["pwm_freq_hz"] = pwm_freq;
    spec.params["pwm_duty_pct"] = pwm_duty;
    out = spec;
    return true;
}

// ============================================================
// 便捷封装
// ============================================================
bool assign_component_pins(ComponentSpec& spec, std::vector<PeriphIssue>& issues) {
    PlatformBackend* b = find_platform(spec.mcu);
    if (!b) {
        issues.push_back({"error", "PLATFORM_UNSUPPORTED",
                          "MCU " + spec.mcu + " 暂无组件化平台后端",
                          "使用 STM32F103C8T6，或改用模板生成"});
        return false;
    }
    return b->assign(spec, issues);
}

std::vector<PeriphIssue> validate_component_spec(const ComponentSpec& spec) {
    PlatformBackend* b = find_platform(spec.mcu);
    if (!b) {
        return {{"error", "PLATFORM_UNSUPPORTED",
                 "MCU " + spec.mcu + " 暂无组件化平台后端", "使用 STM32F103C8T6"}};
    }
    return b->validate(spec);
}

ComponentSpec component_spec_from_json(const json& spec) {
    ComponentSpec s;
    if (!spec.is_object()) return s;
    s.platform = spec.value("platform", "stm32");
    s.mcu = spec.value("mcu", "STM32F103C8T6");
    s.logic = spec.value("logic", "manual");
    if (spec.contains("params") && spec["params"].is_object()) s.params = spec["params"];
    if (spec.contains("components") && spec["components"].is_array()) {
        for (const auto& c : spec["components"]) {
            if (!c.is_object()) continue;
            ComponentInstance inst;
            inst.id = c.value("id", "");
            if (inst.id.empty()) continue;
            inst.name = c.value("name", inst.id);
            inst.role = c.value("role", "");
            if (c.contains("params") && c["params"].is_object()) inst.params = c["params"];
            if (c.contains("pins") && c["pins"].is_object()) inst.pins = c["pins"];
            if (c.contains("resources") && c["resources"].is_object()) inst.resources = c["resources"];
            s.components.push_back(inst);
        }
    }
    return s;
}

GeneratedProject generate_from_spec(const ComponentSpec& spec) {    PlatformBackend* b = find_platform(spec.mcu);
    if (!b) return GeneratedProject{};
    ComponentSpec copy = spec;
    bool has_pins = false;
    for (const auto& comp : copy.components)
        if (comp.pins.is_object() && !comp.pins.empty()) has_pins = true;
    if (!has_pins) {
        std::vector<PeriphIssue> issues;
        b->assign(copy, issues);
    }
    return b->generate(copy);
}

#include "tb6612_codegen.inc"

GeneratedProject package_stm32_spl_sources(const std::map<std::string,std::string>& files) {
    Cfg cfg;
    ComponentSpec spec;
    auto project = spl_project(cfg,spec);
    for (const auto& f : files) {
        auto content=f.second;
        if (!content.empty() && content.back()!='\n') content+='\n';
        project.files[f.first]=std::move(content);
    }
    auto& config=project.files["Core/Inc/stm32f10x_conf.h"];
    for (const auto& driver : spl_driver_dependencies(project.files)) {
        const std::string include="#include \"stm32f10x_"+driver+".h\"\n";
        if (config.find(include)==std::string::npos) {
            const auto end=config.rfind("#endif");
            if (end==std::string::npos) config+=include;
            else config.insert(end,include);
        }
    }
    project.files["Keil/MiniEmbedBuddy.uvprojx"]=spl_keil(project.files);
    return project;
}

GeneratedProject generate_stm32_spl_template(const json& spec) {
    Cfg cfg;
    cfg.logic = "blink";
    const auto params = spec.value("params", json::object());
    cfg.period_ms = params.value("period_ms", 500);
    cfg.threshold = params.value("threshold", 35.0);
    for (const auto& a : spec.value("assigns", json::array())) {
        std::string name = lower(a.value("name", ""));
        const auto p = a.value("pin", "");
        if (!pin_exists_on_chip(parse_pin(p))) return GeneratedProject{};
        if (name == "led") { cfg.led = true; cfg.led_pin = p; cfg.led_active_low = (p == "PC13"); }
        else if (name == "key") { cfg.key = true; cfg.key_pin = p; cfg.logic = "poll_toggle"; }
        else if (name == "dht11") { cfg.dht = true; cfg.dht_pin = p; cfg.logic = "temperature_alarm"; }
        else if (name == "buzzer") { cfg.buzzer = true; cfg.buzzer_pin = p; }
        else if (name.find("usart") != std::string::npos || name.find("uart") != std::string::npos) {
            cfg.uart = true;
            if (name.find("tx") != std::string::npos) cfg.uart_tx = p;
            if (name.find("rx") != std::string::npos) cfg.uart_rx = p;
            std::smatch um;
            if (std::regex_search(name, um, std::regex("usart([123])")))
                cfg.uart_inst = "USART" + um[1].str();
        }
    }
    const std::string requested = spec.value("logic", "");
    if (requested == "buzzer_drive" || requested == "dht_print" ||
        requested == "usart_periodic" || requested == "key_hold" || requested == "key_toggle")
        cfg.logic = requested == "key_toggle" ? "poll_toggle" : requested;
    cfg.serial_text = coursework_sanitize_text(spec.value("params", json::object()).value("text", "hello"));
    if (cfg.logic == "key_hold") cfg.exti = false;
    if (!cfg.led && !cfg.dht && !cfg.key && !cfg.buzzer && !cfg.uart) return GeneratedProject{};
    ComponentSpec components;
    components.params = params;
    components.logic = cfg.logic;
    return spl_project(cfg, components);
}

json assigns_from_spec(const ComponentSpec& spec) {
    json arr = json::array();
    Cfg c = resolve_cfg(spec);
    if (c.led) {
        bool flag_present = false;
        for (const auto& comp : spec.components)
            if (comp.id == "gpio_out" && comp.params.is_object() && comp.params.contains("active_low"))
                flag_present = true;
        // Same rule as firmware: an explicit active_low flag wins; otherwise PC13
        // is the Blue Pill onboard LED and lights on low.
        const bool low = flag_present ? c.led_active_low : c.led_pin == "PC13";
        arr.push_back({{"name", "LED"}, {"pin", c.led_pin}, {"type", "digital"},
                       {"voltage", "3.3V"}, {"load", "low"},
                       {"active_low", low},
                       {"device_pin", low ? "K" : "ANODE"},
                       {"desc", std::string("LED 输出（限流电阻 220Ω~1kΩ，") +
                                    (low ? "低电平点亮）" : "高电平点亮）")}});
    }
    if (c.key) {
        arr.push_back({{"name", "KEY"}, {"pin", c.key_pin}, {"type", "digital"},
                       {"voltage", "3.3V"}, {"load", "low"},
                       {"device_pin", "SIG"},
                       {"desc", c.logic == "key_hold"
                                     ? "按键（下拉，按住高电平点亮 LED，松开熄灭）"
                                     : (c.exti ? "按键（下拉，按下高电平，EXTI 上升沿）"
                                               : "按键（下拉，按下高电平，轮询）")}});
    }
    if (c.uart) {
        arr.push_back({{"name", c.uart_inst + "_TX"}, {"pin", c.uart_tx}, {"type", "uart"},
                       {"voltage", "3.3V"}, {"load", "low"},
                       {"device_pin", "RX"}, {"desc", "串口发送（接 USB-TTL 的 RX）"}});
        arr.push_back({{"name", c.uart_inst + "_RX"}, {"pin", c.uart_rx}, {"type", "uart"},
                       {"voltage", "3.3V"}, {"load", "low"},
                       {"device_pin", "TX"}, {"desc", "串口接收（接 USB-TTL 的 TX）"}});
    }
    if (c.pwm) {
        arr.push_back({{"name", "PWM"}, {"pin", c.pwm_pin}, {"type", "pwm"},
                       {"voltage", "3.3V"}, {"load", "low"},
                       {"device_pin", "SIG"}, {"desc", c.pwm_inst + " CH" +
                                                          std::to_string(c.pwm_channel) + " 输出"}});
    }
    return arr;
}

} // namespace mwb
