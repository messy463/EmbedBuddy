#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "llm.h"
#include <windows.h>
#include <winhttp.h>
#include <fstream>
#include <string>
#include <vector>
#include <cstdlib>
#include <sstream>

namespace mwb {

namespace {

// ---------- URL 解析 ----------
struct UrlParts { std::string host; std::string path; int port; bool https; };

static UrlParts parse_url(const std::string& url) {
    UrlParts u;
    std::string s = url;
    // 支持省略 scheme（默认 https）
    if (s.rfind("https://", 0) == 0) { u.https = true; s = s.substr(8); }
    else if (s.rfind("http://", 0) == 0) { u.https = false; s = s.substr(7); }
    else { u.https = true; }
    size_t slash = s.find('/');
    std::string hostport = (slash == std::string::npos) ? s : s.substr(0, slash);
    u.path = (slash == std::string::npos) ? "/" : s.substr(slash);
    size_t colon = hostport.find(':');
    if (colon != std::string::npos) {
        u.host = hostport.substr(0, colon);
        u.port = std::stoi(hostport.substr(colon + 1));
    } else {
        u.port = u.https ? 443 : 80;
        u.host = hostport;
    }
    return u;
}

static std::wstring to_wide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

// ---------- WinHTTP POST（支持 HTTPS） ----------
static std::string http_post(const std::string& url, const std::string& body,
                             const std::string& api_key) {
    UrlParts u = parse_url(url);
    std::string result;

    HINTERNET hSession = WinHttpOpen(L"MiniEmbedBuddy/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return result;

    HINTERNET hConnect = WinHttpConnect(hSession, to_wide(u.host).c_str(), (INTERNET_PORT)u.port, 0);
    if (!hConnect) { WinHttpCloseHandle(hSession); return result; }

    DWORD flags = u.https ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"POST", to_wide(u.path).c_str(),
                                            NULL, WINHTTP_NO_REFERER,
                                            WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hRequest) { WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession); return result; }

    // Keep an unavailable provider from blocking the whole task pipeline.
    WinHttpSetTimeouts(hRequest, 3000, 3000, 8000, 8000);

    std::string headers = "Content-Type: application/json\r\n";
    if (!api_key.empty()) headers += "Authorization: Bearer " + api_key + "\r\n";
    WinHttpAddRequestHeaders(hRequest, to_wide(headers).c_str(), (DWORD)-1L,
                             WINHTTP_ADDREQ_FLAG_ADD);

    BOOL ok = WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                 (LPVOID)body.data(), (DWORD)body.size(),
                                 (DWORD)body.size(), 0);
    if (ok) ok = WinHttpReceiveResponse(hRequest, NULL);
    if (ok) {
        DWORD avail = 0;
        do {
            avail = 0;
            if (!WinHttpQueryDataAvailable(hRequest, &avail)) break;
            if (avail <= 0) break;
            std::vector<char> buf(avail);
            DWORD read = 0;
            if (WinHttpReadData(hRequest, buf.data(), avail, &read) && read > 0)
                result.append(buf.data(), read);
        } while (avail > 0);
    }
    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return result;
}

const char* kParsePrompt = R"(你是单片机工程需求解析器。从用户输入提取字段，只输出一个 JSON 对象，不要多余文字。
字段：
- platform: 平台，arduino / stm32 / esp32，默认 stm32
- mcu: 具体型号，如 STM32F103C8T6 / ATmega328P，默认 STM32F103C8T6
- features: 数组，外设/传感器，可选 led / key / usart / timer / pwm / dht11 / buzzer；motor 暂不支持
  * led=LED 输出，key=按键，usart=串口，timer=基础定时器，pwm=PWM 输出
  * dht11/buzzer 为旧模板外设，与 usart/timer/pwm 不要混在同一需求里
- params: 对象，threshold(温度阈值,数字)、period_ms(周期,数字)、baudrate(波特率,数字)、
  pwm_freq_hz(PWM 频率)、pwm_duty_pct(占空比 0-100)
