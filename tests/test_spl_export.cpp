#include "periph.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace mwb;
namespace fs = std::filesystem;

static void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

static void check_and_export(const GeneratedProject& p, const std::string& name) {
    require(p.files.count("README.md"), name + ": README missing");
    require(p.files.count("Keil/MiniEmbedBuddy.uvprojx"), name + ": Keil project missing");
    require(p.files.count("Core/Src/board.c"), name + ": board.c missing");
    require(p.files.count("Core/Src/main.c"), name + ": main.c missing");
    require(p.meta.value("framework", "") == "spl", name + ": framework mismatch");
    for (const auto& file : p.files) {
        const auto& n = file.first;
        if (n.size() > 2 && (n.substr(n.size() - 2) == ".c" || n.substr(n.size() - 2) == ".h")) {
            require(file.second.find("HAL_") == std::string::npos, name + ": HAL call found in " + n);
            require(file.second.find("{{") == std::string::npos, name + ": unresolved placeholder in " + n);
        }
        const fs::path path = fs::path("output/spl_regression") / name / n;
        fs::create_directories(path.parent_path());
        std::ofstream f(path, std::ios::binary); f << file.second;
        require(f.good(), "write failed: " + path.string());
    }
    std::cout << "PASS " << name << " : " << p.files.size() << " files\n";
}

int main() {
    try {
        for (const auto& sc : std::vector<std::pair<std::string, json>>{
            {"led", json::array({"led"})},
            {"key_uart", json::array({"led", "key", "usart"})},
            {"timer_pwm_uart", json::array({"led", "timer", "pwm", "usart"})}
        }) {
            ComponentSpec spec;
            require(build_component_spec("STM32F103C8T6", "stm32", sc.second,
                json{{"period_ms", 500}}, sc.first == "key_uart" ? "按键中断控制LED并输出串口状态" : "LED 定时与PWM输出", spec), "spec failed");
            std::vector<PeriphIssue> issues;
            require(assign_component_pins(spec, issues), "assignment failed: " + sc.first);
            auto p = generate_from_spec(spec);
            if (sc.first == "key_uart") {
                require(p.files.count("Core/Src/bsp_key.c"), "independent key driver missing");
                require(p.files.count("Core/Src/bsp_usart.c"), "independent USART driver missing");
                require(p.files.at("Core/Src/bsp_key.c").find("EXTI9_5_IRQHandler") != std::string::npos, "EXTI IRQ missing");
            }
            check_and_export(p, sc.first);
        }
        auto dht = generate_stm32_spl_template(json{
            {"params", {{"threshold", 35.0}, {"period_ms", 500}}},
            {"assigns", json::array({{{"name", "DHT11"}, {"pin", "PB0"}}, {{"name", "buzzer"}, {"pin", "PB1"}}})}});
        require(dht.files.count("Core/Src/bsp_dht11.c"), "DHT driver missing");
        require(dht.files.count("Core/Inc/bsp_buzzer.h"), "buzzer interface missing");
        check_and_export(dht, "dht_buzzer");
        std::cout << "All SPL generation/export assertions passed.\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL: " << e.what() << "\n";
        return 1;
    }
}
