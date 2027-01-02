#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#endif
#include "llm.h"
#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#else
#include "httplib.h"
#endif
#include <fstream>
#include <string>
#include <vector>
#include <cstdlib>
#include <sstream>
#include <filesystem>
#include <regex>
#include <algorithm>
#include <set>
#ifndef _WIN32
#include <chrono>
#include <thread>
#endif

namespace mwb {

namespace {
thread_local json request_error = json::object();
thread_local std::string truncated_content = std::string();
thread_local std::weak_ptr<std::atomic<bool>> cancellation;

void sleep_ms(int ms) {
#ifdef _WIN32
    Sleep(static_cast<DWORD>(ms));
#else
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
#endif
}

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

#ifdef _WIN32
static std::wstring to_wide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}
#endif

// ---------- HTTP POST（Windows WinHTTP / 其他平台 cpp-httplib） ----------
static std::string http_post(const std::string& url, const std::string& body,
                             const std::string& api_key, int timeout_ms = 60000) {
    request_error = json::object();
    UrlParts u = parse_url(url);
#ifndef _WIN32
    const std::string scheme = u.https ? "https://" : "http://";
    httplib::Client cli(scheme + u.host, u.port);
    cli.set_connection_timeout(10, 0);
    cli.set_read_timeout(timeout_ms / 1000, (timeout_ms % 1000) * 1000);
    cli.set_write_timeout(30, 0);
    httplib::Headers headers = {{"Content-Type", "application/json"}};
    if (!api_key.empty()) headers.emplace("Authorization", "Bearer " + api_key);
    auto res = cli.Post(u.path.c_str(), headers, body, "application/json");
    if (!res) {
        request_error = {{"kind", "network"}, {"message", "模型网络请求失败"}};
        return "";
    }
    if (res->status < 200 || res->status >= 300) {
        std::string detail = res->status == 401 || res->status == 403 ? "模型鉴权失败，请检查API Key与权限" :
            res->status == 402 ? "模型账户余额不足" : res->status == 429 ? "模型请求受限，请稍后重试" :
            res->status >= 500 ? "模型服务暂时不可用" : "模型请求参数或服务地址错误";
        request_error = {{"kind", "http"}, {"http_status", res->status},
                         {"message", detail + "（HTTP " + std::to_string(res->status) + "）"}};
    }
    if (res->body.size() > 16 * 1024 * 1024) {
        request_error = {{"kind", "response_size"}, {"message", "模型响应超过16MB"}};
        return "";
    }
    return res->body;
#else
    std::string result;

    HINTERNET hSession = WinHttpOpen(L"MiniEmbedBuddy/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                     WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) { request_error={{"kind","network"},{"code",GetLastError()},{"message","无法初始化模型网络连接"}}; return result; }

    HINTERNET hConnect = WinHttpConnect(hSession, to_wide(u.host).c_str(), (INTERNET_PORT)u.port, 0);
    if (!hConnect) { request_error={{"kind","network"},{"code",GetLastError()},{"message","无法连接模型服务"}}; WinHttpCloseHandle(hSession); return result; }

    DWORD flags = u.https ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"POST", to_wide(u.path).c_str(),
                                            NULL, WINHTTP_NO_REFERER,
                                            WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hRequest) { request_error={{"kind","network"},{"code",GetLastError()},{"message","无法创建模型请求"}}; WinHttpCloseHandle(hConnect); WinHttpCloseHandle(hSession); return result; }

    // Keep an unavailable provider from blocking the whole task pipeline.
    WinHttpSetTimeouts(hRequest, 10000, 10000, 30000, timeout_ms);

    std::string headers = "Content-Type: application/json\r\n";
    if (!api_key.empty()) headers += "Authorization: Bearer " + api_key + "\r\n";
    WinHttpAddRequestHeaders(hRequest, to_wide(headers).c_str(), (DWORD)-1L,
                             WINHTTP_ADDREQ_FLAG_ADD);

    BOOL ok = WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                 (LPVOID)body.data(), (DWORD)body.size(),
                                 (DWORD)body.size(), 0);
    if (ok) ok = WinHttpReceiveResponse(hRequest, NULL);
    if (!ok) {
        DWORD code=GetLastError();
        request_error={{"kind",code==ERROR_WINHTTP_TIMEOUT ? "timeout" : "network"},{"code",code},
            {"message",code==ERROR_WINHTTP_TIMEOUT ? "等待模型响应超时" : "模型网络请求失败"}};
    }
    if (ok) {
        DWORD status=0, length=sizeof(status);
        WinHttpQueryHeaders(hRequest,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX,&status,&length,WINHTTP_NO_HEADER_INDEX);
        if (status<200 || status>=300) {
            std::string detail = status==401 || status==403 ? "模型鉴权失败，请检查API Key与权限" :
                status==402 ? "模型账户余额不足" : status==429 ? "模型请求受限，请稍后重试" :
                status>=500 ? "模型服务暂时不可用" : "模型请求参数或服务地址错误";
            request_error={{"kind","http"},{"http_status",status},{"message",detail+"（HTTP "+std::to_string(status)+"）"}};
        }
        DWORD avail = 0;
        do {
            avail = 0;
            if (!WinHttpQueryDataAvailable(hRequest, &avail)) {
                request_error={{"kind","network"},{"code",GetLastError()},{"message","接收模型响应失败"}}; break;
            }
            if (avail <= 0) break;
            std::vector<char> buf(avail);
            DWORD read = 0;
            if (WinHttpReadData(hRequest, buf.data(), avail, &read) && read > 0)
                result.append(buf.data(), read);
            else { request_error={{"kind","network"},{"code",GetLastError()},{"message","读取模型响应失败"}}; break; }
            if (result.size()>16*1024*1024) { request_error={{"kind","response_size"},{"message","模型响应超过16MB"}}; break; }
        } while (avail > 0);
    }
    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return result;
#endif
}