示例: {"platform":"stm32","mcu":"STM32F103C8T6","features":["led","key","usart"],"params":{"period_ms":500,"baudrate":115200}}
注意：不要输出引脚分配，引脚由系统按芯片复用表分配并校验。)";

const char* kPlanPrompt = R"(你是嵌入式工程生成 Agent 的规划器。根据需求解析结果与可用工具，生成 DAG 任务计划。
只输出一个 JSON 数组，不要任何多余文字。数组每个元素是一个步骤：
{"id":0,"tool":"工具名","title":"步骤标题","deps":[依赖步骤id数组],"args":{该工具所需参数}}

规则：
1. 只能使用「可用工具」列表中给出的工具
2. deps 引用已定义步骤的 id，形成有向无环图
3. 最后一步必须是 report_exporter
4. 典型链路（必须覆盖）：board_info_query 与 file_reader 并行 -> pin_validate -> firmware_codegen 与 hardware_doc_generator 与 bom_generator 并行 -> compile_invoker（依赖 firmware_codegen）-> project_assemble（依赖 compile_invoker、hardware_doc_generator、bom_generator）-> file_writer -> report_exporter
5. args 只需填该工具真正需要的参数
6. title 要描述实际嵌入式开发动作：确认功能和芯片、规划引脚/时钟/中断、编写独立驱动.c/.h、编写main业务、编译定位错误、整理Keil或Arduino工程和.md说明。不要用笼统的处理事件、执行任务等标题。
7. 新建STM32代码使用SPL标准外设库，独立模块；已导入工程保留原有框架。)";

} // namespace

static std::string configured_api_key(const json& llm) {
    if (const char* env = std::getenv("MINIBUDDY_LLM_API_KEY"))
        if (*env) return env;
    return llm.value("api_key", "");
}

// 允许通过环境变量强制关闭大模型（用于验证「无 API Key 时的规则引擎降级」）
static bool llm_forced_off() {
    if (const char* env = std::getenv("MINIBUDDY_NO_LLM")) {
        std::string v(env);
        if (!v.empty() && v != "0" && v != "false") return true;
    }
    return false;
}

json LlmClient::load_config() {
    std::ifstream f("config.json");
    if (!f) return json{{"llm", {{"enabled", false}}}};
    try { return json::parse(f); } catch (...) { return json{{"llm", {{"enabled", false}}}}; }
}

bool LlmClient::enabled() {
    if (llm_forced_off()) return false;
    json cfg = load_config();
    return cfg["llm"].value("enabled", false) &&
           !configured_api_key(cfg["llm"]).empty();
}

json LlmClient::config_status() {
    json cfg = load_config();
    const json& llm = cfg["llm"];
    bool forced_off = llm_forced_off();
    return json{
        {"enabled", !forced_off && llm.value("enabled", false)},
        {"model", llm.value("model", "deepseek-chat")},
        {"has_key", !forced_off && !configured_api_key(llm).empty()}
    };
}

json LlmClient::get_config() {
    json cfg = load_config();
    const json& llm = cfg["llm"];
    std::string key = configured_api_key(llm);
    std::string masked = key.empty() ? ""
        : (key.size() > 8 ? key.substr(0, 4) + "****" + key.substr(key.size() - 4) : "****");
    return json{
        {"enabled", llm.value("enabled", false)},
        {"host", llm.value("host", "https://api.deepseek.com")},
        {"path", llm.value("path", "/chat/completions")},
        {"model", llm.value("model", "deepseek-chat")},
        {"api_key_masked", masked},
        {"has_key", !key.empty()}
    };
}

bool LlmClient::update_config(const json& cfg) {
    json full = load_config();
    json& llm = full["llm"];
    if (cfg.contains("enabled")) llm["enabled"] = cfg["enabled"];
    if (cfg.contains("host") && !cfg["host"].get<std::string>().empty()) llm["host"] = cfg["host"];
    if (cfg.contains("path") && !cfg["path"].get<std::string>().empty()) llm["path"] = cfg["path"];
    if (cfg.contains("model") && !cfg["model"].get<std::string>().empty()) llm["model"] = cfg["model"];
    // api_key：字段存在即覆盖（含空串=清空）；前端"留空不传"以保留原 key
    if (cfg.contains("api_key")) llm["api_key"] = cfg["api_key"];
    std::ofstream f("config.json");
    if (!f) return false;
    f << full.dump(2);
    return true;
}

