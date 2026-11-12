#include "agent.h"
#include "llm.h"
#include "library.h"
#include "build.h"
#include "periph.h"
#include "httplib.h"
#include <fstream>
#include <sstream>
#include <cstdlib>
#include <cstdio>
#include <iostream>
#include <filesystem>
#include <set>
#include <system_error>
#include <chrono>
#ifdef _WIN32
#include <windows.h>
#endif

using namespace mwb;
namespace fs = std::filesystem;

static std::string read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return "";
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

static json read_json_file(const std::string& path) {
    std::ifstream f(path);
    if (!f) return json();
    try {
        json j;
        f >> j;
        return j;
    } catch (...) { return json(); }
}

// 调用 Python 脚本提取 PDF 文本
static std::string extract_pdf_text(const std::string& path) {
    std::string cmd = "python extract_pdf.py \"" + path + "\"";
    FILE* f = _popen(cmd.c_str(), "rb");
    if (!f) return "";
    std::string out;
    char buf[8192];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    _pclose(f);
    return out;
}

static void use_executable_directory() {
#ifdef _WIN32
    wchar_t path[MAX_PATH] = {};
    DWORD len = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (len > 0 && len < MAX_PATH) {
        std::error_code ec;
        fs::current_path(fs::path(std::wstring(path, len)).parent_path(), ec);
    }
#endif
}

// ============================================================
// 运行环境依赖（Python / pypdf）：检测 + 授权后自动安装
// ============================================================
static std::string trim_copy(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\r' || s[b] == '\n' || s[b] == '\t')) ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\r' || s[e - 1] == '\n' || s[e - 1] == '\t')) --e;
    return s.substr(b, e - b);
}

static std::string find_python_exe() {
    if (const char* env = std::getenv("MINIBUDDY_PYTHON"))
        if (*env) return env;
#ifdef _WIN32
    wchar_t buf[4096] = {};
    DWORD n = SearchPathW(nullptr, L"python.exe", nullptr, 4096, buf, nullptr);
    if (n > 0 && n < 4096) {
        std::wstring ws(buf, n);
        return std::string(ws.begin(), ws.end());
    }
#endif
    return "";
}

static json python_status() {
    std::string py = find_python_exe();
    if (py.empty())
        return json{{"ok", false}, {"path", ""}, {"version", ""},
                    {"error", "未找到 python.exe（安装 Python 3 或设置 MINIBUDDY_PYTHON）"}};
    ProcResult pr = run_process(py, {"--version"}, "", 8000, 8192);
    std::string out = trim_copy(pr.stdout_text.empty() ? pr.stderr_text : pr.stdout_text);
    bool ok = pr.started && pr.exit_code == 0 && !out.empty();
    return json{{"ok", ok}, {"path", py}, {"version", out},
                {"error", ok ? "" : (pr.error.empty() ? "python --version 执行失败" : pr.error)}};
}

static json pypdf_status(const std::string& py, bool py_ok) {
    if (!py_ok)
        return json{{"ok", false}, {"version", ""}, {"error", "Python 未安装"}};
    ProcResult pr = run_process(
        py, {"-c", "import pypdf;print(getattr(pypdf,'__version__','unknown'))"},
        "", 15000, 16384);
    std::string out = trim_copy(pr.stdout_text);
    bool ok = pr.started && pr.exit_code == 0 && !out.empty();
    std::string err = trim_copy(pr.stderr_text + " " + pr.error);
    if (!ok && err.find("ModuleNotFoundError") != std::string::npos) err = "未安装";
    else if (err.size() > 200) err = err.substr(0, 200);
    return json{{"ok", ok}, {"version", out}, {"error", ok ? "" : err}};
}

