#include "../src/diagnostic.h"
#include <iostream>
#include <stdexcept>

using mwb::json;
static void check(bool condition, const char* what) {
    if (!condition) throw std::runtime_error(what);
}
static const json& reg(const json& data, const char* name) {
    for (const auto& r : data.at("registers")) if (r.at("name") == name) return r;
    throw std::runtime_error("register missing");
}
int main() {
    try {
        auto result = mwb::diagnose_evidence({{"symptom", "串口输出乱码，波特率 115200"}});
        check(result.value("ok", false), "legacy symptom input");
        check(result["data"]["category"] == "uart", "UART classification");
        check(!result["data"]["steps"].empty(), "offline practical steps");
        check(result["report_markdown"].is_string(), "export report");
        result = mwb::diagnose_evidence({{"symptom", "HardFault"}, {"platform", "stm32"}, {"log", "CFSR=0x00008200 HFSR=0x40000000 BFAR=0x20005000 PC=0x08001234 LR=0x08001101"}});
        auto d = result["data"];
        check(d["category"] == "fault", "fault classification");
        check(reg(d, "BFAR")["note"].get<std::string>().find("BFARVALID=1") != std::string::npos, "valid BFAR");
        bool precise = false, forced = false;
        for (const auto& f : d["fault_flags"]) {
            if (f["name"] == "PRECISERR") precise = true;
            if (f["name"] == "FORCED") forced = true;
        }
        check(precise && forced, "CFSR and HFSR decoding");
        result = mwb::diagnose_evidence({{"symptom", "HardFault"}, {"log", "CFSR=0x00000200 BFAR=0xDEADBEEF MMFAR=0x00000000 HFSR=0x40000000"}});
        d = result["data"];
        check(reg(d, "BFAR")["note"].get<std::string>().find("不可据此") != std::string::npos, "invalid BFAR is not evidence");
        check(reg(d, "MMFAR")["note"].get<std::string>().find("不可据此") != std::string::npos, "invalid MMFAR is not evidence");
        result = mwb::diagnose_evidence({{"symptom", "HardFault"}, {"log", "CFSR=0x02000082 MMFAR=0x20000000 HFSR=0x40000000"}});
        d = result["data"];
        check(reg(d, "MMFAR")["note"].get<std::string>().find("MMARVALID=1") != std::string::npos, "valid MMFAR");
        bool divide = false;
        for (const auto& f : d["fault_flags"]) if (f["name"] == "DIVBYZERO") divide = true;
        check(divide, "divide by zero decoding");
        result = mwb::diagnose_evidence({{"symptom", "Guru Meditation"}, {"platform", "esp32"}, {"log", "CFSR=0x02000000"}});
        check(result["data"]["registers"].empty(), "do not apply Cortex-M registers to ESP32");
        result = mwb::diagnose_evidence({{"symptom", "不能链接"}, {"log", "Error: L6218E: Undefined symbol LED_Init"}});
        check(result["data"]["category"] == "build", "Keil linker diagnostic");
        check(result["data"]["likely_causes"][0]["reason"].get<std::string>().find("符号") != std::string::npos, "Keil unresolved symbol");
        check(!mwb::diagnose_evidence({{"symptom", 123}}).value("ok", true), "invalid type");
        check(!mwb::diagnose_evidence({{"symptom", " \n\t"}}).value("ok", true), "empty symptom");
        check(!mwb::diagnose_evidence({{"symptom", "x"}, {"category", "unknown"}}).value("ok", true), "invalid category");
        check(!mwb::diagnose_evidence({{"symptom", std::string(6001, 'x')}}).value("ok", true), "bounded input");
        check(mwb::diagnose_evidence({{"log", "Error: undefined reference to LED_Init"}}).value("ok", false), "log only input");
        std::cout << "Diagnostic evidence tests passed (UART, Keil, CFSR/HFSR, VALID bits, platform, validation).\n";
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