json LlmClient::test_connection() {
    json cfg = load_config();
    const json& llm = cfg["llm"];
    std::string key = configured_api_key(llm);
    if (key.empty()) return json{{"ok", false}, {"message", "未配置 api_key"}};
    std::string base = llm.value("host", "");
    std::string path = llm.value("path", "/chat/completions");
    std::string model = llm.value("model", "");
    if (base.empty()) return json{{"ok", false}, {"message", "未配置 host"}};

    json body = {
        {"model", model}, {"max_tokens", 2},
        {"messages", json::array({{{"role", "user"}, {"content", "hi"}}})}
    };
    std::string resp = http_post(base + path, body.dump(), key);
    if (resp.empty()) return json{{"ok", false}, {"message", "无响应：请检查 host / 网络 / 代理"}};
    json j;
    try { j = json::parse(resp); } catch (...) {
        return json{{"ok", false}, {"message", "响应非 JSON：" + resp.substr(0, 120)}};
    }
    if (j.contains("error"))
        return json{{"ok", false}, {"message", j["error"].value("message", "API 返回错误")}};
    if (!j.contains("choices"))
        return json{{"ok", false}, {"message", "响应缺少 choices（可能是鉴权或地址错误）"}};
    return json{{"ok", true}, {"message", "连接成功（模型 " + model + " 可达）"}};
}

std::optional<json> LlmClient::extract_json(const std::string& text) {
    auto a = text.find_first_of("{[");
    if (a == std::string::npos) return std::nullopt;
    char close = (text[a] == '{') ? '}' : ']';
    auto b = text.rfind(close);
    if (b == std::string::npos || b < a) return std::nullopt;
    try { return json::parse(text.substr(a, b - a + 1)); } catch (...) { return std::nullopt; }
}

std::optional<std::string> LlmClient::chat_raw(const std::string& system, const std::string& user) {
    json cfg = load_config();
    const json& llm = cfg["llm"];
    if (!llm.value("enabled", false)) return std::nullopt;
    std::string key = configured_api_key(llm);
    if (key.empty()) return std::nullopt;

    std::string base = llm.value("host", "https://api.deepseek.com");
    std::string path = llm.value("path", "/chat/completions");
    std::string model = llm.value("model", "deepseek-chat");
    std::string url = base + path;

    json body = {
        {"model", model},
        {"temperature", 0},
        {"messages", json::array({
            {{"role", "system"}, {"content", system}},
            {{"role", "user"}, {"content", user}}
        })}
    };

    std::string resp = http_post(url, body.dump(), key);
    if (resp.empty()) return std::nullopt;
    json j;
    try { j = json::parse(resp); } catch (...) { return std::nullopt; }
    if (!j.contains("choices") || j["choices"].empty()) return std::nullopt;
    if (!j["choices"][0].contains("message") ||
        !j["choices"][0]["message"].contains("content")) return std::nullopt;
    return j["choices"][0]["message"]["content"].get<std::string>();
}

std::optional<json> LlmClient::chat(const std::string& system, const std::string& user) {
    auto raw = chat_raw(system, user);
    if (!raw) return std::nullopt;
    return extract_json(*raw);
}

std::optional<json> LlmClient::understand(const std::string& input, const json& history) {
    std::string user = input;
    if (!history.empty()) {
        user = "[历史上下文（此前任务摘要）]\n" + history.dump(2) + "\n\n[当前需求]\n" + input;
    }
    return chat(kParsePrompt, user);
}

std::optional<json> LlmClient::plan(const json& spec, const json& tools) {
    std::string user = "需求解析结果：\n" + spec.dump(2) + "\n\n可用工具：\n" + tools.dump(2);
    return chat(kPlanPrompt, user);
}