static json deps_status() {
    json py = python_status();
    bool py_ok = py.value("ok", false);
    json pdf = pypdf_status(py.value("path", ""), py_ok);
    json tc = BuildEngine::probe_toolchain();
    json fw = BuildEngine::probe_firmware("STM32F103C8T6");
    json toolchain = json{{"ok", tc.value("arm_available", false)},
                          {"detail", tc.value("arm_version", "")}};
    std::string fw_detail = fw.value("path", "");
    if (fw_detail.empty()) fw_detail = fw.value("hal_conf", "");
    if (fw_detail.empty()) fw_detail = fw.value("cmsis_inc", "");
    json firmware = json{{"ok", fw.value("valid", false)}, {"detail", fw_detail}};
    json out;
    out["python"] = py;
    out["pypdf"] = pdf;
    out["toolchain"] = toolchain;
    out["firmware"] = firmware;
    out["install_supported"] = json::array({"pypdf"});
    return out;
}

static json install_pypdf_dep() {
    json py = python_status();
    if (!py.value("ok", false))
        return json{{"ok", false}, {"error", "Python 未安装，无法自动安装 pypdf"}, {"output", ""}};
    std::string exe = py.value("path", "");
    auto pip_install = [&](bool user_scope) {
        std::vector<std::string> args = {"-m", "pip", "install",
                                         "--disable-pip-version-check"};
        if (user_scope) args.push_back("--user");
        args.push_back("pypdf");
        return run_process(exe, args, "", 300000, 2 * 1024 * 1024);
    };
    ProcResult pr = pip_install(true);
    bool ok = pr.started && pr.exit_code == 0;
    std::string out = pr.stdout_text + pr.stderr_text;
    if (!ok && out.find("No module named pip") != std::string::npos) {
        run_process(exe, {"-m", "ensurepip", "--upgrade"}, "", 120000, 1024 * 1024);
        pr = pip_install(true);
        ok = pr.started && pr.exit_code == 0;
        out = pr.stdout_text + pr.stderr_text;
    }
    if (!ok) {
        pr = pip_install(false);
        ok = pr.started && pr.exit_code == 0;
        out = pr.stdout_text + pr.stderr_text;
    }
    json pdf = pypdf_status(exe, true);
    std::string tail = utf8_sanitize(trim_copy(out));
    if (tail.size() > 6000) tail = tail.substr(tail.size() - 6000);
    json r;
    r["ok"] = ok && pdf.value("ok", false);
    r["installed"] = pdf.value("ok", false);
    r["version"] = pdf.value("version", "");
    r["output"] = tail;
    r["error"] = r["ok"].get<bool>() ? ""
        : (pr.timed_out ? "pip 安装超时（网络较慢，请稍后重试）" : "pip 安装失败");
    return r;
}

