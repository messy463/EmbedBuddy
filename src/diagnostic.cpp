#include "diagnostic.h"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <iomanip>
#include <regex>
#include <sstream>

namespace mwb {
namespace {
std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}
bool contains(const std::string& s, std::initializer_list<const char*> terms) {
    for (const auto term : terms) if (s.find(term) != std::string::npos) return true;
    return false;
}
std::string field(const json& j, const char* key) {
    const auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : "";
}
json cause(const char* title, const std::string& evidence, const char* detail) {
    return {{"reason", title}, {"evidence", evidence}, {"explanation", detail}, {"confidence", "待验证"}};
}
json step(const char* title, const char* action, const char* expected, const char* failed) {
    return {{"step", title}, {"method", action}, {"expected", expected}, {"if_failed", failed}};
}
std::string hex32(uint32_t value) {
    std::ostringstream os;
    os << "0x" << std::uppercase << std::hex << std::setw(8) << std::setfill('0') << value;
    return os.str();
}
struct Flag { int bit; const char* name; const char* meaning; const char* check; };
const Flag cfsr_flags[] = {
    {0, "IACCVIOL", "取指访问违反内存保护", "在故障堆栈 PC 对应的反汇编处检查执行地址和 MPU 权限。"},
    {1, "DACCVIOL", "数据访问违反内存保护", "若 MMARVALID=1，使用 MMFAR 对照故障指令的地址操作数。"},
    {3, "MUNSTKERR", "异常返回时出栈发生内存管理错误", "检查 PSP/MSP 所在范围、任务栈和异常返回上下文。"},
    {4, "MSTKERR", "异常进入时压栈发生内存管理错误", "先检查 MSP/PSP 和栈边界；保存的堆栈帧可能不完整。"},
    {5, "MLSPERR", "浮点延迟保存时发生内存管理错误", "检查 FPU 上下文保存空间和该芯片内核是否支持 FPU。"},
    {8, "IBUSERR", "指令总线错误", "检查堆栈 PC、函数指针、跳转目标和 Flash 映射。"},
    {9, "PRECISERR", "精确的数据总线错误", "若 BFARVALID=1，对照 BFAR 与故障 PC 对应指令；不要仅凭地址认定空指针。"},
    {10, "IMPRECISERR", "非精确的数据总线错误", "堆栈 PC 可能晚于出错写操作；检查此前的外设/内存写入并缩小复现范围。"},
    {11, "UNSTKERR", "异常返回时出栈总线错误", "检查异常返回时的 SP、栈内容和栈边界。"},
    {12, "STKERR", "异常进入时压栈总线错误", "检查 SP 和栈空间；不要把可能不完整的堆栈帧当作有效现场。"},
    {13, "LSPERR", "浮点延迟保存时发生总线错误", "检查浮点异常上下文保存的栈空间与内存可访问性。"},
    {16, "UNDEFINSTR", "执行了未定义指令", "检查故障 PC 附近反汇编、代码段完整性与目标内核编译选项。"},
    {17, "INVSTATE", "非法执行状态", "检查跳转目标的 Thumb 状态、堆栈 xPSR 和函数指针是否被破坏。"},
    {18, "INVPC", "异常返回 PC/EXC_RETURN 检查失败", "检查异常返回上下文、LR/EXC_RETURN 和异常堆栈帧。"},
    {19, "NOCP", "访问了不可用的协处理器", "核对 FPU 编译选项与芯片能力，以及协处理器使能配置。"},
    {24, "UNALIGNED", "非对齐访问触发异常", "检查 packed 结构体、指针强转和 memcpy 长度；对照出错指令。"},
    {25, "DIVBYZERO", "整数除零触发异常", "检查故障指令的除数来源；在除法前验证输入并处理零值。"}
};

std::string make_markdown(const json& d) {
    std::ostringstream os;
    os << "# 嵌入式调试诊断报告\n\n" << d.value("summary", "") << "\n\n";
    os << "- 平台：" << d.value("platform", "auto") << "\n- 问题类型：" << d.value("matched_fault", "")
       << "\n- 分析方式：本地证据与规则（未连接调试器，未执行烧录）\n\n## 已提供的证据\n\n";
    for (const auto& e : d["evidence"]) os << "- " << e.value("label", "") << "：" << e.value("value", "") << "\n";
    os << "\n## 需要验证的原因\n\n";
    for (const auto& c : d["likely_causes"]) os << "- **" << c.value("reason", "") << "**（" << c.value("confidence", "待验证") << "）\n  - 依据：" << c.value("evidence", "") << "\n  - " << c.value("explanation", "") << "\n";
    if (!d["registers"].empty()) {
        os << "\n## 寄存器现场\n\n| 寄存器 | 值 | 可用性 |\n|---|---|---|\n";
        for (const auto& r : d["registers"]) os << "| " << r.value("name", "") << " | " << r.value("value", "") << " | " << r.value("note", "") << " |\n";
    }
    os << "\n## 按顺序验证\n\n";
    int n = 0;
    for (const auto& s : d["steps"]) os << ++n << ". **" << s.value("step", "") << "**\n   - 操作：" << s.value("method", "") << "\n   - 预期：" << s.value("expected", "") << "\n   - 若不符合：" << s.value("if_failed", "") << "\n";
    os << "\n## 建议补充\n\n";
    for (const auto& m : d["missing_info"]) os << "- " << m.get<std::string>() << "\n";
    os << "\n## 修复方向\n\n";
    for (const auto& s : d["suggestions"]) os << "- " << s.get<std::string>() << "\n";
    os << "\n## 参考实现\n\n- [Memfault Cortex-M 故障现场捕获](https://github.com/memfault/interrupt/tree/master/example/cortex-m-fault-debug)\n"
          "- [CVRA Cortex-M 故障寄存器与异常堆栈](https://github.com/cvra/arm-cortex-tools/blob/master/fault.c)\n\n"
          "本报告解释用户提供的文本证据。硬件连接、测量和运行结果仍需在本地验证，候选原因不是已证实根因。\n";
    return os.str();
}
}