const char* kDatasheetPrompt = R"JSON(你是芯片数据手册解析助手。从下面提供的数据手册文本中提取关键信息，只输出一个 JSON 对象，不要多余文字。
字段：
- summary: 芯片一句话概述（string）
- electrical: 电气特性参数数组，每项 {"param":"参数名","value":"典型值/范围","note":"说明"}
- app_circuits: 典型应用/参考电路数组，这是最重要的字段。文档中的每一个典型应用电路（晶振、ADC、电源去耦、复位、LED 等）都必须生成一项，每项同时包含文字描述和用于绘制电路原理图的连接关系，格式：
  {"name":"电路名","description":"功能描述","pins":"涉及引脚",
   "nodes":[{"id":"n1","type":"chip","label":"芯片型号"},{"id":"n2","type":"crystal","label":"8MHz"},{"id":"n3","type":"capacitor","label":"20pF"},{"id":"n4","type":"gnd","label":"GND"}],
   "edges":[{"from":"n1","from_pin":"OSC_IN","to":"n2"},{"from":"n3","to":"n2"},{"from":"n3","to":"n4"}]}
  type 可选值：chip(芯片)、crystal(晶振)、resistor(电阻)、capacitor(电容)、led(发光二极管)、vcc(电源)、gnd(地)、other(其他元件)
  节点 id 用 n1/n2/n3 这种。nodes 和 edges 必须给出，用于绘制电路原理图。
- key_points: 其他关键信息（选型要点、封装、功耗等）字符串数组
只提取文档中真实存在的信息，不要编造。)JSON";

std::optional<json> LlmClient::summarize_datasheet(const std::string& text) {
    if (text.empty()) return std::nullopt;
    // 截断过长文本（DeepSeek 上下文限制）
    const size_t max_len = 30000;
    std::string t = text.size() > max_len ? utf8_prefix(text, max_len) : text;
    return chat(kDatasheetPrompt, t);
}

const char* kCodePrompt = R"(你是嵌入式代码讲解助手。从下面提供的单片机代码中提取讲解，只输出一个 JSON 对象，不要多余文字。
字段：
- overview: 代码整体功能概述（string）
- functions: 关键函数数组，每项 {"name":"函数名","purpose":"作用","key_logic":"关键逻辑"}
- notes: 注意事项字符串数组
讲解面向初学者，通俗易懂。)";

std::optional<json> LlmClient::summarize_code(const std::string& code) {
    if (code.empty()) return std::nullopt;
    const size_t max_len = 20000;
    std::string t = code.size() > max_len ? utf8_prefix(code, max_len) : code;
    return chat(kCodePrompt, t);
}

// ---------- 编译报错修复 ----------
const char* kFixCodePrompt = R"(你是嵌入式 C/C++ 代码修复专家。下面是一段编译报错的单片机代码，以及编译器给出的报错信息。
请修复代码中的错误，只输出修复后的**完整代码**，不要输出任何解释、注释说明或 markdown 代码围栏（不要输出 ``` 符号）。
要求：
1. 保持原有代码结构与功能不变，只修复导致编译失败的问题
2. 修复语法错误、未声明的标识符、类型不匹配、缺失的分号/括号等
3. 如果报错信息不完整或无法确定，给出最合理的修复
4. 直接输出修复后的完整源码文本。)";

std::optional<std::string> LlmClient::fix_code(const std::string& code, const std::string& errors) {
    if (code.empty()) return std::nullopt;
    const size_t max_code = 24000;
    std::string c = code.size() > max_code ? utf8_prefix(code, max_code) : code;
    std::string user = "报错信息：\n" + errors + "\n\n源代码：\n" + c;
    auto raw = chat_raw(kFixCodePrompt, user);
    if (!raw) return std::nullopt;
    std::string out = *raw;
    // 去除可能出现的 markdown 围栏
    auto strip = [](std::string s) {
        auto a = s.find("```");
        if (a == std::string::npos) return s;
        auto b = s.find('\n', a);
        if (b == std::string::npos) return s;
        std::string body = s.substr(b + 1);
        auto c2 = body.rfind("```");
        if (c2 != std::string::npos) body = body.substr(0, c2);
        return body;
    };
    out = strip(out);
    // 去掉可能的首尾空行
    auto first = out.find_first_not_of(" \t\r\n");
    auto last = out.find_last_not_of(" \t\r\n");
    if (first == std::string::npos) return std::nullopt;
    out = out.substr(first, last - first + 1);
    if (out.empty()) return std::nullopt;
    return out;
}