int main() {
    use_executable_directory();
    int port = 8080;
    if (!std::getenv("PORT")) {
        std::ifstream config("config.json");
        if (config) {
            try { port = json::parse(config).value("port", 8080); } catch (...) { port = 8080; }
        }
    }
    if (const char* env = std::getenv("PORT")) {
        char* end = nullptr;
        long parsed = std::strtol(env, &end, 10);
        if (!end || *end != '\0' || parsed < 1 || parsed > 65535) {
            std::cerr << "Invalid PORT, expected 1..65535" << std::endl;
            return 2;
        }
        port = static_cast<int>(parsed);
    }
    if (port < 1 || port > 65535) {
        std::cerr << "Invalid configured port, expected 1..65535" << std::endl;
        return 2;
    }

    // 端口占用预检：Windows 的 SO_REUSEADDR 允许两个进程绑定同一端口，
    // 会出现“新实例也在监听、请求却被旧实例处理”的混乱，这里直接拦下。
    {
        httplib::Client probe("127.0.0.1", port);
        probe.set_connection_timeout(0, 500000);
        probe.set_read_timeout(0, 500000);
        auto r = probe.Get("/api/health");
        if (r) {
            bool ours = r->status == 200 && r->body.find("MiniEmbedBuddy") != std::string::npos;
            std::cerr << (ours
                ? "MiniEmbedBuddy is already running on port "
                : "Port is already in use by another HTTP service: ") << port << std::endl;
            std::cerr << "Close the old process (or change port in config.json) and retry." << std::endl;
            return 1;
        }
    }

    Agent agent;
    Library library;
    httplib::Server svr;

    svr.Get("/api/health", [&](const httplib::Request&, httplib::Response& res) {
        res.set_content(json{{"ok", true}, {"service", "MiniEmbedBuddy"},
                             {"port", port}, {"cwd", fs::current_path().string()}}.dump(),
                        "application/json; charset=utf-8");
    });

    // Studio 前端静态资源（CSS/JS）
    svr.set_mount_point("/static", "frontend");

    // 工作区：任务列表 + 已导入工程
    svr.Get("/api/workspace", [&](const httplib::Request&, httplib::Response& res) {
        res.set_content(agent.workspace().dump(), "application/json; charset=utf-8");
    });

    // 工程文件列表 / 文件内容（Studio 资源管理器）
    svr.Get(R"(/api/project/([a-zA-Z0-9_]+)/files)", [&](const httplib::Request& req, httplib::Response& res) {
        json j = agent.project_files(req.matches[1].str());
        if (j.contains("error")) res.status = 404;
        res.set_content(j.dump(), "application/json; charset=utf-8");
    });

    svr.Get(R"(/api/project/([a-zA-Z0-9_]+)/file)", [&](const httplib::Request& req, httplib::Response& res) {
        if (!req.has_param("path")) {
            res.status = 400;
            res.set_content("path required", "text/plain; charset=utf-8");
            return;
        }
        std::string base = req.has_param("base") ? req.get_param_value("base") : "work";
        bool ok = false;
        std::string err;
        std::string content = agent.project_file(req.matches[1].str(),
                                                 req.get_param_value("path"), base, ok, err);
        if (!ok) {
            res.status = 404;
            res.set_content(err, "text/plain; charset=utf-8");
            return;
        }
        res.set_content(content, "text/plain; charset=utf-8");
    });

    svr.Get("/", [](const httplib::Request&, httplib::Response& res) {
        std::string html = read_file("frontend/index.html");
        if (html.empty()) {
            res.status = 500;
            res.set_content(
                "<!doctype html><meta charset='utf-8'>"
                "<div style='font:15px/1.8 sans-serif;padding:40px;background:#0b111b;color:#d8e2ee'>"
                "<h2 style='color:#f59e0b'>找不到 frontend/index.html</h2>"
                "<p>请从完整工程目录运行 <b>minibuddy.exe</b>（不要只复制 exe 到其它目录）。</p>"
                "<p>当前工作目录：<code>" + fs::current_path().string() + "</code></p>"
                "<p>修复：在项目根目录执行 <code>bash build.sh</code>，再双击 <b>start.bat</b>。</p>"
                "</div>",
                "text/html; charset=utf-8");
            return;
        }
        res.set_content(html, "text/html; charset=utf-8");
    });

    svr.Get("/api/tools", [&](const httplib::Request&, httplib::Response& res) {
        res.set_content(agent.tools().dump(), "application/json; charset=utf-8");
    });

    svr.Get("/api/config", [&](const httplib::Request&, httplib::Response& res) {
        res.set_content(agent.llm_config().dump(), "application/json; charset=utf-8");
    });

    // ---------- 大模型 API 配置管理 ----------
    svr.Get("/api/llm", [](const httplib::Request&, httplib::Response& res) {
        res.set_content(LlmClient::get_config().dump(), "application/json; charset=utf-8");
    });
    svr.Post("/api/llm", [](const httplib::Request& req, httplib::Response& res) {
        json body;
        try { body = json::parse(req.body); } catch (...) {
            res.status = 400;
            res.set_content("{\"error\":\"bad json\"}", "application/json");
            return;
        }
        bool ok = LlmClient::update_config(body);
        res.set_content(json{{"ok", ok}}.dump(), "application/json; charset=utf-8");
    });
    svr.Post("/api/llm/test", [](const httplib::Request&, httplib::Response& res) {
        res.set_content(LlmClient::test_connection().dump(), "application/json; charset=utf-8");
    });

    svr.Post("/api/task", [&](const httplib::Request& req, httplib::Response& res) {
        json body;
        try { body = json::parse(req.body); } catch (...) {
            res.status = 400;
            res.set_content("{\"error\":\"bad json\"}", "application/json");
            return;
        }
        if (!body.is_object() || (body.contains("input") && !body["input"].is_string())) {
            res.status = 400;
            res.set_content("{\"error\":\"input must be a string\"}", "application/json");
            return;
        }
        std::string input = body.value("input", "");
        if (input.find_first_not_of(" \t\r\n") == std::string::npos) {
            res.status = 400;
            res.set_content("{\"error\":\"empty input\"}", "application/json");
            return;
        }
        if (input.size() > 8000) {
            res.status = 413;
            res.set_content("{\"error\":\"input too long (max 8000 bytes)\"}", "application/json");
            return;
        }
        std::string id = agent.submit(input);
        res.set_content(json{{"task_id", id}}.dump(), "application/json; charset=utf-8");
    });

    svr.Get(R"(/api/task/([a-zA-Z0-9_]+))", [&](const httplib::Request& req, httplib::Response& res) {
        std::string id = req.matches[1];
        json result = agent.status(id);
        if (result.contains("error")) res.status = 404;
        res.set_content(result.dump(), "application/json; charset=utf-8");
    });

    svr.Post(R"(/api/confirm/([a-zA-Z0-9_]+))", [&](const httplib::Request& req, httplib::Response& res) {
        std::string id = req.matches[1];
        bool ok = agent.confirm(id);
        res.set_content(json{{"ok", ok}}.dump(), "application/json; charset=utf-8");
    });

    // 取消任务（异步安全：设置跨线程取消标志）
    svr.Post(R"(/api/cancel/([a-zA-Z0-9_]+))", [&](const httplib::Request& req, httplib::Response& res) {
        std::string id = req.matches[1];
        bool ok = agent.cancel(id);
        res.set_content(json{{"ok", ok}}.dump(), "application/json; charset=utf-8");
    });

    svr.Get("/api/memory", [&](const httplib::Request&, httplib::Response& res) {
        res.set_content(agent.memory().dump(), "application/json; charset=utf-8");
    });

    svr.Get(R"(/api/zip/([a-zA-Z0-9_]+))", [](const httplib::Request& req, httplib::Response& res) {
        std::string id = req.matches[1];
        std::string data = read_file("output/" + id + "/project.zip");
        if (data.empty()) {
            res.status = 404;
            res.set_content("zip not found", "text/plain");
            return;
        }
        res.set_header("Content-Disposition", "attachment; filename=project.zip");
        res.set_content(data, "application/zip");
    });

    // ---------- 个人项目学习库 ----------
    svr.Get("/api/library", [&](const httplib::Request&, httplib::Response& res) {
        res.set_content(library.list().dump(), "application/json; charset=utf-8");
    });
    svr.Post("/api/library", [&](const httplib::Request& req, httplib::Response& res) {
        json body;
        try { body = json::parse(req.body); } catch (...) {
            res.status = 400;
            res.set_content("{\"error\":\"bad json\"}", "application/json");
            return;
        }
        if (!body.is_object() || (body.contains("title") && !body["title"].is_string())) {
            res.status = 400;
            res.set_content("{\"error\":\"title must be a string\"}", "application/json");
            return;
        }
        if (body.value("title", "").empty()) {
            res.status = 400;
            res.set_content("{\"error\":\"title required\"}", "application/json");
            return;
        }
        res.set_content(library.create(body).dump(), "application/json; charset=utf-8");
    });
    svr.Get(R"(/api/library/([a-zA-Z0-9_]+))", [&](const httplib::Request& req, httplib::Response& res) {
        json result = library.get(req.matches[1]);
        if (result.contains("error")) res.status = 404;
        res.set_content(result.dump(), "application/json; charset=utf-8");
    });
    svr.Delete(R"(/api/library/([a-zA-Z0-9_]+))", [&](const httplib::Request& req, httplib::Response& res) {
        bool ok = library.remove(req.matches[1]);
        res.set_content(json{{"ok", ok}}.dump(), "application/json; charset=utf-8");
    });
    svr.Post(R"(/api/library/save/([a-zA-Z0-9_]+))", [&](const httplib::Request& req, httplib::Response& res) {
        std::string id = req.matches[1];
        json task = agent.status(id);
        if (task.contains("error") || task.value("status", "") != "done") {
            res.status = 400;
            res.set_content("{\"error\":\"task not done\"}", "application/json");
            return;
        }
        json entry = library.save_from_task(task);
        res.set_content(entry.dump(), "application/json; charset=utf-8");
    });

    // ---------- 原理图助手（PDF 芯片手册解析） ----------
    svr.Post("/api/datasheet", [&](const httplib::Request& req, httplib::Response& res) {
        if (!req.is_multipart_form_data() || !req.form.has_file("file")) {
            res.status = 400;
            res.set_content("{\"error\":\"no file\"}", "application/json");
            return;
        }
        auto file = req.form.get_file("file");
        if (file.content.empty()) {
            res.status = 400;
            res.set_content("{\"error\":\"empty file\"}", "application/json");
            return;
        }
        fs::create_directories("uploads");
        std::string path = "uploads/datasheet.pdf";
        std::ofstream ofs(path, std::ios::binary);
        ofs.write(file.content.data(), (std::streamsize)file.content.size());
        ofs.close();

        std::string text = extract_pdf_text(path);
        json result;
        result["filename"] = file.filename;
        if (text.empty() || text.rfind("ERROR", 0) == 0) {
            res.status = 422;
            res.set_content(json{{"error", "PDF 文本提取失败，请安装 Python pypdf：python -m pip install pypdf"}}.dump(),
                            "application/json; charset=utf-8");
            return;
        }
        result["text_chars"] = (long long)text.size();
        result["preview"] = text.size() > 1500 ? text.substr(0, 1500) : text;

        auto summary = LlmClient::summarize_datasheet(text);
        if (summary) {
            result["summary"] = *summary;
            result["parsed_by_llm"] = true;
        } else {
            result["parsed_by_llm"] = false;
            result["summary"] = json{{"summary", "LLM 解析失败，请检查 config.json 配置后重试"}};
        }
        res.set_content(result.dump(), "application/json; charset=utf-8");
    });

    // ---------- 硬件故障诊断助手 ----------
    svr.Post("/api/debug", [&](const httplib::Request& req, httplib::Response& res) {
        json body;
        try { body = json::parse(req.body); } catch (...) {
            res.status = 400;
            res.set_content("{\"error\":\"bad json\"}", "application/json");
            return;
        }
        std::string symptom = body.value("symptom", "");
        if (symptom.find_first_not_of(" \t\r\n") == std::string::npos) {
            res.status = 400;
            res.set_content("{\"error\":\"symptom required\"}", "application/json");
            return;
        }
        res.set_content(agent.diagnose(symptom).dump(), "application/json; charset=utf-8");
    });

    // ---------- 代码行级讲解 ----------
    svr.Post("/api/explain", [](const httplib::Request& req, httplib::Response& res) {
        json body;
        try { body = json::parse(req.body); } catch (...) {
            res.status = 400;
            res.set_content("{\"error\":\"bad json\"}", "application/json");
            return;
        }
        std::string code = body.value("code", "");
        int line = body.value("line", 0);
        if (code.empty() || line <= 0) {
            res.status = 400;
            res.set_content("{\"error\":\"code and line required\"}", "application/json");
            return;
        }
        if (!LlmClient::enabled()) {
            res.status = 422;
            res.set_content(json{{"error", "讲解需要大模型：请先在 API 配置中填写 Key"}}.dump(),
                            "application/json; charset=utf-8");
            return;
        }
        // 大模型偶发返回非 JSON，重试最多 3 次，避免一次抖动就让前端报错
        std::optional<json> exp;
        for (int attempt = 0; attempt < 3 && !exp; ++attempt)
            exp = LlmClient::explain_line(code, line);
        if (!exp) {
            res.status = 422;
            res.set_content(json{{"error", "讲解失败：大模型多次返回异常，请稍后重试"}}.dump(),
                            "application/json; charset=utf-8");
            return;
        }
        res.set_content((*exp).dump(), "application/json; charset=utf-8");
    });

    // ---------- 构建验证（真实编译） ----------
    svr.Get("/api/toolchain", [](const httplib::Request&, httplib::Response& res) {
        json j = BuildEngine::probe_toolchain();
        j["firmware"] = BuildEngine::probe_firmware("STM32F103C8T6");
        res.set_content(j.dump(), "application/json; charset=utf-8");
    });

    // 运行环境依赖：检测（Python / pypdf / 工具链 / 固件包）
    svr.Get("/api/deps", [](const httplib::Request&, httplib::Response& res) {
        res.set_content(deps_status().dump(), "application/json; charset=utf-8");
    });

    // 授权后自动安装轻量依赖（当前支持 pypdf）
    svr.Post("/api/deps/install", [](const httplib::Request& req, httplib::Response& res) {
        json body;
        try { body = json::parse(req.body); } catch (...) {
            res.status = 400;
            res.set_content("{\"error\":\"bad json\"}", "application/json");
            return;
        }
        std::string name = body.value("name", "");
        if (name != "pypdf") {
            res.status = 400;
            res.set_content(json{{"ok", false},
                                 {"error", "仅支持自动安装 pypdf；工具链请按指引安装"}}.dump(),
                            "application/json; charset=utf-8");
            return;
        }
        res.set_content(install_pypdf_dep().dump(), "application/json; charset=utf-8");
    });

    // 外设组件库 + 平台能力（供前端/对接方查询）
    svr.Get("/api/peripherals", [](const httplib::Request& req, httplib::Response& res) {
        std::string mcu = req.has_param("mcu") ? req.get_param_value("mcu") : "STM32F103C8T6";
        res.set_content(peripherals_json(mcu).dump(), "application/json; charset=utf-8");
    });

    svr.Get(R"(/api/build/([a-zA-Z0-9_]+)/log)", [](const httplib::Request& req, httplib::Response& res) {
        std::string data = read_file("output/" + req.matches[1].str() + "/build/build_log.txt");
        if (data.empty()) {
            res.status = 404;
            res.set_content("build log not found", "text/plain; charset=utf-8");
            return;
        }
        res.set_header("Content-Disposition", "attachment; filename=build_log.txt");
        res.set_content(data, "text/plain; charset=utf-8");
    });

    svr.Get(R"(/api/build/([a-zA-Z0-9_]+)/report)", [](const httplib::Request& req, httplib::Response& res) {
        std::string data = read_file("output/" + req.matches[1].str() + "/build/build_report.md");
        if (data.empty()) {
            res.status = 404;
            res.set_content("build report not found", "text/plain; charset=utf-8");
            return;
        }
        res.set_header("Content-Disposition", "attachment; filename=build_report.md");
        res.set_content(data, "text/markdown; charset=utf-8");
    });

    // 构建进度 / 最终报告（前端实时展示编译进度、错误数、修复次数）
    svr.Get(R"(/api/build/([a-zA-Z0-9_]+))", [](const httplib::Request& req, httplib::Response& res) {
        std::string id = req.matches[1].str();
        std::string dir = "output/" + id + "/build";
        json progress = read_json_file(dir + "/progress.json");
        json report = read_json_file(dir + "/build_report.json");
        if (progress.is_null() && report.is_null()) {
            res.status = 404;
            res.set_content(json{{"error", "no build record"}}.dump(),
                            "application/json; charset=utf-8");
            return;
        }
        std::error_code ec;
        json out{
            {"task_id", id},
            {"progress", progress},
            {"report", report},
            {"has_log", fs::exists(dir + "/build_log.txt", ec)},
            {"has_report", fs::exists(dir + "/build_report.md", ec)}
        };
        res.set_content(out.dump(), "application/json; charset=utf-8");
    });

    // 构建产物下载（白名单，禁止路径穿越）
    svr.Get(R"(/api/artifact/([a-zA-Z0-9_]+)/([a-zA-Z0-9_.]+))", [](const httplib::Request& req, httplib::Response& res) {
        std::string id = req.matches[1].str();
        std::string name = req.matches[2].str();
        static const std::set<std::string> allowed = {"fw.elf", "fw.hex", "fw.bin", "fw.map"};
        if (!allowed.count(name)) {
            res.status = 404;
            res.set_content("artifact not allowed", "text/plain; charset=utf-8");
            return;
        }
        std::string data = read_file("output/" + id + "/build/" + name);
        if (data.empty()) {
            res.status = 404;
            res.set_content("artifact not found", "text/plain; charset=utf-8");
            return;
        }
        res.set_header("Content-Disposition", "attachment; filename=" + name);
        res.set_content(data, "application/octet-stream");
    });

    // ---------- 现有工程导入与修改 ----------
    svr.Post("/api/project/import", [&](const httplib::Request& req, httplib::Response& res) {
        std::string source;
        bool is_zip = false;
        if (req.is_multipart_form_data() && req.form.has_file("file")) {
            auto file = req.form.get_file("file");
            if (file.content.empty()) {
                res.status = 400;
                res.set_content(json{{"ok", false}, {"error", "上传文件为空"}}.dump(),
                                "application/json; charset=utf-8");
                return;
            }
            fs::create_directories("uploads");
            auto ts = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::system_clock::now().time_since_epoch()).count();
            source = "uploads/import_" + std::to_string(ts) + ".zip";
            std::ofstream ofs(source, std::ios::binary);
            ofs.write(file.content.data(), (std::streamsize)file.content.size());
            ofs.close();
            is_zip = true;
        } else {
            json body;
            try { body = json::parse(req.body); } catch (...) {
                res.status = 400;
                res.set_content(json{{"ok", false}, {"error", "bad json"}}.dump(),
                                "application/json; charset=utf-8");
                return;
            }
            source = body.value("path", "");
            is_zip = body.value("zip", false);
            if (source.empty()) {
                res.status = 400;
                res.set_content(json{{"ok", false},
                                     {"error", "请提供工程目录路径或上传 ZIP"}}.dump(),
                                "application/json; charset=utf-8");
                return;
            }
            std::string low = source;
            for (auto& c : low) c = (char)std::tolower((unsigned char)c);
            if (!is_zip && low.size() > 4 && low.substr(low.size() - 4) == ".zip") is_zip = true;
        }
        json info;
        std::string id = agent.import_project(source, is_zip, info);
        if (id.empty()) {
            res.status = 422;
            res.set_content(json{{"ok", false},
                                 {"error", info.value("error", "工程导入失败")}}.dump(),
                            "application/json; charset=utf-8");
            return;
        }
        res.set_content(json{{"ok", true}, {"project_id", id}, {"info", info}}.dump(),
                        "application/json; charset=utf-8");
    });

    svr.Get(R"(/api/project/([a-zA-Z0-9_]+))", [&](const httplib::Request& req, httplib::Response& res) {
        json info = agent.project_info(req.matches[1].str());
        if (info.contains("error")) res.status = 404;
        res.set_content(info.dump(), "application/json; charset=utf-8");
    });

    svr.Post(R"(/api/project/([a-zA-Z0-9_]+)/task)", [&](const httplib::Request& req, httplib::Response& res) {
        json body;
        try { body = json::parse(req.body); } catch (...) {
            res.status = 400;
            res.set_content(json{{"ok", false}, {"error", "bad json"}}.dump(),
                            "application/json; charset=utf-8");
            return;
        }
        std::string instruction = body.value("instruction", "");
        if (instruction.find_first_not_of(" \t\r\n") == std::string::npos) {
            res.status = 400;
            res.set_content(json{{"ok", false}, {"error", "instruction required"}}.dump(),
                            "application/json; charset=utf-8");
            return;
        }
        std::string task_id = agent.submit_project(req.matches[1].str(), instruction);
        if (task_id.empty()) {
            res.status = 404;
            res.set_content(json{{"ok", false}, {"error", "project not found"}}.dump(),
                            "application/json; charset=utf-8");
            return;
        }
        res.set_content(json{{"ok", true}, {"task_id", task_id}}.dump(),
                        "application/json; charset=utf-8");
    });

    // 修改计划 Diff / 变更清单 / 修改报告
    svr.Get(R"(/api/task/([a-zA-Z0-9_]+)/diff)", [](const httplib::Request& req, httplib::Response& res) {
        std::string id = req.matches[1].str();
        std::string data = read_file("output/" + id + "/diff.patch");
        if (data.empty()) data = read_file("output/" + id + "/plan/diff.patch");
        if (data.empty()) {
            res.status = 404;
            res.set_content("diff not found", "text/plain; charset=utf-8");
            return;
        }
        res.set_content(data, "text/plain; charset=utf-8");
    });

    svr.Get(R"(/api/task/([a-zA-Z0-9_]+)/changes)", [](const httplib::Request& req, httplib::Response& res) {
        std::string data = read_file("output/" + req.matches[1].str() + "/CHANGES.md");
        if (data.empty()) {
            res.status = 404;
            res.set_content("changes not found", "text/plain; charset=utf-8");
            return;
        }
        res.set_content(data, "text/markdown; charset=utf-8");
    });

    svr.Get(R"(/api/task/([a-zA-Z0-9_]+)/report)", [](const httplib::Request& req, httplib::Response& res) {
        std::string data = read_file("output/" + req.matches[1].str() + "/MODIFY_REPORT.md");
        if (data.empty()) {
            res.status = 404;
            res.set_content("report not found", "text/plain; charset=utf-8");
            return;
        }
        res.set_content(data, "text/markdown; charset=utf-8");
    });

    svr.Get(R"(/api/task/([a-zA-Z0-9_]+)/files)", [&](const httplib::Request& req, httplib::Response& res) {
        json j = agent.task_files(req.matches[1].str());
        if (j.contains("error")) res.status = 404;
        res.set_content(j.dump(), "application/json; charset=utf-8");
    });

    svr.Get(R"(/api/task/([a-zA-Z0-9_]+)/file)", [&](const httplib::Request& req, httplib::Response& res) {
        if (!req.has_param("path")) {
            res.status = 400;
            res.set_content("path required", "text/plain; charset=utf-8");
            return;
        }
        bool ok = false;
        std::string err;
        std::string content = agent.task_file(req.matches[1].str(),
                                              req.get_param_value("path"), ok, err);
        if (!ok) {
            res.status = 404;
            res.set_content(err, "text/plain; charset=utf-8");
            return;
        }
        res.set_content(content, "text/plain; charset=utf-8");
    });

    svr.Post(R"(/api/task/([a-zA-Z0-9_]+)/revert)", [&](const httplib::Request& req, httplib::Response& res) {
        bool ok = agent.revert_project(req.matches[1].str());
        res.set_content(json{{"ok", ok}}.dump(), "application/json; charset=utf-8");
    });

    std::cout << "MiniEmbedBuddy listening on http://localhost:" << port << std::endl;
    if (!svr.listen("127.0.0.1", port)) {
        std::cerr << "Failed to bind port " << port << std::endl;
        return 1;
    }
    return 0;
}