const char* kParsePrompt = R"(你是单片机工程需求解析器。从用户输入提取字段，只输出一个 JSON 对象，不要多余文字。
字段：
- platform: 平台，arduino / stm32 / esp32，默认 stm32
- mcu: 具体型号，如 STM32F103C8T6 / ATmega328P / Arduino Nano / ATmega2560，默认 STM32F103C8T6
- features: 数组，外设/传感器，含 led / key / usart / timer / pwm / dht11 / buzzer / motor，其他器件用真实型号。TB6612属于motor，必须保留用户明确的器件和全部功能，不得改成LED或删掉复杂功能。
  * led=LED 输出，key=按键，usart=串口，timer=基础定时器，pwm=PWM 输出
  * 完整保留组合外设，dht11/buzzer 可以与 usart/timer/pwm 组合，不得删减功能
- requires_custom: 布尔值。涉及自定义器件、跨模块业务、状态机、协议/命令解析、缓冲/滤波/算法、多周期协作、非阻塞调度或复杂组合时为true。
  简单LED闪烁、按键翻转并串口输出、单路PWM、DHT11固定阈值报警可为false。即使外设常见，业务逻辑复杂也必须为true。
- requirements: 字符串数组，逐条列出原始需求中的功能、时序、数据处理及约束；不得用泛化的外设名代替业务要求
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

// 线上多用户模式：本次请求/任务携带的 Key。
// 只在内存里透传，绝不写盘、也绝不在任何接口返回给其它用户。
static thread_local std::string g_request_key;

void LlmClient::set_request_key(const std::string& key) { g_request_key = key; }
void LlmClient::clear_request_key() { g_request_key.clear(); }

// 有效 Key：请求携带的优先，其次才是服务端配置（本地单机用）
static std::string effective_api_key(const json& llm) {
    if (!g_request_key.empty()) return g_request_key;
    return configured_api_key(llm);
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
    if (!g_request_key.empty()) return true;      // 用户自带 Key（线上模式）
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
    for (size_t begin=0; begin<text.size(); ++begin) {
        if (text[begin]!='{' && text[begin]!='[') continue;
        std::string stack;
        bool quoted=false, escaped=false;
        for (size_t i=begin; i<text.size(); ++i) {
            const char c=text[i];
            if (quoted) {
                if (escaped) escaped=false;
                else if (c=='\\') escaped=true;
                else if (c=='"') quoted=false;
                continue;
            }
            if (c=='"') quoted=true;
            else if (c=='{' || c=='[') stack+=c;
            else if (c=='}' || c==']') {
                if (stack.empty() || (c=='}' ? stack.back()!='{' : stack.back()!='[')) break;
                stack.pop_back();
                if (stack.empty()) {
                    try { return json::parse(text.substr(begin,i-begin+1)); } catch (...) { break; }
                }
            }
        }
    }
    return std::nullopt;
}

std::optional<std::string> LlmClient::chat_raw(const std::string& system, const std::string& user) {
    return request_text(system,user,8192,false,120000);
}

json LlmClient::last_error() { return request_error; }
std::string LlmClient::last_truncated_content() { return truncated_content; }
void LlmClient::set_cancellation(const std::shared_ptr<std::atomic<bool>>& flag) { cancellation=flag; }

std::optional<std::string> LlmClient::request_text(const std::string& system, const std::string& user,
                                                int max_tokens, bool json_object, int timeout_ms) {
    request_error=json::object();
    truncated_content.clear();
    json cfg = load_config();
    const json& llm = cfg["llm"];
    // 用户自带 Key 时，即使服务端没配 config 也允许调用
    if (llm_forced_off() || (!llm.value("enabled", false) && g_request_key.empty())) {
        request_error={{"kind","disabled"},{"message","模型未启用"}};
        return std::nullopt;
    }
    std::string key = effective_api_key(llm);
    if (key.empty()) { request_error={{"kind","configuration"},{"message","未配置模型API Key"}}; return std::nullopt; }

    std::string base = llm.value("host", "https://api.deepseek.com");
    std::string path = llm.value("path", "/chat/completions");
    std::string model = llm.value("model", "deepseek-chat");
    std::string url = base + path;

    json body = {
        {"model", model},
        {"temperature", 0},
        {"max_tokens", max_tokens},
        {"messages", json::array({
            {{"role", "system"}, {"content", system}},
            {{"role", "user"}, {"content", user}}
        })}
    };
    if (json_object && base.find("deepseek.com")!=std::string::npos)
        body["response_format"]={{"type","json_object"}};

    std::string resp;
    for (int attempt=0; attempt<3; ++attempt) {
        resp = http_post(url, body.dump(), key, timeout_ms);
        const std::string kind = request_error.empty() ? std::string() : request_error.value("kind","");
        if (kind.empty() && !resp.empty()) break;
        const bool transient = kind=="network" || kind=="empty" || (kind.empty() && resp.empty());
        if (!transient || attempt==2) {
            if (kind.empty()) request_error={{"kind","empty"},{"message","模型服务返回空响应"}};
            return std::nullopt;
        }
        sleep_ms(400 * (attempt + 1));  // transient connection failure: retry briefly
    }
    json j;
    try { j = json::parse(resp); } catch (...) { request_error={{"kind","response_json"},{"message","模型服务响应不是有效JSON"}}; return std::nullopt; }
    if (j.contains("error")) { request_error={{"kind","provider"},{"message","模型服务报告错误，请检查模型、鉴权或账户状态"}}; return std::nullopt; }
    if (!j.contains("choices") || !j["choices"].is_array() || j["choices"].empty() || !j["choices"][0].is_object()) {
        request_error={{"kind","protocol"},{"message","模型响应缺少有效choices"}}; return std::nullopt;
    }
    const auto& choice=j["choices"][0];
    const auto reason=choice.contains("finish_reason") && choice["finish_reason"].is_string()
        ? choice["finish_reason"].get<std::string>() : std::string();
    if (!j["choices"][0].contains("message") || !j["choices"][0]["message"].is_object() ||
        !j["choices"][0]["message"].contains("content") || !j["choices"][0]["message"]["content"].is_string()) {
        request_error={{"kind","protocol"},{"message","模型没有返回文本content"}}; return std::nullopt;
    }
    auto content=j["choices"][0]["message"]["content"].get<std::string>();
    if (reason=="length") {
        // Keep the partial body so the caller can ask the model to continue where it stopped.
        truncated_content=content;
        request_error={{"kind","truncated"},{"message","模型输出达到长度上限，内容已截断"}}; return std::nullopt;
    }
    if (content.find_first_not_of(" \t\r\n")==std::string::npos) {
        request_error={{"kind","empty"},{"message","模型返回空内容"}}; return std::nullopt;
    }
    return content;
}