// ---------- 编译错误 → 结构化补丁 ----------
const char* kRepairPrompt = R"(你是 STM32 嵌入式 C 工程编译修复专家。下面给出工程源码与交叉编译器（arm-none-eabi-gcc）的诊断信息。
请给出最小修复补丁，只输出一个 JSON 对象，不要输出 markdown 代码围栏或任何解释文字。格式：
{"analysis":"一句话根因分析","patches":[{"file":"src/main.c","find":"需要被替换的原始代码片段","replace":"替换后的代码","reason":"原因"}]}
规则：
1. find 必须从给定文件中逐字复制（包含缩进与换行），并且在文件中只出现一次；
2. 只修改导致编译/链接失败的最小范围，不要改动无关代码，不要重写整个文件；
3. 最多 3 个补丁；
4. 若无法确定修复方案，输出 {"analysis":"原因","patches":[]}。)";

std::optional<json> LlmClient::repair_build(const json& files, const json& diagnostics,
                                            const std::string& info) {
    if (files.is_null() || files.empty()) return std::nullopt;
    std::string user = "构建信息：\n" + info +
                       "\n\n工程源码（文件名: 内容）：\n" + files.dump(2) +
                       "\n\n编译器诊断：\n" + diagnostics.dump(2);
    return chat(kRepairPrompt, user);
}

// ---------- 现有工程：跨文件修改计划 ----------
const char* kEditPlanPrompt = R"(你是 STM32 嵌入式工程的代码修改助手。下面给出工程结构、关键符号与源码，以及用户的修改需求。
请输出最小改动的 JSON 计划，只输出 JSON 对象，不要 markdown 围栏或解释文字。格式：
{"supported":true,"analysis":"方案与根因（一句话）","risk":"风险（可为空）",
 "files":["涉及的文件"],
 "patches":[{"file":"Core/Src/main.c","find":"从文件中逐字复制的原片段","replace":"替换后的代码","reason":"原因"}],
 "new_files":[{"path":"Core/Inc/app_key.h","content":"完整文件内容","reason":"原因"}]}
规则：
1. 只做满足需求的最小改动，禁止整文件重写，禁止修改与需求无关的代码；
2. find 必须从给定源码中逐字复制（含缩进），且在文件中唯一；
3. 需要新增模块时用 new_files，路径为工程内相对路径，只允许 .c/.h/.cpp/.hpp；
4. 保留原有业务逻辑（例如已有的 LED 闪烁逻辑不能被删除）；
5. 若构建配置使用通配符收集源文件（如 file(GLOB ... *.c)），新增 .c 文件不需要修改构建配置；
6. 最多涉及 8 个文件、12 个 patch、6 个新文件；
7. 需求超出 STM32F1 工程能力（换芯片/平台、删除工程、烧录等）时输出：
   {"supported":false,"reason":"具体限制说明"})";

std::optional<json> LlmClient::plan_edits(const std::string& instruction,
                                          const std::string& context) {
    if (instruction.empty() || context.empty()) return std::nullopt;
    std::string user = "## 用户需求\n" + instruction + "\n\n" + context;
    return chat(kEditPlanPrompt, user);
}

// ---------- 硬件故障诊断 ----------
const char* kDiagnosePrompt = R"(你是嵌入式硬件调试诊断专家。用户描述了单片机系统的故障现象，同时给出了一个候选原因列表。
请基于故障现象，输出一个 JSON 对象，不要多余文字。字段：
- likely_causes: 最可能的故障原因数组，按可能性从高到低排列，每项是 {reason:"原因", explanation:"为什么"}
- steps: 排查步骤数组，按"先易后难"的顺序，每项是 {step:"排查步骤", method:"具体操作方法"}
- suggestions: 修复建议字符串数组
只输出 JSON。)";

