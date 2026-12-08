#pragma once
// ============================================================
// 外设组件库 + MCU 平台适配层
//
// 设计目标：
//  - 把"固定模板生成"升级为"外设组件自由组合"
//  - 每个外设是独立组件：配置参数、依赖、引脚/外设/中断/时钟资源、
//    初始化代码、驱动接口、文档说明
//  - 平台适配接口（PlatformBackend）为 ESP32 / NXP / TI 预留扩展点
//  - 组合结果交给真实编译系统验证（build.h），而不是靠大模型判断
// ============================================================
#include "common.h"
#include <map>
#include <string>
#include <vector>

namespace mwb {

// ------------------------------------------------------------
// 资源/配置问题（带原因与修改建议）
// ------------------------------------------------------------
struct PeriphIssue {
    std::string severity;   // error / warning
    std::string code;       // PIN_INVALID / PIN_CONFLICT / PIN_RESERVED / PIN_MUX /
                            // PERIPH_CONFLICT / IRQ_CONFLICT / CLOCK_CONFLICT / PARAM_INVALID
    std::string message;
    std::string suggestion;
    json to_json() const;
};

// ------------------------------------------------------------
// 组件实例（需求解析 + 平台分配后的结果）
// ------------------------------------------------------------
struct ComponentInstance {
    std::string id;          // gpio_out / gpio_in / exti / usart / timer / pwm
    std::string name;        // 中文名
    std::string role;        // led / key / console / tick / pwm
    json params = json::object();
    json pins = json::object();       // 角色 -> 引脚，如 {"led": "PC13"}
    json resources = json::object();  // 外设/中断/时钟占用
    json to_json() const;
};

struct ComponentSpec {
    std::string platform = "stm32";
    std::string mcu = "STM32F103C8T6";
    std::string logic;                // blink / timer_blink / exti_toggle /
                                      // exti_toggle_report / poll_toggle / poll_toggle_report /
                                      // pwm_sweep / usart_only / manual
    std::vector<ComponentInstance> components;
    json params = json::object();     // period_ms / baudrate / pwm_freq_hz / pwm_duty_pct
    json issues = json::array();      // 最近一次校验结果（供前端/工具展示）

    ComponentInstance* find(const std::string& id);
    const ComponentInstance* find(const std::string& id) const;
    bool has(const std::string& id) const;
    json to_json() const;
};

// ------------------------------------------------------------
// 组件定义（组件库元数据）
// ------------------------------------------------------------
struct ComponentDef {
    std::string id;
    std::string name;
    std::string category;      // gpio / interrupt / serial / timer
    std::string description;
    std::vector<std::string> depends_on;
    json defaults = json::object();
    json resources = json::array();   // 展示用资源占用说明
};

class ComponentLibrary {
public:
    static ComponentLibrary& instance();
    void add(const ComponentDef& def);
    const ComponentDef* find(const std::string& id) const;
    json list() const;
    std::vector<std::string> ids() const;
private:
    ComponentLibrary() = default;
    std::map<std::string, ComponentDef> defs_;
};

// ------------------------------------------------------------
// 生成结果
// ------------------------------------------------------------
struct GeneratedProject {
    std::map<std::string, std::string> files;   // 相对路径 -> 内容
    std::string summary;
    json meta = json::object();
};

// ------------------------------------------------------------
// 平台适配接口（ESP32 / NXP / TI 未来实现同一接口即可接入）
// ------------------------------------------------------------
class PlatformBackend {
public:
    virtual ~PlatformBackend() = default;
    virtual std::string id() const = 0;               // stm32f1
    virtual std::string display_name() const = 0;
    virtual bool match(const std::string& mcu) const = 0;
    virtual json capabilities() const = 0;            // 引脚表 / 外设表 / 约束
    virtual bool assign(ComponentSpec& spec, std::vector<PeriphIssue>& issues) = 0;
    virtual std::vector<PeriphIssue> validate(const ComponentSpec& spec) const = 0;
    virtual GeneratedProject generate(const ComponentSpec& spec) const = 0;
};

PlatformBackend* find_platform(const std::string& mcu);
json platform_list_json();
json component_library_json();

// ------------------------------------------------------------
// 需求 → 组件组合
//   features：规则/大模型解析出的外设标记（led/key/usart/timer/pwm/...）
//   返回 false 表示该需求走原有模板生成器（DHT11/蜂鸣器/电机/Arduino 等）
// ------------------------------------------------------------
bool build_component_spec(const std::string& mcu, const std::string& platform,
                          const json& features, const json& params,
                          const std::string& input, ComponentSpec& out);

// 便捷封装
bool assign_component_pins(ComponentSpec& spec, std::vector<PeriphIssue>& issues);
std::vector<PeriphIssue> validate_component_spec(const ComponentSpec& spec);
GeneratedProject generate_from_spec(const ComponentSpec& spec);

// SPL fallback for LED/key/DHT11+buzzer specifications outside the component path.
GeneratedProject generate_stm32_spl_template(const json& spec);
GeneratedProject generate_tb6612_project(const json& spec);
GeneratedProject package_stm32_spl_sources(const std::map<std::string,std::string>& files);

// 从 spec JSON（spec.components/spec.logic/spec.params）还原组件组合
ComponentSpec component_spec_from_json(const json& spec);

// 组件 → 前端接线图数据（name/pin/device_pin/desc/active_low）
json assigns_from_spec(const ComponentSpec& spec);

// 供 /api/peripherals：某 MCU 的平台能力 + 组件库
json peripherals_json(const std::string& mcu);

} // namespace mwb