json diagnose_evidence(const json& request) {
    if (!request.is_object()) return {{"ok", false}, {"error", "诊断输入必须是 JSON 对象"}};
    for (const auto* key : {"symptom", "platform", "category", "log", "code"})
        if (request.contains(key) && !request[key].is_string())
            return {{"ok", false}, {"error", std::string(key) + " 必须是文本"}};
    const auto symptom = field(request, "symptom");
    const auto log = field(request, "log");
    const auto code = field(request, "code");
    if ((symptom + log).find_first_not_of(" \t\r\n") == std::string::npos)
        return {{"ok", false}, {"error", "请描述现象，或粘贴编译/串口/调试日志"}};
    if (symptom.size() > 6000 || log.size() > 32000 || code.size() > 24000)
        return {{"ok", false}, {"error", "输入过长：现象限 6000 字节、日志限 32000 字节、代码限 24000 字节，请保留首次报错及相关代码"}};
    auto platform = lower(field(request, "platform"));
    if (platform.empty()) platform = "auto";
    if (platform != "auto" && platform != "stm32" && platform != "arduino" && platform != "esp32")
        return {{"ok", false}, {"error", "请选择自动识别、STM32、Arduino 或 ESP32"}};
    const std::string text = lower(symptom + "\n" + log);
    if (platform == "auto") {
        if (contains(text, {"esp32", "guru meditation", "xtensa"})) platform = "esp32";
        else if (contains(text, {"stm32", "cortex-m", "hardfault", "cfsr", "hfsr"})) platform = "stm32";
        else if (contains(text, {"arduino", "avrdude", "atmega", "uno", "nano", "mega"})) platform = "arduino";
    }
    auto category = lower(field(request, "category"));
    const bool automatic = category.empty() || category == "auto";
    if (automatic) {
        if (contains(text, {"undefined reference", "error:", "error #", "error l", "fatal error", "编译", "链接", "not declared", "no such file"})) category = "build";
        else if (contains(text, {"hardfault", "hard fault", "cfsr", "hfsr", "死机", "崩溃", "跑飞", "guru meditation"})) category = "fault";
        else if (contains(text, {"st-link", "stlink", "swd", "烧录", "下载失败", "avrdude", "no target"})) category = "flash";
        else if (contains(text, {"uart", "usart", "串口", "乱码", "波特率", "printf"})) category = "uart";
        else if (contains(text, {"i2c", "iic", "nack", "sda", "scl"})) category = "i2c";
        else if (contains(text, {"tim", "定时器", "中断", "irq"})) category = "interrupt";
        else if (contains(text, {"dht", "温湿度", "传感器", "nan"})) category = "sensor";
        else if (contains(text, {"gpio", "led", "不亮", "电平"})) category = "gpio";
        else category = "general";
    }
    const std::map<std::string, std::string> names = {{"build", "编译 / 链接"}, {"fault", "异常 / 死机"}, {"flash", "连接 / 下载"}, {"uart", "串口通信"}, {"i2c", "I²C 总线"}, {"interrupt", "定时器 / 中断"}, {"sensor", "传感器读取"}, {"gpio", "GPIO / LED"}, {"general", "通用排查"}};
    if (!names.count(category)) return {{"ok", false}, {"error", "不支持的诊断类型"}};
    json d = {{"platform", platform}, {"category", category}, {"matched_fault", names.at(category)},
              {"source", "local_evidence"}, {"evidence", json::array()}, {"registers", json::array()},
              {"fault_flags", json::array()}, {"likely_causes", json::array()}, {"steps", json::array()},
              {"missing_info", json::array()}, {"suggestions", json::array()},
              {"summary", "先验证下面的证据与排查步骤；当前信息不足以直接确认根因。"}};
    if (!symptom.empty()) d["evidence"].push_back({{"label", "故障现象"}, {"value", utf8_prefix(symptom, 800)}});
    d["evidence"].push_back({{"label", "平台"}, {"value", platform == "auto" ? "未确定" : platform}});
    if (!log.empty()) d["evidence"].push_back({{"label", "日志"}, {"value", "已提供 " + std::to_string(log.size()) + " 字节；按首次报错与寄存器标记分析"}});
    if (!log.empty()) {
        std::istringstream lines(log);
        std::string line;
        int count = 0;
        while (count < 5 && std::getline(lines, line)) {
            if (contains(lower(line), {"error", "fault", "nack", "timeout", "错误", "失败"})) {
                d["evidence"].push_back({{"label", "日志原文"}, {"value", utf8_prefix(line, 500)}});
                ++count;
            }
        }
    }
    if (!code.empty()) d["evidence"].push_back({{"label", "代码"}, {"value", "已提供相关代码；未编译或执行，仅作人工对照"}});
    auto& causes = d["likely_causes"];
    auto& steps = d["steps"];
    auto& missing = d["missing_info"];
    auto& suggestions = d["suggestions"];
    if (platform == "auto") missing.push_back("芯片完整型号、开发板、IDE/编译器与框架（标准库 / HAL / Arduino）");
    if (log.empty()) missing.push_back("首次报错原文或完整复现时的串口/调试日志（不要只提供最后一行）");
    if (code.empty()) missing.push_back("相关初始化函数、触发故障处代码和关键引脚定义");
    if (category == "build") {
        if (contains(text, {"undefined reference", "undefined symbol", "l6218", "unresolved external", "l2019"})) {
            causes.push_back(cause("符号未链接或声明与实现不一致", "日志包含未解析符号/undefined reference", "头文件声明不会自动把 .c 文件加入构建；也需检查 C/C++ 链接与条件编译。"));
        }
        if (contains(text, {"no such file", "cannot open source", "not found", "fatal error"}))
            causes.push_back(cause("头文件或库依赖路径缺失", "日志出现找不到文件/包含路径相关信息", "核对文件是否存在，以及工程 Include Paths，而不是把任意同名文件复制进来。"));
        if (causes.empty()) causes.push_back(cause("首次编译错误引发后续连锁错误", "当前输入属于编译/链接故障", "先处理第一个有文件和行号的错误，再重新编译判断剩余问题。"));
        steps.push_back(step("定位第一条错误", "清理后重新构建，复制第一条 error 前后的日志与文件行号。", "得到具体文件、行号、错误代码或未解析符号。", "补充完整构建日志，并确认选中了正确的工程目标。"));
        steps.push_back(step("核对工程文件与依赖", "在 Keil 检查 Manage Project Items / Include Paths / Define；Arduino 检查板型、库安装与 .ino 同名目录。", "实现文件已加入构建，头文件搜索路径与目标宏一致。", "补齐缺少的源文件或依赖；不要混用 HAL 与标准库头文件。"));
        steps.push_back(step("单点修复后重建", "只改首次错误对应的问题，Clean/Rebuild；保留修改前后的日志。", "首次错误消失，且没有引入新的类型或链接冲突。", "回看符号签名、重复定义、条件编译和工程组中的 .c 文件。"));
        suggestions.push_back("把编译错误与运行时异常分开处理；只有成功链接出的目标才能继续调试。" );
    } else if (category == "fault") {
        if (platform == "stm32") {
            std::map<std::string, uint32_t> regs;
            const std::regex re(R"(\b(CFSR|HFSR|MMFAR|BFAR|PC|LR|MSP|PSP|XPSR)\s*(?:[:=]|\s)\s*(0[xX][0-9a-fA-F]{1,8}|[0-9a-fA-F]{8})\b)", std::regex::icase);
            const std::string original = symptom + "\n" + log;
            for (auto it = std::sregex_iterator(original.begin(), original.end(), re); it != std::sregex_iterator(); ++it) {
                std::string name = (*it)[1].str();
                std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return std::toupper(c); });
                const auto value = static_cast<uint32_t>(std::stoul((*it)[2].str(), nullptr, 16));
                if (regs.count(name) && regs.at(name) != value)
                    missing.push_back(name + " 出现多个不同值，当前仅解释最后一个值；请只保留同一次异常现场后重新分析");
                regs[name] = value;
            }
            for (const auto& r : regs) {
                std::string note = "用户提供值；尚未与调试器核对";
                if (r.first == "BFAR") note = regs.count("CFSR") && (regs.at("CFSR") & (1u << 15)) ? "BFARVALID=1，故障地址有效" : "缺少 CFSR 或 BFARVALID=0，不可据此定位地址";
                if (r.first == "MMFAR") note = regs.count("CFSR") && (regs.at("CFSR") & (1u << 7)) ? "MMARVALID=1，故障地址有效" : "缺少 CFSR 或 MMARVALID=0，不可据此定位地址";
                d["registers"].push_back({{"name", r.first}, {"value", hex32(r.second)}, {"note", note}});
            }
            if (regs.count("CFSR")) {
                const auto val = regs.at("CFSR");
                for (const auto& f : cfsr_flags) if (val & (1u << f.bit)) {
                    d["fault_flags"].push_back({{"register", "CFSR"}, {"bit", f.bit}, {"name", f.name}, {"meaning", f.meaning}});
                    causes.push_back({{"reason", std::string(f.name) + "：" + f.meaning}, {"evidence", "CFSR=" + hex32(val) + "，bit " + std::to_string(f.bit) + "=1"}, {"explanation", f.check}, {"confidence", "寄存器标记；根因待验证"}});
                }
            }
            if (regs.count("HFSR")) {
                const auto val = regs.at("HFSR");
                if (val & (1u << 30)) d["fault_flags"].push_back({{"register", "HFSR"}, {"bit", 30}, {"name", "FORCED"}, {"meaning", "可配置异常升级为 HardFault，继续检查 CFSR"}});
                if (val & (1u << 1)) d["fault_flags"].push_back({{"register", "HFSR"}, {"bit", 1}, {"name", "VECTTBL"}, {"meaning", "异常处理时读取向量表发生总线错误"}});
                if (val & (1u << 31)) d["fault_flags"].push_back({{"register", "HFSR"}, {"bit", 31}, {"name", "DEBUGEVT"}, {"meaning", "调试事件触发 HardFault；检查断点/调试状态"}});
            }
            if (!regs.count("CFSR") || !regs.count("HFSR")) missing.push_back("CFSR、HFSR 十六进制值；示例：CFSR=0x00008200 HFSR=0x40000000");
            if (!regs.count("PC") || !regs.count("LR")) missing.push_back("异常进入时堆栈保存的 PC/LR/xPSR，以及当时 MSP/PSP；不要用停在 Handler 内的当前 PC 替代");
            if (causes.empty()) causes.push_back(cause("缺少可定位的异常现场", "未提供非零且可解释的 CFSR 故障标记", "仅凭“HardFault”无法区分非法访问、栈破坏、错误跳转或协处理器配置。"));
            steps.push_back(step("先保存异常现场", "在 HardFault_Handler 第一条指令处断点，记录 CFSR/HFSR、MSP/PSP 和异常 LR；复位前保留现场。", "得到未被 Handler 后续调用覆盖的异常寄存器与堆栈。", "检查启动文件中的 Handler 名称和断点是否命中，补充复现步骤。"));
            steps.push_back(step("还原故障 PC 与地址", "根据异常 LR/EXC_RETURN 选择 MSP 或 PSP；有效堆栈帧中取 PC/LR/xPSR。只有 VALID 位为 1 才使用 BFAR/MMFAR。", "能在 Keil 反汇编/Map 中定位故障指令；非精确总线错误除外。", "先验证 SP 是否在 SRAM/任务栈内；若存在 STKERR/MSTKERR，堆栈帧可能无效。"));
            steps.push_back(step("验证具体内存操作", "在可复现输入下对故障指令操作数、数组边界、指针生命周期或任务栈设置断点/观察点。", "至少一个实验能复现并解释故障，修复后同样输入不再出现。", "保留现场与最小复现，不直接用增大栈或屏蔽异常掩盖问题。"));
            suggestions.push_back("故障位说明异常类型，不自动证明空指针或栈溢出；最终以指令、地址与复现实验为准。" );
        } else {
            causes.push_back(cause("需要平台对应的崩溃现场", "当前平台不是已识别的 STM32/Cortex-M", "CFSR/HFSR 不能用于 Arduino Uno AVR 或 ESP32 Xtensa；应使用该目标的崩溃日志与符号文件。"));
            steps.push_back(step("保留完整崩溃信息", "ESP32 保存 Guru Meditation、寄存器与 Backtrace、板型和构建使用的 ELF；Arduino Uno 保存串口日志和最小复现。", "日志和 ELF 来自同一次构建，芯片型号明确。", "在最小程序中分段开启外设，定位首次出错的组件。"));
            steps.push_back(step("用目标工具定位", "ESP32 用对应工具链/IDE 的异常解码功能；AVR 在可复现位置使用串口标记或调试器检查边界和栈。", "定位到源文件/函数附近并能稳定复现。", "补充完整日志，避免使用其他 CPU 架构的寄存器解释。"));
        }
    } else if (category == "uart") {
        causes.push_back(cause("串口参数或外设时钟不一致", "现象/所选类型包含串口通信问题", "波特率、数据位/校验/停止位与真实外设时钟均需核对，当前不能确认具体哪一项错误。"));
        causes.push_back(cause("引脚、复用或物理连接不匹配", "尚无 TX 波形与接线实测证据", "需要区分 MCU 未发送、发送速率错误和接收端连接错误。"));
        steps.push_back(step("建立最小发送测试", "只保留串口初始化，每秒发送固定 ASCII 字符 U 或 0x55；核对终端端口、波特率和 8N1 配置。", "字符稳定且不乱码。", "先排除 printf 重定向/缓冲，直接调用发送接口验证。"));
        steps.push_back(step("对照时钟与引脚", "核对 APB/外设时钟、TX/RX 引脚与复用。标准库检查 RCC、GPIO_Mode_AF_PP、USART_Init/USART_Cmd；Arduino 检查 Serial.begin 和板型。", "初始化参数与实际时钟、原理图一致，TX/RX 交叉连接且共地。", "先测 TX 再改代码，不将日志“无输出”直接判为波特率问题。"));
        steps.push_back(step("测量 TX 位宽", "用示波器/逻辑分析仪测固定字符的位宽，并对照 1/波特率；115200 baud 的单 bit 约 8.68 μs。", "MCU TX 有波形且位宽接近预期。", "无波形查初始化/发送路径；位宽错误查时钟；波形正确查线序和接收端。"));
        missing.push_back("USART/Serial 端口号、TX/RX 引脚、实际时钟、终端参数，以及 TX 波形或位宽");
        suggestions.push_back("先用直接发送与实测波形分离软硬件问题，再恢复 printf、DMA 或中断。" );
    } else if (category == "i2c") {
        causes.push_back(cause("地址格式、引脚连接或总线电气条件不匹配", "现象/所选类型涉及 I²C/NACK", "NACK 本身不能区分地址、供电、上拉、时序和设备状态。"));
        steps.push_back(step("检查静态总线状态", "断电核对连线/共地/供电，通电测 SDA/SCL 空闲是否为与器件兼容的高电平，确认有合适上拉。", "两根线空闲为高，无意外短路或不兼容电平。", "定位是哪根线被拉低，再逐个断开从机排查；不直接接入不兼容的高电压。"));
        steps.push_back(step("核对地址与读写约定", "按该传感器手册确认 7 位地址与地址选择脚，再核对 API 需要 7 位还是左移后的地址。", "逻辑分析仪看到预期地址并有 ACK。", "保存 START、地址字节、ACK/NACK 的截图，确认器件启动时间和复位状态。"));
        steps.push_back(step("简化通信并测时序", "只连接一个从机，使用器件支持的低速进行一次读 ID；检查上升沿与时钟拉伸。", "读 ID 重复一致，总线每次都有 STOP 或完成恢复。", "根据实际波形调整速度/上拉，避免无限等待 BUSY/ACK。"));
        missing.push_back("器件型号/地址、上拉与供电、SDA/SCL 引脚、读写代码、首次事务的波形");
        suggestions.push_back("为 BUSY/ACK 等待加入超时和错误返回，保留 NACK 出现在地址还是数据阶段的证据。" );
    } else if (category == "flash") {
        causes.push_back(cause("目标供电、连接或调试接口配置问题", "现象/所选类型属于连接或下载失败", "仅根据下载失败不能认定芯片损坏或读保护。"));
        steps.push_back(step("区分探针与目标故障", "确认电脑能识别探针/串口；保存 Keil/ST-Link/Arduino IDE 的完整错误，并核对目标芯片和下载器。", "工具可识别探针且目标型号与工程一致。", "先排除数据线/驱动/端口占用，不急于擦除芯片。"));
        steps.push_back(step("核对目标电源和信号", "测量目标供电，检查共地、SWDIO/SWCLK/NRST；Arduino 检查板型、端口与 Bootloader 匹配。", "供电稳定，连线对应正确，没有外设与下载引脚冲突。", "断开冲突外设、降低调试速度，再尝试连接。"));
        steps.push_back(step("尝试保留数据的连接方式", "STM32 可在确认 NRST 接线后尝试 Connect under Reset，再读取设备信息；记录保护状态但不要直接更改。", "能够读到芯片 ID/连接状态并区分连接故障与保护配置。", "先备份需要保留的数据；解除保护/整片擦除可能破坏 Flash，需单独确认。"));
        missing.push_back("下载器型号、接口/连线、目标供电实测、完整错误文本和最近一次可用固件");
        suggestions.push_back("诊断只提供验证步骤，不执行下载、擦除或修改保护选项。" );
    } else if (category == "interrupt") {
        causes.push_back(cause("外设事件、中断使能或向量函数未形成完整链路", "现象/所选类型涉及定时器或中断", "需要逐层查看事件标志、外设中断使能、NVIC、全局屏蔽与 Handler 名称。"));
        steps.push_back(step("先确认外设计数/事件", "读取 CNT 和 SR，观察 CNT 是否变化、更新标志 UIF 是否置位；核对时钟、PSC/ARR 和 APB 定时器倍频。", "计数变化且目标事件标志出现。", "CNT 不动查时钟/CEN；事件不出现查周期与触发源。"));
        steps.push_back(step("检查中断路由", "标准库核对 TIM_ITConfig、NVIC_Init、TIM_Cmd；检查 PRIMASK/BASEPRI 和启动文件中的 IRQHandler 名称。", "DIER、NVIC 使能和向量入口均对应同一个外设。", "在正确 IRQHandler 首行断点；不要用会阻塞的 printf 判断是否进入。"));
        steps.push_back(step("验证一次中断的闭环", "进入 Handler 后检查并清除对应中断挂起位；将业务逻辑移出 ISR，仅置标志或计数。", "中断周期稳定，退出后主循环继续运行。", "检查标志清除方式、中断风暴、优先级和共享变量 volatile。"));
        missing.push_back("外设型号、时钟、PSC/ARR、SR/DIER/NVIC 状态和完整中断入口代码");
        suggestions.push_back("ISR 保持简短；先验证事件到 Handler 的链路，再恢复业务逻辑。" );
    } else if (category == "gpio") {
        causes.push_back(cause("引脚配置、有效电平或连接不一致", "现象/所选类型为 GPIO/LED", "LED 不亮既可能是输出配置问题，也可能是有效电平、限流和线路问题。"));
        steps.push_back(step("测 MCU 引脚而非只看 LED", "脱离复杂逻辑，在目标脚每秒输出高/低电平，用万用表/示波器测实际脚电平。", "引脚电平按预期切换。", "检查端口时钟、引脚号、输出模式、复用和外设占用。"));
        steps.push_back(step("核对有效电平与负载", "对照原理图确认 LED 是高亮还是低亮；检查限流电阻和负载驱动，不能用 GPIO 直接带大电流负载。", "输出与器件有效电平匹配，负载在引脚能力范围内。", "先断开外部负载再测电平，避免把短路/驱动不足误判为软件。"));
        missing.push_back("开发板型号、引脚、初始化代码、原理图与引脚实测电平");
        suggestions.push_back("保留最小 GPIO 实验，通过后逐项恢复外设和业务代码。" );
    } else if (category == "sensor") {
        causes.push_back(cause("传感器供电、通信时序或采样间隔不满足要求", "现象/所选类型为传感器读取异常", "失败值可能来自超时、校验错误或未初始化；需要检查每个返回状态。"));
        steps.push_back(step("验证设备基础条件", "核对具体传感器型号、供电与信号电平、线序、上拉和手册要求的上电稳定时间。", "供电稳定，接口与器件手册匹配。", "先测静态电平，再抓一次完整事务，保留错误返回值。"));
        steps.push_back(step("区分超时与校验失败", "记录通信各阶段状态和原始字节；DHT 类检查起始/应答脉宽和校验和，I²C 类检查 ACK 和寄存器地址。", "明确错误发生阶段，而非只有 NaN/255。", "按时序实测修正延时/采样窗口；每段等待必须有超时。"));
        steps.push_back(step("最小程序重复读取", "暂时移除显示、网络与长中断干扰，按照该型号手册允许的间隔采样并统计成功/失败。", "连续读取稳定且失败时不会复用无效数据。", "补充原始数据与波形，检查中断占用和线长/噪声。"));
        missing.push_back("传感器完整型号、采样间隔、原始字节/错误码、通信波形和相关驱动");
        suggestions.push_back("保留最后有效值与错误状态；无效采样不要直接用于报警/控制。" );
    } else {
        causes.push_back(cause("证据不足，先缩小故障范围", "未匹配到具体问题类型", "当前不猜测根因；使用可重复的最小实验区分供电、构建、初始化与运行逻辑。"));
        steps.push_back(step("写清预期与实际表现", "记录什么时候正常、什么时候异常、可重复的操作与改动前后差异。", "别人可按同样步骤复现。", "补充芯片型号、框架、日志和相关代码，再选择对应问题类型。"));
        steps.push_back(step("建立最小可运行基线", "从已知正常的点灯/串口程序开始，每次只加入一个组件，记录首次失败的变化。", "能锁定首次失败的组件或配置。", "先检查供电、时钟与复位状态，保存实测值。"));
        suggestions.push_back("先补足信息，再判断原因；不把通用候选原因当作真实检测结果。" );
    }
    json result = {{"ok", true}, {"data", d}};
    result["output"] = make_markdown(d);
    result["report_markdown"] = result["output"];
    return result;
}
}