std::optional<json> LlmClient::diagnose(const std::string& symptom, const json& candidates) {
    if (symptom.empty()) return std::nullopt;
    std::string user = "故障现象：\n" + symptom + "\n\n候选原因（供参考，可补充或修正）：\n" + candidates.dump(2);
    return chat(kDiagnosePrompt, user);
}

// ---------- 代码行级讲解 ----------
const char* kExplainLinePrompt = R"(你是嵌入式代码教学讲解助手，面向初学者。针对下面代码中指定的行，讲解这行代码：
- 它做了什么
- 涉及的寄存器/外设/API 是什么，为什么这么配置
- 如果是配置寄存器，说明每个参数的含义
只输出一个 JSON 对象，不要多余文字。字段：
- line: 行号（数字）
- code: 该行代码原文（string）
- explanation: 通俗易懂的讲解（string）
- why: 为什么需要这行代码，不写会怎样（string）)";

std::optional<json> LlmClient::explain_line(const std::string& code, int line_no) {
    if (code.empty()) return std::nullopt;
    const size_t max_len = 12000;
    std::string c = code.size() > max_len ? utf8_prefix(code, max_len) : code;
    // 提取指定行
    std::istringstream iss(c);
    std::string line;
    int cur = 0;
    std::string target;
    while (std::getline(iss, line)) {
        ++cur;
        if (cur == line_no) { target = line; break; }
    }
    if (target.empty() && cur < line_no) return std::nullopt;
    std::string user = "代码（含行号）：\n";
    iss.clear(); iss.str(c);
    cur = 0;
    while (std::getline(iss, line)) {
        ++cur;
        user += std::to_string(cur) + ": " + line + "\n";
        if (cur > 400) break;
    }
    user += "\n请讲解第 " + std::to_string(line_no) + " 行。";
    return chat(kExplainLinePrompt, user);
}

// ---------- 从一句话直接产出多文件工程（区别于模板拼装） ----------
const char* kGenProjectPrompt = R"(你是嵌入式工程脚手架生成器。根据用户需求与已分配引脚，输出一个可直接编译的完整工程源码集合。
只输出一个 JSON 对象，不要 markdown 代码围栏、不要解释文字。格式：
{"summary":"一句话说明这个工程做了什么","files":[{"path":"src/main.c","content":"完整文件内容"}]}
硬性规则：
1. path 必须是工程内相对路径，只能包含字母数字下划线点横线斜杠，禁止绝对路径、禁止 ".."；
2. 允许的扩展名：.c .h .cpp .hpp .ino .md .json；最多 12 个文件，单个文件不超过 64KB；
3. STM32 平台：必须有一个文件包含 int main(void)，入口调用 HAL_Init() 与 SystemClock_Config()，
   并在同一文件或单独文件里提供 void SystemClock_Config(void) 与 void Error_Handler(void) 的实现；
   只能 #include "stm32f1xx_hal.h" 与工程内的头文件，禁止使用标准库之外的三方库；
   代码要能被 arm-none-eabi-gcc -mcpu=cortex-m3 -mthumb -Os -DSTM32F103xB -DUSE_HAL_DRIVER 编译通过；
4. 不要输出启动文件（startup_*.s）、链接脚本（*.ld）、system_stm32f1xx.c、stm32f1xx_hal_conf.h，构建引擎会自动补；
5. 只能使用给定的已分配引脚（assigns），不得自行发明引脚；引脚冲突时在 summary 里说明；
6. 必须校验输入（例如 DHT11 校验和）、避免无限阻塞；中断里不要调用 HAL_Delay；
7. Arduino 平台：输出 src/main.ino，用 pinMode/digitalWrite 等 Arduino API，不要写 main()；
8. 注释用中文，代码风格保持简洁可读。)";

std::optional<json> LlmClient::generate_project(const json& spec, const std::string& platform,
                                                const std::string& mcu) {
    json ctx{
        {"platform", platform},
        {"mcu", mcu},
        {"spec", spec}
    };
    return chat(kGenProjectPrompt, "需求与已分配引脚：\n" + ctx.dump(2));
}

} // namespace mwb