std::optional<json> LlmClient::chat(const std::string& system, const std::string& user) {
    auto raw = chat_raw(system, user);
    if (!raw) return std::nullopt;
    auto parsed=extract_json(*raw);
    if (!parsed) request_error={{"kind","content_json"},{"message","模型文本未形成完整JSON，可能存在截断或格式错误"}};
    return parsed;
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
    if(code.size()>64*1024) {
        request_error={{"kind","file_size"},{"message","待修复文件超过64KB，请按模块拆分；不会截断源码重写"}};
        return std::nullopt;
    }
    std::string user = "报错信息与工程接口：\n" + errors + "\n\n源代码（必须保留完整功能与所有公共接口）：\n" + code;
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
3. 最多12个补丁。相同根因的所有位置需一次修正，并同步头文件与实现；不要只改第一个报错。
   同一原片段需要在一个文件多处替换时，显式提供replace_all:true；否则find必须唯一。
   所有find均基于给出的原始快照，不依赖前一个补丁产生的新内容，补丁范围不得重叠。
   保持原工程SPL或HAL框架，SPL工程使用stm32f10x系列API，修复时保留所有业务功能和已有接口。
   #if/#elif只能比较预处理整数，不能直接比较GPIOA/TIM3等外设指针宏、TIM_Channel_1等含类型转换的SPL常量。
   此类配置请使用纯整数选择宏并全面同步所有条件，或对当前硬件采用普通C条件和SPL调用。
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
2. 允许的扩展名：.c .h .cpp .hpp .ino .md .json；最多 16 个文件，单个文件不超过 64KB；
3. STM32平台使用ST SPL标准外设库，禁止HAL和stm32f1xx_hal.h。输出Core/Src/main.c、
   Core/Src/board.c、Core/Inc/board.h、Core/Inc/stm32f10x_conf.h，以及每个器件独立.c/.h文件。
   main调用Board_Init或SystemClock_Config，提供完整时钟配置和Error_Handler。使用stm32f10x.h、
   GPIO_Init、RCC_APB2PeriphClockCmd、TIM_TimeBaseInit等SPL API。默认F103C8T6、HSE8MHz。
4. 不输出ST厂商库和启动文件。README.md必须给出ST SPL、CMSIS、Keil的接入步骤及包含路径。
5. original_request是原始需求，required_devices中的每个器件必须有以器件名命名的独立.c/.h驱动。
   保留用户指定引脚、协议和所有业务功能。无分配引脚时可选择合法引脚并在README列出假设、
   资源分配与冲突检查。有已分配引脚时必须使用，不得用其他外设模板代替。
6. 校验输入并限制等待超时，中断仅收集事件。main必须实际调用所需驱动，提供完整业务实现，禁止空函数或TODO代替需求。
   Error_Handler、SysTick_Handler、Board_Init和时钟函数分别只能有一个定义，避免多文件链接冲突。
7. Arduino 平台：输出 src/main.ino，用 pinMode/digitalWrite/analogRead/analogWrite 等 Arduino API，不要写 main()；
   按板型使用真实引脚：Uno/Nano 的 I2C 为 A4(SDA)/A5(SCL)，Mega 2560 为 D20(SDA)/D21(SCL)；
   PWM 只能落在该板 PWM 脚；模拟量使用 A0-A5（Nano 另有 A6/A7，Mega 为 A0-A15）。
   需要独立驱动时同时输出 src/*.h 与 src/*.cpp，.ino 只保留 setup/loop 并调用驱动。
8. 注释用中文，代码风格保持简洁可读。)";

namespace {
std::string generation_manifest_error(json& plan, bool stm32) {
    if (!plan.is_object() || !plan.contains("files") || !plan["files"].is_array())
        return "模块规划必须含files数组";
    const auto& files=plan["files"];
    if (files.empty() || files.size()>16) return "文件数量需为1至16，请合并只负责常量的小模块";
    bool complete=true;
    for (const auto& f : files)
        complete=complete && f.is_object() && f.contains("content") && f["content"].is_string();
    std::set<std::string> names;
    bool main=false, readme=false;
    const std::regex path_pattern("(?:[A-Za-z0-9_-]+/)*[A-Za-z0-9_-]+\\.(c|h|cpp|hpp|ino|md|json)");
    for (const auto& f : files) {
        if (!f.is_object() || !f.contains("path") || !f["path"].is_string()) return "每项必须给出字符串path";
        auto path=f["path"].get<std::string>(), key=path;
        std::transform(key.begin(),key.end(),key.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
        if (!std::regex_match(path,path_pattern) || !names.insert(key).second) return "规划包含非法或大小写重复路径："+path;
        const auto base=key.substr(key.find_last_of('/')==std::string::npos ? 0 : key.find_last_of('/')+1);
        if (stm32 && !complete && (base=="board.c" || base=="board.h" || base=="mwb_config.h" || base=="stm32f10x_conf.h"))
            return path+"由系统提供，请从规划移除，不要重复生成";
        main=main || (stm32 ? key=="core/src/main.c" : key.size()>=4 && key.substr(key.size()-4)==".ino");
        readme=readme || key=="readme.md";
    }
    // Providers that ignore the manifest request may return a complete source object.
    // Preserve that protocol: firmware_codegen validates its content and sends semantic repair feedback.
    if (!complete && !main) return stm32 ? "缺少Core/Src/main.c主程序，请加入并实际调用驱动" : "缺少.ino草图，请加入setup/loop业务入口";
    if (!complete && !readme) return "缺少根目录README.md说明，请加入";
    if (!plan.contains("summary") || !plan["summary"].is_string()) plan["summary"]="按模块与接口逐文件生成";
    return "";
}

// Validate lexical completeness while ignoring comments, quoted strings and character constants.
// This catches a provider that reports finish_reason=stop despite returning half a function.
bool generation_balanced_source(const std::string& source, std::string& tokens) {
    int braces=0;
    tokens.assign(source.size(),' ');
    enum Mode {code, line_comment, block_comment, quoted, character} mode=code;
    bool escaped=false;
    for (size_t i=0;i<source.size();++i) {
        const char c=source[i], next=i+1<source.size()?source[i+1]:'\0';
        if (c=='\n') tokens[i]='\n';
        if (mode==line_comment) { if (c=='\n') mode=code; continue; }
        if (mode==block_comment) { if (c=='*' && next=='/') {mode=code;++i;} continue; }
        if (mode==quoted || mode==character) {
            if (escaped) escaped=false;
            else if (c=='\\') escaped=true;
            else if (c==(mode==quoted?'"':'\'')) mode=code;
            else if (c=='\n') return false;
            continue;
        }
        if (c=='/' && next=='/') {mode=line_comment;++i;}
        else if (c=='/' && next=='*') {mode=block_comment;++i;}
        else if (c=='"') mode=quoted;
        else if (c=='\'') mode=character;
        else {
            tokens[i]=c;
            if (c=='{') ++braces;
            else if (c=='}' && --braces<0) return false;
        }
    }
    return braces==0 && mode!=block_comment && mode!=quoted && mode!=character;
}

std::string generation_body_error(const std::string& path,const std::string& content,bool stm32,const json& headers) {
    if (content.find_first_not_of(" \t\r\n")==std::string::npos) return "当前文件为空，请输出完整正文";
    if (content.size()>64*1024) return "文件超过64KB，请精简实现并保留全部接口和功能";
    const bool source=std::regex_search(path,std::regex("\\.(c|h|cpp|hpp|ino)$"));
    if (!source) return "";
    std::string code;
    if (!generation_balanced_source(content,code)) return "源码的括号、注释或字符串未完整闭合，请返回完整文件，不要续写片段";
    if (stm32 && (std::regex_search(code,std::regex("\\bHAL_[A-Za-z0-9_]+|stm32f[0-9x]+_hal")) ||
        std::regex_search(content,std::regex("(^|\\n)[ \\t]*#[ \\t]*include[ \\t]*[<\"]stm32f[0-9x]+_hal"))))
        return "当前平台是STM32 SPL标准库，请将HAL实现改为SPL，保留功能";
    if (std::regex_search(content,std::regex("\\b(TODO|FIXME|IMPLEMENT_ME)\\b|not implemented",std::regex::icase)))
        return "当前源码仍包含待实现占位，请实现完整驱动和业务，不要用TODO交付";
    if (stm32) {
        const std::regex non_integer("\\b(GPIO[A-G]|TIM[0-9]+|USART[0-9]+|UART[0-9]+|I2C[0-9]+|SPI[0-9]+|ADC[0-9]+|DMA[0-9]+(_Channel[0-9]+)?|TIM_Channel_[1-4]|GPIO_Pin_[0-9]+|RCC_(APB[12]|AHB)Periph_[A-Za-z0-9_]+)\\b");
        std::string definitions=code;
        for (const auto& header:headers.items()) if(header.value().is_string()) {
            std::string header_tokens;
            generation_balanced_source(header.value().get<std::string>(),header_tokens);
            definitions+='\n'+header_tokens;
        }
        const std::regex define("(^|\\n)[ \\t]*#[ \\t]*define[ \\t]+([A-Za-z_][A-Za-z0-9_]*)[ \\t]+([^\\n]*)");
        std::set<std::string> unsafe_aliases;
        auto unsafe=[&](const std::string& expression) {
            if(std::regex_search(expression,non_integer))return true;
            for(const auto& alias:unsafe_aliases)
                if(std::regex_search(expression,std::regex("\\b"+alias+"\\b")))return true;
            return false;
        };
        for(int pass=0;pass<8;++pass) {
            const auto before=unsafe_aliases.size();
            for(std::sregex_iterator it(definitions.begin(),definitions.end(),define),end;it!=end;++it)
                if(unsafe((*it)[3].str()))unsafe_aliases.insert((*it)[2].str());
            if(unsafe_aliases.size()==before)break;
        }
        const std::regex conditional("(^|\\n)[ \\t]*#[ \\t]*(if|elif)[ \\t]+([^\\n]*)");
        for(std::sregex_iterator it(code.begin(),code.end(),conditional),end;it!=end;++it) {
            auto condition=std::regex_replace((*it)[3].str(),std::regex("\\bdefined[ \\t]*(\\([ \\t]*[A-Za-z_][A-Za-z0-9_]*[ \\t]*\\)|[A-Za-z_][A-Za-z0-9_]*)"),"1");
            if(unsafe(condition))return "#if/#elif使用了SPL外设指针或带类型转换的常量（或其别名），预处理器只接受整数。请用纯整数选择宏或普通C条件，并修正当前文件所有同类位置";
        }
        for (const auto* fn : {"Board_Init","Board_GetMs","Board_DelayMs","Board_DelayUs","Error_Handler","SysTick_Handler","SystemClock_Config"})
            if (std::regex_search(code,std::regex(std::string("\\b")+fn+"\\s*\\([^(){};]*\\)\\s*\\{")))
                return std::string(fn)+"由系统实现，请仅包含board.h并调用，不要重复定义";
        if (path=="Core/Src/main.c" && !std::regex_search(code,std::regex("\\bint\\s+main\\s*\\([^)]*\\)\\s*\\{")))
            return "main.c缺少完整int main函数实现";
    } else if (path.size()>=4 && path.substr(path.size()-4)==".ino") {
        if (!std::regex_search(code,std::regex("\\bvoid\\s+setup\\s*\\(\\s*(void)?\\s*\\)\\s*\\{")) ||
            !std::regex_search(code,std::regex("\\bvoid\\s+loop\\s*\\(\\s*(void)?\\s*\\)\\s*\\{")))
            return "Arduino草图缺少完整setup/loop实现";
    }
    return "";
}
}

std::optional<json> LlmClient::generate_project(const json& spec, const std::string& platform,
                                                const std::string& mcu) {
    json devices = json::array();
    std::set<std::string> seen_dev;
    auto add_dev = [&](std::string n) {
        std::transform(n.begin(),n.end(),n.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
        if (!std::regex_match(n,std::regex("[a-z][a-z0-9_-]{1,39}")) || !seen_dev.insert(n).second) return;
        devices.push_back(n);
    };
    // Pins, feature labels and guessed template names are not physical device models.
    // Requiring a separate device driver for every pin caused otherwise valid plans to fail.
    if (spec.contains("required_devices") && spec["required_devices"].is_array())
        for (const auto& f : spec["required_devices"])
            if (f.is_string()) add_dev(f.get<std::string>());

    std::string original;
    for (const auto* field : {"original_request","requirement","input"})
        if (spec.contains(field) && spec[field].is_string() && !spec[field].get<std::string>().empty()) {
            original=spec[field].get<std::string>(); break;
        }

    json ctx{
        {"platform", platform},
        {"mcu", mcu},
        {"spec", spec},
        {"original_request", original},
        {"required_devices", devices}
    };
    if (spec.contains("recalled_memory"))
        ctx["recalled_memory"] = spec["recalled_memory"];
    if (spec.contains("recalled_preferences"))
        ctx["recalled_preferences"] = spec["recalled_preferences"];
    if (spec.value("mode","")!="custom")
        return chat(kGenProjectPrompt, "需求与已分配引脚：\n" + ctx.dump(2));

    const bool stm32=platform=="stm32";
    if (stm32) {
        ctx["provided_headers"]={{"Core/Inc/board.h",
            "#include \"mwb_config.h\"\nvoid Board_Init(void);\nuint32_t Board_GetMs(void);\n"
            "void Board_DelayMs(uint32_t milliseconds);\nvoid Board_DelayUs(uint32_t microseconds);\nvoid Error_Handler(void);\n"}};
        ctx["provided_runtime"]="HCLK=72MHz，PCLK1=36MHz，PCLK2=72MHz；TIM1及TIM2/3/4计数输入时钟均为72MHz。8MHz HSE，1ms SysTick；board.h间接包含stm32f10x.h。"
            "Board_Init配置时钟和滴答，并禁用JTAG保留SWD。不要重新实现SysTick或板级函数。";
    }

    namespace fs=std::filesystem;
    const std::string task_id=spec.value("_task_id","");
    const bool progress_enabled=std::regex_match(task_id,std::regex("task_[0-9]+"));
    auto progress=[&](const std::string& stage,const std::string& path,int completed,int total) {
        if (!progress_enabled) return;
        try {
            const auto dir=fs::path("output")/task_id;
            fs::create_directories(dir);
            auto tmp=dir/"generation_progress.tmp";
            std::ofstream f(tmp,std::ios::binary);
            f << json{{"stage",stage},{"file",path},{"completed",completed},{"total",total},
                {"error",request_error}}.dump(2);
            f.close();
            if (f) fs::rename(tmp,dir/"generation_progress.json");
        } catch (...) { /* Progress reporting does not replace the code-generation result. */ }
    };
    auto ask=[&](const std::string& system,json input,int budget) -> std::optional<json> {
        for (int attempt=0; attempt<2; ++attempt) {
            const auto flag=cancellation.lock();
            if (flag && flag->load()) {
                request_error={{"kind","cancelled"},{"message","用户已取消生成"}}; return std::nullopt;
            }
            auto raw=request_text(system,input.dump(2),budget,true,120000);
            if (raw) {
                auto result=extract_json(*raw);
                if (result) {
                    const auto error=generation_manifest_error(*result,stm32);
                    if (error.empty()) return result;
                    request_error={{"kind","manifest"},{"message",error}};
                    input["previous_manifest"]=*result;
                } else request_error={{"kind","content_json"},{"message","模块规划未形成完整JSON"}};
            }
            const std::string kind=request_error.value("kind","");
            const int status=request_error.value("http_status",0);
            if (kind=="http" && status!=429 && status<500) return std::nullopt;
            input["retry_feedback"]=request_error.value("message","请返回完整JSON");
            if (kind=="truncated") budget=8192;
            if (kind=="network" || kind=="timeout" || status==429 || status>=500) sleep_ms(500);
        }
        return std::nullopt;
    };
    progress("planning","",0,0);
    const std::string manifest_prompt=
        "你是嵌入式工程脚手架生成器的架构与接口设计助手。保留original_request中的全部业务要求，"
        "只设计完成要求所需的接口和硬件分支；未指定的关键硬件类型选择单一合理方案，并在summary/README说明假设。"
        "不要擅自扩展兼容所有型号或同时实现用户未要求的多种工作模式。"
        "spec.requirements中的业务条目也需实现，不能因常见外设而改成简单示例。"
        "required_devices只表示用户指定器件型号，每个型号安排独立.c/.h；引脚和普通feature不是器件型号。"
        "本轮只设计模块和接口，禁止输出文件正文。返回JSON对象"
        "{\"summary\":\"整体方案和假设\",\"files\":[{\"path\":\"Core/Inc/device.h\",\"purpose\":\"职责\","
        "\"interface\":\"完整的公共函数声明、数据类型及使用约束\"}],"
        "\"connections\":[{\"name\":\"器件或模块名\",\"device_pin\":\"器件端子名\",\"pin\":\"PB8\","
        "\"type\":\"digital/pwm/i2c/uart/analog/power\",\"voltage\":\"3.3V\",\"desc\":\"信号与驱动级说明\"}]}。"
        "connections列出每根实际外接信号，UART的device_pin是对端RX/TX，必须交叉连接；"
        "TB6612每个方向/PWM/STBY信号分别列出，VM是独立电机电源。"
        "代码与README必须遵守同一connections；用清晰的GPIO端口/引脚常量初始化，禁止另选引脚。"
        "最多16个文件，明确模块依赖、唯一公共接口、资源分配和应用调用流程，包含根目录README.md。"
        "函数声明、参数类型和错误返回语义需完整。不要输出厂商SDK、启动文件或空的待实现模块。"
        "有retry_feedback或spec.validation_feedback时必须纠正指出的问题，再返回完整规划。"
        "STM32平台使用SPL标准库，系统已提供provided_headers及board.c/mwb_config.h/stm32f10x_conf.h、"
        "Keil/CMSIS/SPL接入脚本；请勿规划这些文件或重复定义板级时钟/滴答。使用Core/Src/main.c调用Board_Init及业务模块。"
        "STM32硬件规则：用硬件I2C时等待ADDR必须调用I2C_CheckEvent（不能只用I2C_GetFlagStatus，它不会清ADDR）；"
        "用ADC时必须先RCC_ADCCLKConfig分频使ADCCLK≤14MHz（如RCC_PCLK2_Div6）；用软件I2C则自行实现SCL/SDA时序，选择在README说明。"
        "使用任何GPIOx/外设前必须先使能对应RCC时钟；TIM3默认映射为CH1=PA6、CH2=PA7、CH3=PB0、CH4=PB1，输入捕获通道必须与引脚一致；"
        "SSD1306用页地址命令(0xB0/0x00/0x10)时初始化须设页寻址(0x20,0x02)，用水平寻址(0x20,0x00)时须用0x21/0x22设窗口，不能混用；"
        "ULN2003的IN1~IN4接MCU GPIO、OUT1~OUT4接电机四相，不要写反。"
        "其他硬性规则：SSD1306字符显示必须内置5x7/6x8字库点阵表，不能把ASCII编号写入显存；"
        "BMP280温度补偿严格采用Bosch官方整数公式（var1=(((adc_T>>3)-(dig_T1<<1))*dig_T2)>>11；"
        "var2=((((adc_T>>4)-dig_T1)*((adc_T>>4)-dig_T1))>>12)*dig_T3>>14；T=(t_fine*5+128)>>8），不要改写缩放；"
        "TIM_Period/TIM_Prescaler/比较值都是16位，不得超过65535；"
        "ADC校准用ADC_GetResetCalibrationStatus()/ADC_GetCalibrationStatus()等待，不要用不存在的ADC_FLAG_RSTCAL/CAL或等EOC；"
        "SPI1默认引脚PA5/PA6/PA7，用PB3/PB4/PB5必须先GPIO_PinRemapConfig(GPIO_Remap_SPI1, ENABLE)并关闭JTAG；"
        "硬件I2C的BUSY标志空闲时为RESET，等待BUSY要用==SET而不是==RESET；"
        "RC522寻卡REQA/WUPA必须是7位短帧（TxLastBits=7），防冲突帧带BCC校验，不要漏判TimerIRq。"
        "Arduino平台使用Arduino API与一个.ino入口(setup/loop)，独立.h/.cpp驱动，不使用STM32板级API。"
        "按目标板卡使用真实引脚：Arduino Uno/Nano 的 I2C 为 A4/A5，Mega 2560 为 D20/D21；"
        "PWM、模拟口、UART 必须来自该板引脚表。connections 中的 pin 使用 D13/A0 这类板级名称。";
    auto plan=ask(manifest_prompt,ctx,4096);
    if (!plan) { progress("failed","",0,0); return std::nullopt; }
    if (!plan->is_object() || !plan->contains("files") || !(*plan)["files"].is_array()) {
        request_error={{"kind","manifest"},{"message","模块规划缺少files列表"}};
        progress("failed","",0,0); return std::nullopt;
    }
    // A provider may still return the complete object despite being asked for a manifest.
    bool complete=!(*plan)["files"].empty();
    for (const auto& f : (*plan)["files"])
        complete=complete && f.is_object() && f.contains("content") && f["content"].is_string();
    if (complete) {
        progress("validating","",static_cast<int>((*plan)["files"].size()),static_cast<int>((*plan)["files"].size()));
        return plan;
    }
    auto entries=(*plan)["files"];
    if (entries.empty() || entries.size()>16) {
        request_error={{"kind","manifest"},{"message","模块规划的文件数量需为1至16"}};
        progress("failed","",0,0); return std::nullopt;
    }
    std::set<std::string> names;
    for (const auto& file : entries) {
        if (!file.is_object() || !file.contains("path") || !file["path"].is_string()) {
            request_error={{"kind","manifest"},{"message","模块规划缺少文件路径"}}; progress("failed","",0,0); return std::nullopt;
        }
        const auto path=file["path"].get<std::string>();
        std::string key=path;
        std::transform(key.begin(),key.end(),key.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});
        if (!std::regex_match(path,std::regex("[A-Za-z0-9_/-]+\\.(c|h|cpp|hpp|ino|md|json)")) ||
            path.front()=='/' || !names.insert(key).second) {
            request_error={{"kind","manifest"},{"message","模块规划包含非法或重复文件路径"}};
            progress("failed",path,0,static_cast<int>(entries.size())); return std::nullopt;
        }
    }
    auto priority=[](const json& f) {
        const auto path=f.at("path").get<std::string>();
        if (std::regex_search(path,std::regex("\\.(h|hpp)$"))) return 0;
        if (path.find("main.")!=std::string::npos || std::regex_search(path,std::regex("\\.ino$"))) return 2;
        if (path.size()>=3 && path.substr(path.size()-3)==".md") return 3;
        return 1;
    };
    std::stable_sort(entries.begin(),entries.end(),[&](const json& a,const json& b){return priority(a)<priority(b);});
    json files=json::array(), headers=json::object();
    const auto total=static_cast<int>(entries.size());
    for (const auto& file : entries) {
        const auto path=file.at("path").get<std::string>();
        progress("generating",path,static_cast<int>(files.size()),total);
        json input=ctx;
        input["module_plan"]=*plan;
        input["current_file"]=file;
        input["generated_headers"]=headers;
        std::optional<std::string> body;
        for (int attempt=0; attempt<2; ++attempt) {
            const auto flag=cancellation.lock();
            if (flag && flag->load()) { request_error={{"kind","cancelled"},{"message","用户已取消生成"}}; break; }
            auto raw=request_text(
                "你是嵌入式多文件工程开发助手。本轮只生成current_file指定的文件。直接输出完整文件正文，"
                "不要JSON包装，不要文件列表，不要解释。严格遵守module_plan的公共接口和generated_headers，"
                "原始需求original_request中的各项功能均需实现。STM32必须用SPL标准库，禁止HAL。"
                "provided_headers是系统提供的精确声明，generated_headers是已经生成的公共接口，必须使用其实际函数名和参数类型，"
                "不要凭空使用NVIC_InitStruct等不存在的SPL函数。board.h中的Board_Init/Board_GetMs/Board_DelayMs/Board_DelayUs/Error_Handler由系统提供，"
                "#if/#elif只允许纯整数条件，不能比较TIM3/GPIOA等外设指针或TIM_Channel_1等含类型转换的SPL常量；使用整数选择宏或普通C条件。"
                "无需重复定义。驱动需要有超时和错误处理，应用必须调用驱动。Markdown文件输出纯Markdown正文。"
                "每个静态辅助函数都应有实际调用方，不生成未使用的兼容函数，不保留未使用的占位标签或 goto。"
                "STM32硬件规则：用硬件I2C时等待ADDR必须调用I2C_CheckEvent（它读SR1后再读SR2来清ADDR；I2C_GetFlagStatus不会清ADDR）；"
                "用ADC时必须调用RCC_ADCCLKConfig把ADCCLK分频到≤14MHz（如RCC_PCLK2_Div6）；用软件I2C则自行实现SCL/SDA时序。"
                "任何GPIOx/外设使用前必须先使能对应RCC时钟；TIM3默认映射CH1=PA6、CH2=PA7、CH3=PB0、CH4=PB1，捕获/比较大通道必须与引脚一致；"
                "SSD1306页地址命令(0xB0/0x00/0x10)与水平寻址(0x20,0x00)不能混用；ULN2003的IN1~IN4接MCU GPIO、OUT1~OUT4接电机四相。"
                "其他硬性规则：SSD1306字符显示必须内置5x7/6x8字库点阵表，不能把ASCII编号写入显存；"
                "BMP280温度补偿严格采用Bosch官方整数公式（var1=(((adc_T>>3)-(dig_T1<<1))*dig_T2)>>11；"
                "var2=((((adc_T>>4)-dig_T1)*((adc_T>>4)-dig_T1))>>12)*dig_T3>>14；T=(t_fine*5+128)>>8），不要改写缩放；"
                "TIM_Period/TIM_Prescaler/比较值都是16位，不得超过65535；"
                "ADC校准用ADC_GetResetCalibrationStatus()/ADC_GetCalibrationStatus()等待，不要用不存在的ADC_FLAG_RSTCAL/CAL或等EOC；"
                "SPI1默认引脚PA5/PA6/PA7，用PB3/PB4/PB5必须先GPIO_PinRemapConfig(GPIO_Remap_SPI1, ENABLE)并关闭JTAG；"
                "硬件I2C的BUSY标志空闲时为RESET，等待BUSY要用==SET而不是==RESET；"
                "RC522寻卡REQA/WUPA必须是7位短帧（TxLastBits=7），防冲突帧带BCC校验，不要漏判TimerIRq。"
                "Arduino平台使用Arduino API，.ino提供setup/loop，不使用STM32板级函数。"
                "按板型使用合法数字口、模拟口、PWM 与 I2C 引脚；多文件时 .cpp 实现驱动，.ino 只做初始化与业务循环。"
                "如果存在retry_feedback，按反馈修复当前文件并输出完整正文，保持已确定的接口。",
                input.dump(2),attempt==0 ? 4096 : 8192,false,120000);
            if (raw) {
                auto content=*raw;
                const std::string fence(3,static_cast<char>(96));
                auto begin=content.find_first_not_of(" \r\n\t");
                if (begin!=std::string::npos && content.compare(begin,3,fence)==0) {
                    auto first=content.find('\n',begin), last=content.rfind(fence);
                    if (first!=std::string::npos && last>first) content=content.substr(first+1,last-first-1);
                }
                auto wrapped=extract_json(content);
                if (wrapped && wrapped->is_object() && wrapped->contains("path") &&
                    (*wrapped)["path"]==path && wrapped->contains("content") && (*wrapped)["content"].is_string())
                    content=(*wrapped)["content"].get<std::string>();
                std::string error;
                const auto begin_content=content.find_first_not_of(" \t\r\n");
                if (!std::regex_search(path,std::regex("\\.json$")) && wrapped && wrapped->is_object() && begin_content!=std::string::npos && content[begin_content]=='{' &&
                    (wrapped->contains("files") || wrapped->contains("path") || wrapped->contains("content")))
                    error="本轮只需要当前文件的正文，不是其他文件或文件列表JSON；请返回"+path+"的完整正文";
                else error=generation_body_error(path,content,stm32,headers);
                if (error.empty()) {
                    body=content; break;
                }
                request_error={{"kind","file_content"},{"message",error}};
                input["previous_file"]=utf8_prefix(content,24000);
            }
            const int status=request_error.value("http_status",0);
            if (status && status!=429 && status<500) break;
            input["retry_feedback"]=request_error.value("message","请返回当前文件的完整正文");
            if (status==429 || status>=500 || request_error.value("kind","")=="network" || request_error.value("kind","")=="timeout")
                sleep_ms(500);
        }
        if (!body && request_error.value("kind","")=="truncated") {
            // The provider hit max_tokens. Ask it to continue from the cut-off point
            // instead of re-generating the whole file (which truncates again for large files).
            std::string combined=LlmClient::last_truncated_content();
            auto utf8_tail=[](const std::string& s,size_t max_bytes) {
                if (s.size()<=max_bytes) return s;
                size_t start=s.size()-max_bytes;
                while (start<s.size() && (static_cast<unsigned char>(s[start])&0xC0U)==0x80U) ++start;
                return s.substr(start);
            };
            auto strip_continuation_fence=[](std::string s) {
                const std::string fence(3,static_cast<char>(96));
                const auto first=s.find_first_not_of(" \t\r\n");
                if (first!=std::string::npos && s.compare(first,3,fence)==0) {
                    const auto nl=s.find('\n',first);
                    if (nl!=std::string::npos) s.erase(0,nl+1);
                }
                const auto last=s.rfind(fence);
                if (last!=std::string::npos && s.find_first_not_of(" \t\r\n",last+3)==std::string::npos)
                    s.erase(last);
                return s;
            };
            const std::string continue_sys=
                "你是嵌入式多文件工程开发助手。上一次输出在写当前文件时因长度上限被截断。"
                "本轮只输出 current_file 指定文件从截断处开始的剩余内容：不要重复任何已经输出的内容，"
                "不要重写文件开头，不要输出解释，不要输出```代码块标记。保持已输出部分的接口、命名和风格一致。"
                "STM32 使用 SPL 标准库；Arduino 使用 Arduino API；Markdown 直接输出正文。";
            for (int extra=0; extra<3 && !combined.empty() && combined.size()<=64*1024; ++extra) {
                const auto flag=cancellation.lock();
                if (flag && flag->load()) { request_error={{"kind","cancelled"},{"message","用户已取消生成"}}; break; }
                json cinput=ctx;
                cinput["module_plan"]=*plan;
                cinput["current_file"]=file;
                cinput["generated_headers"]=headers;
                cinput["previous_file"]=utf8_tail(combined,12000);
                cinput["continuation_note"]="上一次输出被截断。请紧接 previous_file 的最后一行继续输出剩余内容，只输出剩余部分。";
                auto more=request_text(continue_sys, cinput.dump(2), 4096, false, 120000);
                std::string piece;
                bool was_truncated=false;
                if (more) piece=*more;
                else if (request_error.value("kind","")=="truncated") {
                    piece=LlmClient::last_truncated_content(); was_truncated=true;
                } else break;
                piece=strip_continuation_fence(piece);
                if (piece.empty()) break;
                const size_t head_pos=combined.find_first_not_of(" \r\n\t");
                const std::string head=head_pos==std::string::npos ? std::string()
                    : combined.substr(head_pos,std::min<size_t>(40,combined.size()-head_pos));
                if (head.size()>=16 && piece.size()>combined.size()/2 && piece.find(head)!=std::string::npos)
                    combined=piece;  // provider restarted the whole file instead of continuing
                else
                    combined+=piece;
                if (combined.size()>64*1024) break;
                if (generation_body_error(path,combined,stm32,headers).empty()) { body=combined; break; }
                if (!was_truncated && request_error.value("kind","")=="truncated") break;
            }
            if (body) {
                request_error=json::object();
            } else if (!combined.empty() && combined.size()<=64*1024) {
                const std::string cont_error=generation_body_error(path,combined,stm32,headers);
                if (cont_error.empty()) { body=combined; request_error=json::object(); }
                else request_error={{"kind","truncated"},{"file",path},
                    {"message","模型输出达到长度上限，续写后仍不完整："+cont_error}};
            } else {
                request_error={{"kind","truncated"},{"file",path},{"message","模型输出达到长度上限，内容已截断"}};
            }
        }
        if (!body) {
            if (request_error.empty()) request_error={{"kind","file_protocol"},{"message","当前文件缺少完整正文"}};
            request_error["file"]=path;
            progress("failed",path,static_cast<int>(files.size()),total); return std::nullopt;
        }
        const auto content=*body;
        if (content.size()>64*1024) {
            request_error={{"kind","file_size"},{"file",path},{"message","当前文件超过64KB"}};
            progress("failed",path,static_cast<int>(files.size()),total); return std::nullopt;
        }
        files.push_back({{"path",path},{"content",content}});
        if (priority(file)==0) headers[path]=content;
        if (progress_enabled) {
            try {
                const auto target=fs::path("output")/task_id/"generation"/fs::path(path);
                fs::create_directories(target.parent_path());
                std::ofstream saved(target,std::ios::binary); saved<<content;
            } catch (...) { /* The final transactional file writer reports disk failures. */ }
        }
    }
    progress("validating","",total,total);
    return json{{"summary",plan->value("summary","按模块与接口逐文件生成")},{"files",files},
        {"connections",plan->value("connections",json::array())},{"staged_generation",true}};
}

} // namespace mwb
