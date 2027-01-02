#include "agent.h"
#include "llm.h"
#include "dag.h"
#include "periph.h"
#include "coursework.h"
#include "project.h"
#include "task_eval.h"
#include "arduino_boards.h"
#include "arduino_gen.h"
#include <regex>
#include <sstream>
#include <fstream>
#include <filesystem>
#include <algorithm>
#include <cctype>
#include <thread>
#include <chrono>
#include <set>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace mwb {

namespace fs = std::filesystem;

namespace {

std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    return s;
}

int env_int(const char* name, int def) {
    if (const char* e = std::getenv(name)) {
        try {
            int v = std::stoi(e);
            if (v > 0) return v;
        } catch (...) {}
    }
    return def;
}

long long now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string first_line(const std::string& s) {
    auto p = s.find('\n');
    return p == std::string::npos ? s : s.substr(0, p);
}

} // namespace

// ============================================================
Agent::Agent() {
    // Preserve existing output across restarts.
    if (fs::exists("output")) {
        for (const auto& e : fs::directory_iterator("output")) {
            const auto name = e.path().filename().string();
            if (name.rfind("task_", 0) != 0) continue;
            try {
                size_t end = 0;
                int n = std::stoi(name.substr(5), &end);
                if (end == name.size() - 5 && n > seq_) seq_ = n;
            } catch (...) {}
        }
    }
    for (int i = 0; i < 2; ++i) workers_.emplace_back([this] {
        for (;;) {
            Task task;
            {
                std::unique_lock<std::mutex> lock(queue_mtx_);
                queue_cv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
                if (stopping_ && queue_.empty()) return;
                task = std::move(queue_.front());
                queue_.pop_front();
            }
            LlmClient::set_request_key(task.llm_key);   // 线上多用户：本任务使用提交者自己的 Key
            run(std::move(task));
            LlmClient::clear_request_key();
        }
    });
}

Agent::~Agent() {
    { std::lock_guard<std::mutex> lock(queue_mtx_); stopping_ = true; }
    queue_cv_.notify_all();
    for (auto& worker : workers_) worker.join();
}

std::string Agent::next_task_id() {
    std::lock_guard<std::mutex> lk(id_mtx_);
    std::error_code ec;
    fs::create_directories("output", ec);
    for (int i = 0; i < 100000; ++i) {
        std::string id = "task_" + std::to_string(++seq_);
        std::error_code e;
        // create_directory 是原子的：跨进程并发时也不会拿到同一个 ID
        if (fs::create_directory("output/" + id, e)) return id;
    }
    return "task_" + std::to_string(++seq_);
}

std::string Agent::next_project_id() {
    std::lock_guard<std::mutex> lk(id_mtx_);
    std::error_code ec;
    fs::create_directories("output", ec);
    for (int i = 0; i < 100000; ++i) {
        std::string id = "proj_" + std::to_string(++proj_seq_);
        std::error_code e;
        if (fs::create_directory("output/" + id, e)) return id;
    }
    return "proj_" + std::to_string(++proj_seq_);
}

void Agent::enqueue(Task task) {
    { std::lock_guard<std::mutex> lock(queue_mtx_); queue_.push_back(std::move(task)); }
    queue_cv_.notify_one();
}

std::string Agent::submit(const std::string& input, const json& conversation,
                          const std::string& llm_key) {
    Task task;
    task.id = next_task_id();
    fs::create_directories("output/" + task.id);
    task.input = input;
    task.llm_key = llm_key;
    task.spec["conversation"] = conversation;
    task.status = "pending";
    task.cancel_flag = std::make_shared<std::atomic<bool>>(false);
    task.max_steps = env_int("MINIBUDDY_MAX_STEPS", task.max_steps);
    task.max_replans = env_int("MINIBUDDY_MAX_REPLANS", task.max_replans);
    {
        std::lock_guard<std::mutex> lk(mtx_);
        tasks_[task.id] = task;
    }
    // 危险操作二次确认：涉及烧录/擦除等，先挂起等待确认
    if (is_dangerous(input)) {
        task.need_confirm = true;
        task.status = "waiting_confirm";
        task.summary = "检测到危险操作（烧录/擦除 Flash 等），请确认后再执行";
        flush(task);
        return task.id;
    }
    enqueue(task);
    return task.id;
}

// ============================================================
// 现有工程导入 / 修改任务
// ============================================================
static bool write_json_file(const std::string& path, const json& j) {
    std::error_code ec;
    fs::path p(path);
    if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f << j.dump(2);
    return f.good();
}

std::string Agent::import_project(const std::string& source, bool is_zip, json& info) {
    if (source.empty()) { info = json{{"error", "缺少工程路径"}}; return ""; }
    std::string id = next_project_id();
    std::string root = "output/" + id;
    json import_info;
    std::string err;
    if (!import_project_files(source, is_zip, root, err, import_info)) {
        std::error_code ec;
        fs::remove_all(root, ec);
        info = json{{"error", err}};
        return "";
    }
    ProjectIndex idx = scan_project(root + "/input");
    json proj = idx.to_json();
    // 工程名取导入源名称（目录名或 ZIP 文件名），而不是工作目录的 input
    std::string src_name = fs::u8path(source).filename().u8string();
    if (is_zip) {
        std::string low = to_lower(src_name);
        if (low.size() > 4 && low.substr(low.size() - 4) == ".zip")
            src_name = src_name.substr(0, src_name.size() - 4);
    }
    if (src_name.empty() || src_name == "input" || src_name == ".") src_name = id;
    proj["name"] = src_name;
    proj["project_id"] = id;
    proj["source"] = source;
    proj["input_dir"] = root + "/input";
    proj["import"] = import_info;
    write_json_file(root + "/index.json", proj);
    {
        std::lock_guard<std::mutex> lk(mtx_);
        projects_[id] = proj;
    }
    info = proj;
    return id;
}

json Agent::project_info(const std::string& project_id) {
    std::lock_guard<std::mutex> lk(mtx_);
    auto it = projects_.find(project_id);
    if (it == projects_.end()) return json{{"error", "project not found"}};
    return it->second;
}

std::string Agent::submit_project(const std::string& project_id,
                                  const std::string& instruction,
                                  const std::string& llm_key) {
    json meta;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        auto it = projects_.find(project_id);
        if (it != projects_.end()) meta = it->second;
    }
    if (meta.is_null()) {
        if (project_id.rfind("proj_", 0) != 0 || project_id.size() <= 5 ||
            project_id.find_first_not_of("0123456789", 5) != std::string::npos) return "";
        std::ifstream index("output/" + project_id + "/index.json");
        try { index >> meta; } catch (...) { return ""; }
        if (!meta.is_object()) return "";
    }
    if (instruction.empty() || instruction.size() > 4000) return "";

    Task task;
    task.id = next_task_id();
    fs::create_directories("output/" + task.id);
    task.input = instruction;
    task.llm_key = llm_key;
    task.platform = meta.value("platform", "stm32");
    task.mcu = meta.value("mcu", "STM32F103C8T6");
    task.status = "pending";
    task.project_mode = true;
    task.project_id = project_id;
    task.cancel_flag = std::make_shared<std::atomic<bool>>(false);
    task.max_steps = env_int("MINIBUDDY_MAX_STEPS", task.max_steps);
    task.max_replans = env_int("MINIBUDDY_MAX_REPLANS", task.max_replans);
    task.spec = {
        {"mode", "project"},
        {"project_id", project_id},
        {"project_name", meta.value("name", "project")},
        {"mcu", task.mcu},
        {"platform", task.platform},
        {"instruction", instruction},
        {"build_system", meta.value("build_system", "")}
    };
    build_project_dag(task);
    {
        std::lock_guard<std::mutex> lk(mtx_);
        tasks_[task.id] = task;
    }
    enqueue(task);
    return task.id;
}

void Agent::build_project_dag(Task& task) {
    task.steps.clear();
    auto add = [&](int id, const char* tool, const char* title, int dep, int layer) {
        Step s;
        s.id = id;
        s.tool = tool;
        s.title = title;
        s.layer = layer;
        if (dep >= 0) s.deps.push_back(dep);
        task.steps.push_back(std::move(s));
    };
    add(0, "require_parse", "分析现有工程", -1, 0);
    add(1, "project_scan", "扫描工程结构与符号", 0, 1);
    add(2, "project_plan", "生成跨文件修改计划", 1, 2);
    add(3, "project_apply", "应用修改到工作副本", 2, 3);
    add(4, "compile_invoker", "真实编译验证", 3, 4);
    add(5, "project_export", "导出工程与修改报告", 4, 5);
}

// ============================================================
// 工作区（任务 + 工程）与工程文件读取（Studio 前端使用）
// ============================================================
static json task_snapshot(const Task& t) {
    json j;
    j["id"] = t.id;
    j["input"] = t.input;
    j["platform"] = t.platform;
    j["mcu"] = t.mcu;
    j["spec"] = t.spec;
    j["status"] = t.status;
    j["summary"] = t.summary;
    j["need_confirm"] = t.need_confirm;
    j["confirmed"] = t.confirmed;
    j["project_mode"] = t.project_mode;
    j["project_id"] = t.project_id;
    j["reverted"] = t.spec.is_object() && t.spec.value("reverted", false);
    j["has_zip"] = fs::exists("output/" + t.id + "/project.zip");
    j["has_build"] = fs::exists("output/" + t.id + "/build/build_report.json");
    j["replans"] = t.replans;
    j["llm_calls"] = t.llm_calls;
    json steps = json::array();
    for (const auto& s : t.steps) {
        json sj;
        sj["id"] = s.id;
        sj["title"] = s.title;
        sj["tool"] = s.tool;
        sj["status"] = s.status;
        sj["layer"] = s.layer;
        sj["deps"] = s.deps;
        sj["output"] = s.output;
        sj["retries"] = s.retries;
        sj["max_retries"] = s.max_retries;
        sj["last_error"] = s.last_error;
        json fj = json::array();
        for (const auto& f : s.files) fj.push_back({{"name", f.first}, {"content", f.second}});
        sj["files"] = fj;
        sj["data"] = s.data;
        steps.push_back(sj);
    }
    j["steps"] = steps;
    json evs = json::array();
    for (const auto& e : t.events)
        evs.push_back({{"ts", e.ts}, {"type", e.type}, {"step_id", e.step_id},
                       {"message", e.message}, {"payload", e.payload}});
    j["events"] = evs;
    return j;
}

static json read_task_json(const fs::path& path) {
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (ec || size > 16 * 1024 * 1024) return json();
    std::ifstream in(path, std::ios::binary);
    try { json value; in >> value; return value; } catch (...) { return json(); }
}

static bool save_task_snapshot(const Task& task) {
    auto value = task_snapshot(task);
    value["schema_version"] = 1;
    const auto path = fs::path("output") / task.id / "task_state.json";
    const auto temp = fs::path(path.string() + ".tmp");
    {
        std::ofstream out(temp, std::ios::binary);
        if (!out || !(out << value.dump(2))) return false;
        out.close();
        if (!out) return false;
    }
#ifdef _WIN32
    const bool ok = MoveFileExW(temp.c_str(), path.c_str(),
                              MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    std::error_code ec;
    fs::rename(temp, path, ec);
    const bool ok = !ec;
#endif
    if (!ok) { std::error_code ec; fs::remove(temp, ec); }
    return ok;
}

static json disk_task_snapshot(const std::string& id) {
    const auto dir = fs::path("output") / id;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return {{"error", "task not found"}};
    json j = {{"id",id}, {"input",""}, {"platform","stm32"}, {"mcu",""},
        {"spec",{{"mode","archived"}}}, {"status","archived"},
        {"summary","历史任务（服务重启前生成，可从产物下载）"},
        {"need_confirm",false}, {"confirmed",true},
        {"project_mode",fs::exists(dir/"CHANGES.md",ec)}, {"project_id",""},
        {"reverted",false}, {"replans",0}, {"llm_calls",0},
        {"steps",json::array()}, {"events",json::array()}};
    const auto saved = read_task_json(dir / "task_state.json");
    if (saved.is_object() && saved.value("id",json()) == id &&
        saved.value("schema_version",json()) == 1 && saved.contains("status") &&
        saved["status"].is_string() && saved.contains("steps") && saved["steps"].is_array() &&
        saved.contains("events") && saved["events"].is_array() &&
        saved.contains("input") && saved["input"].is_string() &&
        saved.contains("summary") && saved["summary"].is_string() &&
        saved.contains("spec") && saved["spec"].is_object() &&
        saved.contains("project_mode") && saved["project_mode"].is_boolean() &&
        saved.contains("project_id") && saved["project_id"].is_string() &&
        saved.contains("platform") && saved["platform"].is_string() &&
        saved.contains("mcu") && saved["mcu"].is_string() &&
        (saved["status"]=="done" || saved["status"]=="failed" || saved["status"]=="cancelled")) {
        j = saved;
        j["restored"] = true;
    } else {
        // Old releases saved an immutable source record only after successful
        // delivery. Restore that evidence; a ZIP alone never implies success.
        const auto memory = read_task_json(dir / "memory.json");
        const auto source = memory.is_object() ? memory.value("source",json()) : json();
        if (source.is_object()) {
            for (const auto* key : {"input","platform","mcu","summary","project_id"})
                if (source.contains(key) && source[key].is_string()) j[key]=source[key];
            if (source.contains("project_mode") && source["project_mode"].is_boolean())
                j["project_mode"]=source["project_mode"];
            if (source.contains("summary") && source["summary"].is_string() &&
                !source["summary"].get<std::string>().empty() && fs::exists(dir/"project.zip",ec)) j["status"]="done";
        }
        const auto events = read_task_json(dir / "events.json");
        if (events.is_array()) j["events"] = events;
    }
    j["has_zip"] = fs::exists(dir/"project.zip",ec);
    j["has_build"] = fs::exists(dir/"build/build_report.json",ec);
    return j;
}

json Agent::workspace() {
    std::lock_guard<std::mutex> lk(mtx_);
    std::set<std::string> seen;
    json tasks = json::array();
    for (const auto& kv : tasks_) {
        const Task& t = kv.second;
        std::error_code ec;
        bool zip = fs::exists("output/" + t.id + "/project.zip", ec);
        bool build = fs::exists("output/" + t.id + "/build/build_report.json", ec);
        tasks.push_back(json{{"id", t.id}, {"input", t.input}, {"status", t.status},
                             {"project_mode", t.project_mode},
                             {"project_id", t.project_id},
                             {"summary", t.summary},
                             {"has_zip", zip}, {"has_build", build}});
        seen.insert(t.id);
    }
    // 服务重启后仍可查看的历史任务（磁盘扫描）
    std::error_code ec;
    if (fs::is_directory("output", ec)) {
        for (fs::directory_iterator it("output", ec), end; it != end; it.increment(ec)) {
            if (!it->is_directory()) continue;
            std::string name = it->path().filename().string();
            if (name.rfind("task_", 0) != 0 || seen.count(name)) continue;
            bool zip = fs::exists(it->path() / "project.zip", ec);
            bool build = fs::exists(it->path() / "build" / "build_report.json", ec);
            if (!zip && !build && !fs::exists(it->path()/"task_state.json",ec)) continue;
            const auto saved = disk_task_snapshot(name);
            tasks.push_back(json{{"id",name}, {"input",saved.value("input", "")},
                {"status",saved.value("status", "archived")},
                {"project_mode",saved.value("project_mode",false)},
                {"project_id",saved.value("project_id", "")}, {"summary",saved.value("summary", "")},
                {"has_zip",zip}, {"has_build",build}});
        }
    }
    // 按任务号倒序
    std::sort(tasks.begin(), tasks.end(), [](const json& a, const json& b) {
        auto num = [](const json& j) {
            std::string id = j.value("id", "");
            try { return std::stoi(id.substr(5)); } catch (...) { return 0; }
        };
        return num(a) > num(b);
    });

    json projects = json::array();
    std::set<std::string> seen_proj;
    for (const auto& kv : projects_) {
        const json& p = kv.second;
        json files = p.value("files", json::array());
        projects.push_back(json{{"project_id", kv.first},
                                {"name", p.value("name", "")},
                                {"mcu", p.value("mcu", "")},
                                {"build_system", p.value("build_system", "")},
                                {"files", (int)files.size()},
                                {"input_dir", p.value("input_dir", "")}});
        seen_proj.insert(kv.first);
    }
    // 服务重启后：从磁盘 index.json 恢复已导入工程列表
    if (fs::is_directory("output", ec)) {
        for (fs::directory_iterator it("output", ec), end; it != end; it.increment(ec)) {
            if (!it->is_directory()) continue;
            std::string id = it->path().filename().string();
            if (id.rfind("proj_", 0) != 0 || seen_proj.count(id)) continue;
            std::string idx_path = it->path().string() + "/index.json";
            if (!fs::is_regular_file(idx_path, ec)) continue;
            std::ifstream f(idx_path);
            if (!f) continue;
            json meta;
            try { f >> meta; } catch (...) { continue; }
            json files = meta.value("files", json::array());
            projects.push_back(json{{"project_id", id},
                                    {"name", meta.value("name", "")},
                                    {"mcu", meta.value("mcu", "")},
                                    {"build_system", meta.value("build_system", "")},
                                    {"files", (int)files.size()},
                                    {"input_dir", "output/" + id + "/input"}});
        }
    }
    return json{{"tasks", tasks}, {"projects", projects}};
}

json Agent::project_files(const std::string& project_id) {
    json meta = json::object();
    bool known = false;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        auto it = projects_.find(project_id);
        if (it != projects_.end()) { meta = it->second; known = true; }
    }
    std::error_code ec;
    if (!known) {
        // 服务重启后从磁盘恢复
        std::string idx_path = "output/" + project_id + "/index.json";
        if (fs::is_regular_file(idx_path, ec)) {
            std::ifstream f(idx_path);
            if (f) { try { f >> meta; } catch (...) { meta = json::object(); } }
        }
        if (!fs::is_directory("output/" + project_id + "/input", ec))
            return json{{"error", "project not found"}};
    }
    std::string base = "work";
    std::string dir = "output/" + project_id + "/work";
    if (!fs::is_directory(dir, ec)) {
        base = "input";
        dir = "output/" + project_id + "/input";
    }
    json files = json::array();
    for (const auto& rel : list_project_files(dir)) {
        std::error_code e2;
        long long size = (long long)fs::file_size(fs::u8path(dir) / fs::u8path(rel), e2);
        files.push_back(json{{"path", rel}, {"size", e2 ? 0 : size}});
    }
    return json{{"ok", true}, {"project_id", project_id}, {"base", base},
                {"name", meta.value("name", "")}, {"mcu", meta.value("mcu", "")},
                {"build_system", meta.value("build_system", "")}, {"files", files}};
}

std::string Agent::project_file(const std::string& project_id, const std::string& rel,
                                const std::string& base, bool& ok, std::string& err) {
    ok = false;
    if (!project_path_ok(rel)) { err = "非法文件路径"; return ""; }
    std::error_code ec;
    if (!fs::is_directory("output/" + project_id + "/input", ec) &&
        !fs::is_directory("output/" + project_id + "/work", ec)) {
        err = "project not found";
        return "";
    }
    std::vector<std::string> dirs;
    if (base == "input") dirs.push_back("output/" + project_id + "/input");
    else {
        dirs.push_back("output/" + project_id + "/work");
        dirs.push_back("output/" + project_id + "/input");
    }
    for (const auto& d : dirs) {
        auto full = fs::u8path(d) / fs::u8path(rel);
        std::error_code ec;
        if (!fs::is_regular_file(full, ec)) continue;
        auto sz = fs::file_size(full, ec);
        if (ec || sz > 2u * 1024 * 1024) { err = "文件过大或无法读取"; return ""; }
        std::ifstream f(full, std::ios::binary);
        std::ostringstream ss;
        ss << f.rdbuf();
        ok = true;
        return ss.str();
    }
    err = "文件不存在: " + rel;
    return "";
}

// 任务工作副本（output/<task>/work）文件列表：Studio 中「改工程」任务使用；
// 生成类任务没有 work 副本，产物落在 output/<task>/project，这里一并作为可浏览工作区。
json Agent::task_files(const std::string& task_id) {
    std::string dir = "output/" + task_id + "/work";
    std::string base = "work";
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) {
        std::string pid;
        {
            std::lock_guard<std::mutex> lk(mtx_);
            auto it = tasks_.find(task_id);
            if (it != tasks_.end()) pid = it->second.project_id;
        }
        if (!pid.empty() && fs::is_directory("output/" + pid + "/input", ec)) {
            dir = "output/" + pid + "/input";
        } else if (fs::is_directory("output/" + task_id + "/project", ec)) {
            dir = "output/" + task_id + "/project";
            base = "project";
        } else {
            return json{{"error", "no work copy"}};
        }
    }
    json files = json::array();
    for (const auto& rel : list_project_files(dir)) {
        std::error_code e2;
        long long size = (long long)fs::file_size(fs::u8path(dir) / fs::u8path(rel), e2);
        files.push_back(json{{"path", rel}, {"size", e2 ? 0 : size}});
    }
    return json{{"ok", true}, {"task_id", task_id}, {"base", base}, {"files", files}};
}

std::string Agent::task_file(const std::string& task_id, const std::string& rel,
                             bool& ok, std::string& err) {
    ok = false;
    if (!project_path_ok(rel)) { err = "非法文件路径"; return ""; }
    std::vector<std::string> dirs;
    dirs.push_back("output/" + task_id + "/work");
    dirs.push_back("output/" + task_id + "/project");
    {
        std::lock_guard<std::mutex> lk(mtx_);
        auto it = tasks_.find(task_id);
        if (it != tasks_.end() && !it->second.project_id.empty())
            dirs.push_back("output/" + it->second.project_id + "/input");
    }
    for (const auto& d : dirs) {
        auto full = fs::u8path(d) / fs::u8path(rel);
        std::error_code ec;
        if (!fs::is_regular_file(full, ec)) continue;
        auto sz = fs::file_size(full, ec);
        if (ec || sz > 2u * 1024 * 1024) { err = "文件过大或无法读取"; return ""; }
        std::ifstream f(full, std::ios::binary);
        std::ostringstream ss;
        ss << f.rdbuf();
        ok = true;
        return ss.str();
    }
    err = "文件不存在: " + rel;
    return "";
}

bool Agent::revert_project(const std::string& task_id) {
    std::lock_guard<std::mutex> lk(mtx_);
    auto it = tasks_.find(task_id);
    if (it == tasks_.end() || !it->second.project_mode) return false;
    Task& t = it->second;
    std::string input = "output/" + t.project_id + "/input";
    std::string work = "output/" + t.id + "/work";
    std::string err;
    if (!copy_project_dir(input, work, err)) return false;
    t.spec["reverted"] = true;
    t.summary += "；已撤销修改（工作副本恢复为导入快照）";
    // 撤销后不再提供修改版的 ZIP / 报告下载
    std::error_code ec;
    fs::remove("output/" + t.id + "/project.zip", ec);
    fs::remove("output/" + t.id + "/MODIFY_REPORT.md", ec);
    emit(t, "reverted", -1, "已撤销修改，工程恢复为导入快照", json());
    save_task_snapshot(t);
    return true;
}

bool Agent::confirm(const std::string& task_id) {    Task task;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        auto it = tasks_.find(task_id);
        if (it == tasks_.end() || it->second.status != "waiting_confirm") return false;
        task = it->second;
        task.confirmed = true;
        task.status = "pending";
        task.summary.clear();
        tasks_[task_id] = task;
    }
    enqueue(task);
    return true;
}

bool Agent::cancel(const std::string& task_id) {
    std::lock_guard<std::mutex> lk(mtx_);
    auto it = tasks_.find(task_id);
    if (it == tasks_.end()) return false;
    Task& t = it->second;
    if (t.status == "done" || t.status == "failed" || t.status == "cancelled") return false;
    // 跨线程取消标志：worker 线程的 execute 循环会轮询该标志
    if (t.cancel_flag) t.cancel_flag->store(true);
    // 尚未被 worker 取出执行时，直接标记取消
    if (t.status == "pending" || t.status == "waiting_confirm") {
        t.status = "cancelled";
        t.summary = "任务已取消";
        save_task_snapshot(t);
    }
    return true;
}

bool Agent::is_dangerous(const std::string& input) const {
    std::string low = to_lower(input);
    static const std::vector<std::string> kws = {
        "烧录", "烧写", "擦除", "擦写", "熔丝", "写flash", "写 flash",
        "flash编程", "flash 编程", "下载到板子", "刷机"
    };
    for (const auto& k : kws)
        if (low.find(k) != std::string::npos) return true;
    return false;
}

json Agent::memory() {
    return memory_.list();
}

json Agent::status(const std::string& task_id) {
    std::lock_guard<std::mutex> lk(mtx_);
    auto it = tasks_.find(task_id);
    if (it == tasks_.end()) {
        auto j = disk_task_snapshot(task_id);
        if (!j.contains("error")) j["llm"] = LlmClient::config_status();
        return j;
    }
    auto j = task_snapshot(it->second);
    j["llm"] = LlmClient::config_status();
    return j;
}

json Agent::llm_config() const { return LlmClient::config_status(); }

json Agent::tools() const { return tools_.list(); }

json Agent::diagnose(const std::string& symptom) {
    Tool* t = tools_.get("debug_diagnose");
    if (!t) return json{{"error", "debug_diagnose tool not found"}};
    ToolResult r;
    try { r = t->run(json{{"symptom", symptom}}); }
    catch (const std::exception& e) {
        return json{{"error", std::string("诊断失败: ") + e.what()}};
    }
    json j;
    j["ok"] = r.ok;
    j["output"] = r.output;
    j["data"] = r.data;
    if (!r.ok) j["error"] = r.error;
    return j;
}

void Agent::flush(const Task& t) {
    std::lock_guard<std::mutex> lk(mtx_);
    tasks_[t.id] = t;
    if (t.status == "done" || t.status == "failed" || t.status == "cancelled") {
        bool saved = false;
        try { saved = save_task_snapshot(t); } catch (...) {}
        if (!saved) {
            Event warning;
            warning.ts = now_ms(); warning.type = "persistence_warning";
            warning.message = "任务状态保存失败，请检查 output 目录权限";
            tasks_[t.id].events.push_back(warning);
        }
    }
}

void Agent::emit(Task& task, const std::string& type, int step_id,
                 const std::string& msg, const json& payload) {
    Event e;
    e.ts = now_ms();
    e.type = type;
    e.step_id = step_id;
    e.message = msg;
    e.payload = payload;
    task.events.push_back(e);
}

// 工具可以在 data.events 里上报过程事件（例如构建/修复），
// 由内核统一写入事件流，保证前端可观测。
void Agent::emit_tool_events(Task& task, Step& step, const json& data) {
    if (!data.is_object() || !data.contains("events") || !data["events"].is_array()) return;
    for (const auto& e : data["events"]) {
        if (!e.is_object()) continue;
        std::string type = e.value("type", "");
        std::string msg = e.value("message", "");
        if (type.empty()) continue;
        emit(task, type, step.id, msg, json());
    }
}

void Agent::run(Task task) {
    // 在队列中等待期间已被取消
    if (is_cancelled(task)) {
        task.status = "cancelled";
        task.summary = "任务已取消";
        flush(task);
        return;
    }
    try {
        task.status = "running";
        // 现有工程修改任务：不走"从零生成"的需求解析，直接执行工程 DAG
        if (task.project_mode) {
            emit(task, "execute_start", -1, "开始处理工程修改任务", {{"steps", task.steps.size()}});
            execute(task);
            if (task.status == "waiting_confirm" || task.status == "cancelled") {
                flush(task);
                return;
            }
            summarize(task);
            flush(task);
            return;
        }
        understand(task);
        plan(task);
        emit(task, "plan", -1, "生成 DAG 任务图", {{"nodes", task.steps.size()}});
        flush(task);
        if (is_cancelled(task)) {
            task.status = "cancelled";
            task.summary = "任务已取消";
            emit(task, "task_cancelled", -1, "任务已取消", json());
            flush(task);
            return;
        }
        execute(task);
        if (task.status == "cancelled") { flush(task); return; }
        summarize(task);
        flush(task);
    } catch (const std::exception& e) {
        // 后台线程兜底：任何异常都不得让进程崩溃
        task.status = "failed";
        task.summary = std::string("执行异常: ") + e.what();
        flush(task);
    } catch (...) {
        task.status = "failed";
        task.summary = "执行异常（未知）";
        flush(task);
    }
}

// ============================================================
// 需求解析（规则引擎 + LLM 增强）
// ============================================================
void Agent::understand(Task& task) {
    const std::string& s = task.input;
    std::string low = to_lower(s);
    low = std::regex_replace(low,std::regex("tb\\s*-?\\s*6612(?:fng)?"),"tb6612");

    json history = context_.assemble_for_understand({{"input", task.input}});
    const auto conversation = task.spec.value("conversation", json::array());

    task.platform = "stm32";
    task.mcu = "STM32F103C8T6";
    bool explicit_platform =
        arduino_query_is_avr(low) ||
        low.find("esp32") != std::string::npos ||
        low.find("stm32") != std::string::npos || low.find("f103") != std::string::npos ||
        low.find("c8t6") != std::string::npos || low.find("bluepill") != std::string::npos;
    if (arduino_query_has_nano(low)) {
        task.platform = "arduino";
        task.mcu = "Arduino Nano";
    } else if (arduino_query_has_mega(low)) {
        task.platform = "arduino";
        task.mcu = "ATmega2560";
    } else if (low.find("arduino") != std::string::npos || low.find("uno") != std::string::npos ||
        low.find("atmega") != std::string::npos || low.find("avr") != std::string::npos) {
        task.platform = "arduino";
        task.mcu = "ATmega328P";
    } else if (low.find("esp32") != std::string::npos) {
        task.platform = "esp32";
        task.mcu = "ESP32";
    }
    // 多轮上下文记忆：未显式指定平台时，复用上次任务的平台/MCU
    if (!explicit_platform && !history.empty()) {
        for (auto it = history.rbegin(); it != history.rend(); ++it) {
            if (!it->is_object()) continue;
            const auto kind = it->value("kind", "");
            if (!kind.empty() && kind != "task") continue;
            if (it->contains("mcu") && (*it)["mcu"].is_string() && !(*it)["mcu"].get<std::string>().empty()) {
                task.platform = it->value("platform", task.platform);
                task.mcu = it->value("mcu", task.mcu);
                break;
            }
        }
    }

    json features = json::array();
    bool has_dht = false, has_buzzer = false, has_led = false, has_key = false;
    if (std::regex_search(low,std::regex("\\bdht[-_ ]?11\\b"))) {
        has_dht = true; features.push_back("dht11");
    }
    if (low.find("buzzer") != std::string::npos || s.find("蜂鸣") != std::string::npos) {
        has_buzzer = true; features.push_back("buzzer");
    }
    if (std::regex_search(low,std::regex("\\bled[0-9]*\\b")) || s.find("灯") != std::string::npos ||
        s.find("闪") != std::string::npos || s.find("点亮") != std::string::npos) {
        has_led = true; features.push_back("led");
    }
    if (low.find("key") != std::string::npos || low.find("button") != std::string::npos ||
        s.find("按键") != std::string::npos) {
        has_key = true; features.push_back("key");
    }
    if (low.find("motor") != std::string::npos || low.find("tb6612") != std::string::npos || s.find("电机") != std::string::npos)
        features.push_back("motor");
    if (low.find("usart") != std::string::npos || low.find("uart") != std::string::npos ||
        s.find("串口") != std::string::npos)
        features.push_back("usart");
    if (low.find("timer") != std::string::npos || s.find("定时") != std::string::npos)
        features.push_back("timer");
    if (low.find("pwm") != std::string::npos || s.find("占空") != std::string::npos ||
        s.find("呼吸灯") != std::string::npos || s.find("调光") != std::string::npos)
        features.push_back("pwm");
    if (low.find("adc") != std::string::npos || s.find("电位器") != std::string::npos ||
        s.find("光敏") != std::string::npos || low.find("potentiometer") != std::string::npos)
        features.push_back("adc");
    if (s.find("超声波") != std::string::npos || low.find("hc-sr04") != std::string::npos ||
        low.find("hcsr04") != std::string::npos || s.find("测距") != std::string::npos)
        features.push_back("ultrasonic");
    if (s.find("舵机") != std::string::npos || low.find("servo") != std::string::npos ||
        low.find("sg90") != std::string::npos)
        features.push_back("servo");
    if (low.find("oled") != std::string::npos || low.find("ssd1306") != std::string::npos)
        features.push_back("oled");
    if (s.find("继电器") != std::string::npos || low.find("relay") != std::string::npos)
        features.push_back("relay");
    // 规则识别结果（组件组合以外设关键词为准，避免大模型臆测不存在的外设）
    const json rule_features = features;

    double threshold = 35.0;
    long long period_ms = 500;
    bool explicit_threshold = false, explicit_period = false;
    std::smatch m;
    if (std::regex_search(s, m, std::regex("(?:大于|高于|超过|>)\\s*(\\d+(?:\\.\\d+)?)"))) {
        threshold = std::stod(m[1].str());
        explicit_threshold = true;
    } else if (std::regex_search(s, m, std::regex("(\\d+(?:\\.\\d+)?)\\s*(?:度|℃|°c)"))) {
        threshold = std::stod(m[1].str());
        explicit_threshold = true;
    }
    if (std::regex_search(low, m, std::regex("(\\d+)\\s*(?:ms|毫秒)"))) {
        period_ms = std::stoll(m[1].str());
        explicit_period = true;
    } else if (std::regex_search(low, m, std::regex("(\\d+)\\s*(?:s\\b|秒)"))) {
        period_ms = std::stoll(m[1].str()) * 1000;
        explicit_period = true;
    }

    task.spec = {
        {"original_request", s},
        {"platform", task.platform},
        {"mcu", task.mcu},
        {"features", features},
        {"assigns", json::array()},
        {"params", {{"threshold", threshold}, {"period_ms", period_ms}}}
    };

    const std::string requested_platform = task.platform;
    const std::string requested_mcu = task.mcu;
    // LLM 增强（可选，仅覆盖非引脚字段，注入历史上下文；对 LLM 输出做类型防御）
    for (const auto& message : conversation)
        history.push_back({{"input",message.at("text")},{"role",message.at("role")}});
    auto llm = (task.llm_calls < task.max_llm_calls) ? LlmClient::understand(s, history) : std::nullopt;
    if (llm) {
        task.llm_calls++;
        if (llm->contains("platform") && (*llm)["platform"].is_string())
            task.platform = (*llm)["platform"].get<std::string>();
        if (llm->contains("mcu") && (*llm)["mcu"].is_string())
            task.mcu = (*llm)["mcu"].get<std::string>();
        if (llm->contains("features") && (*llm)["features"].is_array()) {
            json inferred=json::array();
            std::set<std::string> seen;
            for (const auto& f : (*llm)["features"]) {
                if (!f.is_string()) continue;
                auto name=to_lower(f.get<std::string>());
                if (!name.empty() && name.size()<=64 && seen.insert(name).second) inferred.push_back(name);
                if (inferred.size()>=32) break;
            }
            task.spec["features"] = inferred;
            task.spec["model_features"] = inferred;
        }
        if (llm->contains("params") && (*llm)["params"].is_object()) {
            if ((*llm)["params"].contains("threshold") && (*llm)["params"]["threshold"].is_number())
                task.spec["params"]["threshold"] = (*llm)["params"]["threshold"];
            if ((*llm)["params"].contains("period_ms") && (*llm)["params"]["period_ms"].is_number())
                task.spec["params"]["period_ms"] = (*llm)["params"]["period_ms"];
        }
    }
    // Explicit hardware in the original request takes precedence over model labels.
    if (!rule_features.empty()) task.spec["features"] = rule_features;
    if (explicit_threshold) task.spec["params"]["threshold"] = threshold;
    if (explicit_period) task.spec["params"]["period_ms"] = period_ms;
    if (explicit_platform) {
        task.platform = requested_platform;
        task.mcu = requested_mcu;
        std::smatch explicit_chip;
        if (std::regex_search(low,explicit_chip,std::regex("stm32[a-z][0-9]{3}[a-z0-9]*")))
            task.mcu = explicit_chip.str();
    }
    json devices = json::array();
    std::set<std::string> seen_devices;
    const std::regex device_pattern("\\b[a-z][a-z_-]*[0-9][a-z0-9_-]*\\b");
    for (std::sregex_iterator it(low.begin(),low.end(),device_pattern), end; it != end; ++it) {
        std::string device = it->str();
        // Net names and reference designators are not programmable devices.
        if (std::regex_match(device,std::regex("(?:[a-d]?in|out|en|dir|step|trig|echo|rx|tx|ch|clk|cs|dc|rst|reset)[0-9]+")) ||
            std::regex_match(device,std::regex("(?:r|c|l|q|u|j|p|k|s|t|d|y|x|led|bz)[0-9]+"))) continue;
        if (std::regex_match(device,std::regex("(?:p[a-e][0-9]{1,2}(?:led|gpio)?|[ad][0-9]{1,2}|led[0-9]*)"))) continue;
        if (device.rfind("stm32",0)==0 || device.rfind("atmega",0)==0 || device=="esp32" ||
            std::regex_match(device,std::regex("f[0-9]{3}[a-z0-9]*")) ||
            std::regex_match(device,std::regex("(?:usart|uart|gpio|tim|timer|adc|dac|dma|exti|spi|can|i2c|i2s|pwm|rcc|nvic|apb|ahb|ch)[0-9_]*[a-z0-9_-]*"))) continue;
        if (device=="dht-11" || device=="dht_11") device="dht11";
        if (device.rfind("tb6612",0)==0) device="tb6612";
        if (seen_devices.insert(device).second) devices.push_back(device);
    }
    task.spec["required_devices"] = devices;
    if (rule_features.empty() && !devices.empty()) task.spec["features"] = devices;
    const auto board = find_board(task.mcu);
    if (board.is_null()) throw std::runtime_error("不支持的 MCU: " + task.mcu);
    const std::string requested_board_token = task.mcu;
    task.mcu = board.value("mcu", task.mcu);
    task.platform = board.value("platform", board.value("framework", "") == "arduino" ? "arduino" : "stm32");
    // Nano 与 Uno 共用 ATmega328P，查找键必须保留板型，否则后续 find_board 会回到 Uno。
    if (task.platform == "arduino") {
        if (board.value("id", "") == "arduino_nano") task.mcu = "Arduino Nano";
        else if (board.value("id", "") == "arduino_mega2560") task.mcu = "ATmega2560";
        else task.mcu = "ATmega328P";
        (void)requested_board_token;
    }
    task.spec["mcu"] = task.mcu;
    task.spec["platform"] = task.platform;
    // Generation delivers editable source independently of the installed compiler.
    // Imported projects retain the stricter compile-before-success contract.
    task.spec["delivery"] = "source_export";
    task.spec["code_framework"] = task.platform == "stm32" ? "spl" : "arduino";
    if (task.platform == "arduino") {
        const json aboard = find_arduino_board(task.mcu);
        if (!aboard.is_null()) {
            task.spec["board_id"] = aboard.value("id", "arduino_uno");
            task.spec["board_name"] = aboard.value("name", "Arduino Uno");
        }
    }
    auto feats = task.spec.value("features", json::array());
    bool custom_logic=false;
    if (llm && llm->is_object()) {
        custom_logic=llm->contains("requires_custom") && (*llm)["requires_custom"].is_boolean() &&
                     (*llm)["requires_custom"].get<bool>();
        if (llm->contains("requirements") && (*llm)["requirements"].is_array()) {
            task.spec["requirements"]=json::array();
            for (const auto& requirement : (*llm)["requirements"])
                if (requirement.is_string()) task.spec["requirements"].push_back(requirement);
        }
    }
    for (const auto* word : {"状态机","协议解析","命令解析","滑动平均","滤波","环形缓冲",
                             "队列","校准","回差","非阻塞","多任务","多周期","state machine"})
        if (low.find(word)!=std::string::npos) custom_logic=true;
    const auto feature_present=[&](const char* feature) {
        return std::find(feats.begin(),feats.end(),json(feature))!=feats.end();
    };
    if ((feature_present("dht11") || feature_present("buzzer")) &&
        (feature_present("usart") || feature_present("timer") || feature_present("pwm") || feature_present("key")))
        custom_logic=true;
    // Templates implement a small set of complete behaviours. A recognised peripheral
    // alone is not evidence that its requested application fits one of those behaviours.
    const bool legacy_alarm=feature_present("dht11") && feature_present("buzzer") &&
                            !feature_present("led") && !feature_present("key");
    if ((feature_present("dht11") || feature_present("buzzer")) && !legacy_alarm) custom_logic=true;
    if (feature_present("key") && !feature_present("led")) custom_logic=true;
    static const std::set<std::string> simple_features={"led","key","dht11","buzzer","motor","usart","timer","pwm"};
    for (const auto& f : feats)
        if (!f.is_string() || !simple_features.count(f.get<std::string>())) custom_logic=true;
    // Retain model-only peripherals as evidence for a custom implementation without
    // letting a hallucinated generic LED replace explicitly requested hardware.
    for (const auto& f : task.spec.value("model_features",json::array()))
        if (!simple_features.count(f.get<std::string>())) custom_logic=true;
    for (const auto* word : {"命令","协议","接收控制","收到","接收到","长按","双击","单击",
                             "三短一长","交替","流水灯","跑马灯","多路","多个","两个","两路",
                             "分别","轮流","累计","计数","计时","倒计时","校验","存储","保存数据",
                             "显示屏","温湿度","温度采集","湿度采集","测距","测量电压","报警","松开"})
        if (low.find(word)!=std::string::npos && !(legacy_alarm &&
            (std::string(word)=="温湿度" || std::string(word)=="温度采集" || std::string(word)=="湿度采集" || std::string(word)=="报警"))) custom_logic=true;
    if (feature_present("usart") && (feature_present("led") || feature_present("pwm")) &&
        (low.find("接收")!=std::string::npos || low.find("receive")!=std::string::npos)) custom_logic=true;
    if (feature_present("usart") && feature_present("led") && !feature_present("key")) custom_logic=true;
    if (feature_present("usart") && !feature_present("led") && !feature_present("key") &&
        (low.find("发送")!=std::string::npos || low.find("输出")!=std::string::npos || low.find("打印")!=std::string::npos) &&
        low.find("回显")==std::string::npos && low.find("echo")==std::string::npos) custom_logic=true;
    if (feature_present("pwm") && (feature_present("key") ||
        ((low.find('%')!=std::string::npos || low.find("固定")!=std::string::npos) &&
         low.find("呼吸")==std::string::npos && low.find("渐变")==std::string::npos && low.find("sweep")==std::string::npos))) custom_logic=true;
    if (feature_present("led") && !feature_present("key") &&
        (low.find("常亮")!=std::string::npos || low.find("熄灭")!=std::string::npos ||
         (low.find("点亮")!=std::string::npos && low.find("闪")==std::string::npos))) custom_logic=true;
    // A fixed component has one period and one channel. Multiple requested periods or
    // resource instances need independent state and must not collapse into one timer.
    std::set<std::string> periods;
    const std::regex period_pattern("[0-9]+(?:\\.[0-9]+)?\\s*(?:ms|毫秒|s\\b|秒)");
    for (std::sregex_iterator it(low.begin(),low.end(),period_pattern), end; it!=end; ++it) periods.insert(it->str());
    if (periods.size()>1) {
        custom_logic=true;
        task.spec["timing_requirements"]=json::array();
        for (const auto& period : periods) task.spec["timing_requirements"].push_back(period);
    }
    for (const auto& family : {std::string("usart"),std::string("uart"),std::string("tim")}) {
        const std::regex instance_pattern("\\b"+family+"[0-9]+\\b");
        std::set<std::string> instances;
        for (std::sregex_iterator it(low.begin(),low.end(),instance_pattern),end;it!=end;++it) instances.insert(it->str());
        if (instances.size()>1) custom_logic=true;
    }
    if (task.platform=="esp32" && (feature_present("usart") || feature_present("timer") || feature_present("pwm"))) custom_logic=true;
    // The existing templates use fixed default connections. Custom pins/resources
    // must reach the model unchanged instead of silently being reset to defaults.
    std::set<std::string> default_pins;
    if (task.platform=="stm32") {
        if (feature_present("led")) default_pins.insert("pc13");
        if (feature_present("key")) default_pins.insert("pb5");
        if (feature_present("dht11")) default_pins.insert("pb0");
        if (feature_present("buzzer")) default_pins.insert("pb1");
        if (feature_present("pwm")) default_pins.insert("pa6");
        if (feature_present("usart")) {
            if (low.find("usart2")!=std::string::npos) {default_pins.insert("pa2");default_pins.insert("pa3");}
            else if (low.find("usart3")!=std::string::npos) {default_pins.insert("pb10");default_pins.insert("pb11");}
            else {default_pins.insert("pa9");default_pins.insert("pa10");}
        }
    } else if (task.platform=="arduino") {
        if (feature_present("led")) default_pins.insert("d13");
        if (feature_present("key")) default_pins.insert("d4");
        if (feature_present("dht11")) default_pins.insert("d2");
        if (feature_present("buzzer")) default_pins.insert("d3");
        if (feature_present("pwm") || feature_present("servo")) default_pins.insert("d9");
        if (feature_present("adc")) default_pins.insert("a0");
        if (feature_present("ultrasonic")) { default_pins.insert("d7"); default_pins.insert("d8"); }
        if (feature_present("relay")) default_pins.insert("d7");
        if (feature_present("motor")) { default_pins.insert("d5"); default_pins.insert("d6"); }
        if (feature_present("oled")) {
            const json aboard = find_arduino_board(task.mcu);
            default_pins.insert(to_lower(arduino_i2c_sda(aboard.is_null() ? arduino_uno_board() : aboard)));
            default_pins.insert(to_lower(arduino_i2c_scl(aboard.is_null() ? arduino_uno_board() : aboard)));
        }
    }
    const std::regex explicit_pin_pattern(task.platform=="stm32"?"\\bp[a-e][0-9]{1,2}\\b":"\\b[ad][0-9]{1,2}\\b");
    for (std::sregex_iterator it(low.begin(),low.end(),explicit_pin_pattern),end;it!=end;++it)
        if (!default_pins.count(it->str())) custom_logic=true;
    if (task.platform=="stm32") {
        const std::regex timer_pattern("\\btim[0-9]+\\b");
        for (std::sregex_iterator it(low.begin(),low.end(),timer_pattern),end;it!=end;++it)
            if (!(feature_present("timer") && it->str()=="tim2") &&
                !(feature_present("pwm") && it->str()=="tim3")) custom_logic=true;
    }
    bool specialized = false, advanced_logic = false;
    for (const auto& d : devices) if (d != "dht11") specialized = true;
    for (const auto* word : {"pid","encoder","rtos","freertos","oled","lcd","spi","i2c","can总线",
                              "编码器","闭环","循迹","小车","dma","adc","步进","舵机"})
        if (low.find(word) != std::string::npos) { specialized = true; advanced_logic = true; }
    const bool tb6612 = seen_devices.count("tb6612") != 0;
    bool basic_motor = tb6612 && devices.size()==1 && !advanced_logic && !custom_logic &&
        task.platform=="stm32" && task.mcu=="STM32F103C8T6";
    for (const auto& f : feats) if (f != "motor" && f != "pwm") basic_motor = false;
    for (const auto* word : {"pid","encoder","编码器","闭环","串口","按键","小车","循迹","正转","反转","调速到"})
        if (low.find(word) != std::string::npos) basic_motor = false;
    if (std::regex_search(low,std::regex("\\bp[a-e][0-9]{1,2}\\b")) || low.find('%') != std::string::npos)
        basic_motor = false;
    if (basic_motor) {
        task.spec["mode"] = "tb6612";
        task.spec["motor_driver"] = "TB6612FNG";
        std::smatch frequency;
        int hz=20000;
        if (std::regex_search(low,frequency,std::regex("([0-9]+)\\s*(khz|hz)")))
            hz = std::stoi(frequency[1].str()) * (frequency[2]=="khz" ? 1000 : 1);
        if (hz < 1 || hz > 100000) throw std::runtime_error("TB6612 PWM频率需在1到100000Hz");
        task.spec["params"] = {{"motor_pwm_hz",hz}};
        task.spec["assigns"] = json::array();
        for (const auto& p : std::vector<std::pair<std::string,std::string>>{
            {"PWMA","PA6"},{"PWMB","PA7"},{"AIN1","PB12"},{"AIN2","PB13"},
            {"BIN1","PB14"},{"BIN2","PB15"},{"STBY","PB0"}})
            task.spec["assigns"].push_back({{"name","TB6612_"+p.first},{"pin",p.second},{"device_pin",p.first},
                {"type","digital"},{"voltage","3.3V"},{"load","low"},{"desc","TB6612FNG控制信号"}});
        task.spec["assumptions"] = json::array({"默认STM32F103C8T6，8MHz HSE","TIM3 CH1/CH2 使用PA6/PA7",
            "上电保持待机，main包含双通道API调用示例"});
        return;
    }
    CourseworkHit course = match_coursework(task.input);
    const bool coursework_route = course.kind != CourseworkKind::None;
    if (coursework_route) {
        const auto board_hit = find_board(course.mcu);
        if (board_hit.is_null()) throw std::runtime_error("不支持的 MCU: " + course.mcu);
        task.platform = board_hit.value("platform", board_hit.value("framework", "") == "arduino" ? "arduino" : "stm32");
        task.mcu = board_hit.value("mcu", course.mcu);
        if (task.platform == "arduino") {
            if (board_hit.value("id", "") == "arduino_nano") task.mcu = "Arduino Nano";
            else if (board_hit.value("id", "") == "arduino_mega2560") task.mcu = "ATmega2560";
            else task.mcu = "ATmega328P";
        }
        task.spec["platform"] = task.platform;
        task.spec["mcu"] = task.mcu;
        task.spec["features"] = course.features;
        task.spec["logic"] = course.logic;
        task.spec["params"]["period_ms"] = course.period_ms;
        task.spec["params"]["baudrate"] = course.baud;
        if (!course.payload.empty()) task.spec["params"]["text"] = course.payload;
        task.spec["params"].erase("threshold");
        task.spec["required_devices"] = course.devices;
        task.spec["code_framework"] = task.platform == "stm32" ? "spl" : "arduino";
        feats = course.features;
        custom_logic = false;
        specialized = false;
    }
    bool arduino_force_custom = false;
    if (task.platform == "arduino") {
        const std::regex explicit_pin_pattern("\\b[ad][0-9]{1,2}\\b");
        std::set<std::string> allowed_pins;
        if (feature_present("led")) allowed_pins.insert("d13");
        if (feature_present("key")) allowed_pins.insert("d4");
        if (feature_present("dht11")) allowed_pins.insert("d2");
        if (feature_present("buzzer")) allowed_pins.insert("d3");
        if (feature_present("pwm") || feature_present("servo")) allowed_pins.insert("d9");
        if (feature_present("adc")) allowed_pins.insert("a0");
        if (feature_present("ultrasonic")) { allowed_pins.insert("d7"); allowed_pins.insert("d8"); }
        if (feature_present("relay")) allowed_pins.insert("d7");
        if (feature_present("motor")) { allowed_pins.insert("d5"); allowed_pins.insert("d6"); }
        if (feature_present("usart")) { allowed_pins.insert("d0"); allowed_pins.insert("d1"); }
        if (feature_present("oled")) {
            const json aboard = find_arduino_board(task.mcu);
            allowed_pins.insert(to_lower(arduino_i2c_sda(aboard.is_null() ? arduino_uno_board() : aboard)));
            allowed_pins.insert(to_lower(arduino_i2c_scl(aboard.is_null() ? arduino_uno_board() : aboard)));
        }
        for (std::sregex_iterator it(low.begin(), low.end(), explicit_pin_pattern), end; it != end; ++it)
            if (!allowed_pins.count(it->str())) arduino_force_custom = true;
        for (const auto* word : {"接收", "命令", "协议", "收到", "receive", "echo", "回显"})
            if (low.find(word) != std::string::npos) arduino_force_custom = true;
    }
    const bool arduino_template = task.platform == "arduino" && !coursework_route && !arduino_force_custom &&
        arduino_template_supported(task.spec, task.input);
    if (arduino_template) {
        custom_logic = false;
        specialized = false;
    }
    if (!coursework_route && !arduino_template && (custom_logic || specialized || feats.empty() || std::find(feats.begin(),feats.end(),json("motor"))!=feats.end())) {
        task.spec["mode"] = "custom";
        task.spec["params"].erase("threshold");
        task.spec["params"].erase("period_ms");
        if (explicit_threshold && (has_dht || low.find("温度")!=std::string::npos)) task.spec["params"]["threshold"]=threshold;
        if (explicit_period && periods.size()<=1) task.spec["params"]["period_ms"]=period_ms;
        task.spec["device"] = devices.empty()?"custom_drv":devices.front();
        task.spec["requirement"] = s;
        task.spec["need_reason"] = "现有固定模板不能完整覆盖原始需求，按模块生成真实驱动与应用；未实现的骨架不能视为完成";
        return;
    }
    if (arduino_template) {
        const json aboard = find_arduino_board(task.mcu);
        const json resolved = aboard.is_null() ? arduino_uno_board() : aboard;
        task.spec["logic"] = arduino_detect_logic(task.spec, task.input);
        task.spec["assigns"] = arduino_default_assigns(resolved, task.spec["logic"].get<std::string>(), task.spec);
        task.spec["mode"] = "arduino_template";
        return;
    }
    static const std::set<std::string> kAllowedFeatures = {
        "led", "key", "dht11", "buzzer", "motor", "usart", "timer", "pwm"};
    for (const auto& f : feats) {
        if (!f.is_string() || !kAllowedFeatures.count(f.get<std::string>()))
            throw std::runtime_error("无法识别的外设需求: " + f.dump());
    }
    auto has = [&](const char* f) { return std::find(feats.begin(), feats.end(), json(f)) != feats.end(); };
    has_led = has("led"); has_dht = has("dht11"); has_buzzer = has("buzzer"); has_key = has("key");
    const bool has_motor = has("motor");
    const bool has_legacy = has_dht || has_buzzer || has_motor;

    // ---------- 组件化组合路径（STM32F1：GPIO / EXTI / USART / TIMER / PWM 自由组合） ----------
    if (!has_legacy && task.platform == "stm32") {
        json comp_features = (!coursework_route && rule_features.is_array() && !rule_features.empty())
                                 ? rule_features : feats;
        ComponentSpec cspec;
        if (build_component_spec(task.mcu, task.platform, comp_features,
                                 task.spec["params"], s, cspec)) {
            PlatformBackend* backend = find_platform(task.mcu);
            if (!backend)
                throw std::runtime_error("MCU " + task.mcu + " 暂无组件化外设后端");
            std::vector<PeriphIssue> issues;
            bool assigned = backend->assign(cspec, issues);
            std::string errors, warnings;
            for (const auto& i : issues) {
                if (i.severity == "error") {
                    if (!errors.empty()) errors += "；";
                    errors += i.message;
                    if (!i.suggestion.empty()) errors += "（建议：" + i.suggestion + "）";
                } else {
                    if (!warnings.empty()) warnings += "；";
                    warnings += i.message;
                }
            }
            if (!assigned || !errors.empty())
                throw std::runtime_error("外设组合冲突：" + errors);
            auto vissues = validate_component_spec(cspec);
            for (const auto& i : vissues) {
                if (i.severity != "error") continue;
                throw std::runtime_error("外设配置不合法：" + i.message +
                                         (i.suggestion.empty() ? "" : "（建议：" + i.suggestion + "）"));
            }
            auto period = cspec.params.value("period_ms", 500);
            if (period < 1 || period > 86400000)
                throw std::runtime_error("闪烁/定时周期必须为 1 到 86400000 的整数毫秒");
            task.spec["mode"] = "component";
            task.spec["logic"] = cspec.logic;
            task.spec["components"] = cspec.to_json()["components"];
            task.spec["params"] = cspec.params;
            task.spec["assigns"] = assigns_from_spec(cspec);
            json arr = json::array();
            for (const auto& i : issues) arr.push_back(i.to_json());
            task.spec["component_issues"] = arr;
            if (!warnings.empty()) task.spec["component_warnings"] = warnings;
            return;
        }
    }

    // ---------- 原有模板路径（DHT11 / 蜂鸣器 / Arduino / ESP32） ----------
    if (coursework_route) {
        if (task.platform == "stm32" &&
            (course.kind == CourseworkKind::KeyHold || course.kind == CourseworkKind::KeyToggle ||
             course.kind == CourseworkKind::UsartPeriodic))
            throw std::runtime_error("规则模板未能分配 STM32 引脚");
        task.spec["assigns"] = coursework_assigns(course);
        return;
    }
    if (has_motor) throw std::runtime_error("当前固件模板尚未实现电机逻辑");
    if (has_legacy && (has("usart") || has("timer") || has("pwm")))
        throw std::runtime_error("DHT11/蜂鸣器模板暂不支持与串口/定时器/PWM 组合，"
                                 "请拆分为独立需求或改用 STM32 组件化外设");
    if (has_key && !has_led) throw std::runtime_error("按键需要配合 LED 使用（按键控制 LED）");
    if (has_buzzer && !has_dht) throw std::runtime_error("蜂鸣器模板需要 DHT11 温度输入");
    if (has_dht && !has_buzzer) throw std::runtime_error("当前 DHT11 模板需要同时配置蜂鸣器报警");
    if (has_dht && (has_led || has_key)) throw std::runtime_error("DHT11+蜂鸣器 与 LED/按键组合暂不支持");
    if (!has_led && !has_dht) throw std::runtime_error("当前模板需要 LED 或 DHT11 需求");
    auto period = task.spec["params"]["period_ms"];
    if (!period.is_number_integer() || period.get<long long>() < 1 || period.get<long long>() > 86400000)
        throw std::runtime_error("闪烁间隔必须为 1 到 86400000 的整数毫秒");
    json assigns = json::array();
    auto add_assign = [&](const std::string& name, const std::string& pin,
                          const std::string& voltage, const std::string& load,
                          const std::string& devpin, const std::string& desc,
                          int active_low = -1) {
        json row = {{"name", name}, {"pin", pin}, {"type", "digital"},
                    {"voltage", voltage}, {"load", load},
                    {"device_pin", devpin}, {"desc", desc}};
        if (active_low >= 0) row["active_low"] = active_low == 1;
        assigns.push_back(std::move(row));
    };
    if (task.platform == "arduino") {
        if (has_led) add_assign("led", "D13", "5V", "low", "+", "板载 LED（高电平点亮）", 0);
        if (has_dht) add_assign("DHT11", "D2", "5V", "low", "DATA", "DHT11 数据线（需 4.7k 上拉）");
        if (has_buzzer) add_assign("buzzer", "D3", "5V", "high", "SIG", "有源蜂鸣器（需三极管驱动）");
        if (has_key) add_assign("key", "D4", "5V", "low", "SIG", "按键（下拉，按下高电平）");
    } else if (task.platform == "esp32") {
        if (has_led) add_assign("led", "GPIO2", "3.3V", "low", "+", "板载 LED（高电平点亮）", 0);
        if (has_dht) add_assign("DHT11", "GPIO4", "3.3V", "low", "DATA", "DHT11 数据线（需 4.7k 上拉）");
        if (has_buzzer) add_assign("buzzer", "GPIO5", "3.3V", "high", "SIG", "有源蜂鸣器（需三极管驱动）");
        if (has_key) add_assign("key", "GPIO18", "3.3V", "low", "SIG", "按键（下拉，按下高电平）");
    } else {
        if (has_led) add_assign("led", "PC13", "3.3V", "low", "K", "板载 LED（低电平点亮）", 1);
        if (has_dht) add_assign("DHT11", "PB0", "3.3V", "low", "DATA", "DHT11 数据线（需 4.7k 上拉）");
        if (has_buzzer) add_assign("buzzer", "PB1", "3.3V", "high", "SIG", "有源蜂鸣器（需三极管驱动）");
        if (has_key) add_assign("key", "PB5", "3.3V", "low", "SIG", "按键（下拉，按下高电平）");
    }

    task.spec["assigns"] = assigns;
}

// ============================================================
// DAG 规划（LLM 优先，规则引擎降级）
// ============================================================
void Agent::plan(Task& task) {
    try { if (LlmClient::enabled() && task.llm_calls < task.max_llm_calls) {
        auto dag = LlmClient::plan(task.spec, tools_.list());
        task.llm_calls++;
        if (dag && dag->is_array() && !dag->empty() && build_llm_dag(task, *dag)) {
            task.spec["planner"] = "llm";
            return;
        }
    }
    } catch (const std::exception&) { /* Invalid plan: use the validated fallback. */ }
    task.spec["planner"] = "rule";
    build_fallback_dag(task);
}

bool Agent::build_llm_dag(Task& task, const json& dag) {
    std::set<std::string> known;
    for (auto& n : tools_.names()) known.insert(n);
    // 工程修改专用工具不允许出现在"从零生成"的 DAG 里
    static const std::set<std::string> kProjectOnly = {
        "project_scan", "project_plan", "project_apply", "project_export"};

    std::vector<json> valid;
    for (auto& s : dag) {
        if (!s.is_object()) continue;                       // 跳过 null/非对象元素
        if (!s.contains("tool") || !s["tool"].is_string()) continue;
        std::string tool = s["tool"].get<std::string>();
        if (tool.empty() || !known.count(tool)) continue;   // 跳过未知工具
        if (!task.project_mode && kProjectOnly.count(tool)) continue;
        valid.push_back(s);
    }
    if (valid.empty()) return false;

    bool has_report = false;
    for (auto& s : valid) if (s.value("tool", "") == "report_exporter") has_report = true;
    if (!has_report) {
        valid.push_back(json{{"id", 999}, {"tool", "report_exporter"},
                             {"title", "生成回放报告"}, {"deps", json::array()},
                             {"args", json::object()}});
    }

    task.steps.clear();
    Step s0; s0.id = 0; s0.tool = "require_parse"; s0.title = "需求解析"; s0.layer = 0;
    task.steps.push_back(s0);

    std::map<int, int> idmap;
    int new_id = 1;
    for (auto& s : valid) {
        if (!s.contains("id") || !s["id"].is_number_integer()) return false;
        int old_id = s["id"].get<int>();
        if (idmap.count(old_id)) return false;
        idmap[old_id] = new_id;
        Step st;
        st.id = new_id++;
        st.tool = s.value("tool", "");
        st.title = s.contains("title") && s["title"].is_string() ? s["title"].get<std::string>() : st.tool;
        st.args = (s.contains("args") && s["args"].is_object()) ? s["args"] : json::object();
        task.steps.push_back(st);
    }
    for (size_t i = 0; i < valid.size(); ++i) {
        json deps = (valid[i].contains("deps") && valid[i]["deps"].is_array())
                        ? valid[i]["deps"] : json::array();
        for (auto& d : deps) {
            if (!d.is_number_integer()) return false;
            int old = d.get<int>();
            if (!idmap.count(old) || idmap[old] == (int)(i + 1)) return false;
            task.steps[i + 1].deps.push_back(idmap[old]);
        }
    }
    auto tool_id=[&](const char* tool) {
        for(const auto& step:task.steps)if(step.tool==tool)return step.id;
        return -1;
    };
    const int code=tool_id("firmware_codegen"), build=tool_id("compile_invoker"),
        hardware=tool_id("hardware_doc_generator"), bom=tool_id("bom_generator"),
        assembly=tool_id("project_assemble");
    if(code<0 || hardware<0 || bom<0 || assembly<0 || tool_id("file_writer")<0 || (task.platform=="stm32" && build<0))return false;
    for(auto& step:task.steps) {
        int dep=-1;
        if(step.tool=="hardware_doc_generator")dep=build>=0?build:code;
        else if(step.tool=="bom_generator")dep=hardware;
        else if(step.tool=="file_writer")dep=assembly;
        if(dep>=0 && std::find(step.deps.begin(),step.deps.end(),dep)==step.deps.end())step.deps.push_back(dep);
        if(step.tool=="project_assemble")for(const int id:{hardware,bom,build>=0?build:code})
            if(std::find(step.deps.begin(),step.deps.end(),id)==step.deps.end())step.deps.push_back(id);
    }
    return validate_dag(task.steps);
}

void Agent::build_fallback_dag(Task& task) {
    task.steps.clear();
    int id = 0;

    Step s0; s0.id = id++; s0.tool = "require_parse"; s0.title = "确定功能、芯片与代码框架"; s0.layer = 0;
    task.steps.push_back(s0);

    Step s1; s1.id = id++; s1.tool = "board_info_query"; s1.title = "确认板卡引脚与硬件约束"; s1.layer = 1;
    s1.args = {{"mcu", task.mcu}};
    task.steps.push_back(s1);

    Step s2; s2.id = id++; s2.tool = "file_reader"; s2.title = "读取现有配置与开发参考"; s2.layer = 1;
    s2.args = {{"paths", json::array({"data/sample.ioc"})}};
    task.steps.push_back(s2);

    Step s3; s3.id = id++; s3.tool = "pin_validate"; s3.title = "分配 GPIO、时钟、中断资源"; s3.layer = 2;
    s3.deps = {s1.id};
    task.steps.push_back(s3);

    Step s4; s4.id = id++; s4.tool = "firmware_codegen"; s4.title = "编写独立驱动、头文件与 main 业务"; s4.layer = 3;
    s4.deps = {s3.id};
    task.steps.push_back(s4);

    Step s5; s5.id = id++; s5.tool = "hardware_doc_generator"; s5.title = "绘制电路图、接线图与接线表"; s5.layer = 5;
    s5.deps = {s4.id};
    task.steps.push_back(s5);

    Step s6; s6.id = id++; s6.tool = "bom_generator"; s6.title = "生成 BOM 物料清单"; s6.layer = 3;
    s6.deps = {s5.id};
    task.steps.push_back(s6);

    Step s7; s7.id = id++; s7.tool = "compile_invoker"; s7.title = "检查目标平台编译与定位错误"; s7.layer = 4;
    s7.deps = {s4.id};
    task.steps.push_back(s7);
    task.steps[s5.id].deps = {s7.id}; // diagrams use final code, including repairs

    Step s8; s8.id = id++; s8.tool = "project_assemble"; s8.title = "整理 IDE 工程、源码与使用说明"; s8.layer = 5;
    s8.deps = {s7.id, s5.id, s6.id};
    task.steps.push_back(s8);

    Step s9; s9.id = id++; s9.tool = "file_writer"; s9.title = "导出代码文件和 Markdown 文档"; s9.layer = 6;
    s9.deps = {s8.id};
    task.steps.push_back(s9);

    Step s10; s10.id = id++; s10.tool = "report_exporter"; s10.title = "生成回放报告"; s10.layer = 7;
    s10.deps = {s9.id};
    task.steps.push_back(s10);
}

// ============================================================
// 拓扑层调度 + 事件记录
// ============================================================
static std::string render_spec(const Task& task) {
    std::ostringstream os;
    os << "平台: " << task.platform << "（" << task.mcu << "）\n";
    json feats = task.spec.value("features", json::array());
    os << "外设: ";
    if (feats.empty()) os << "无";
    for (size_t i = 0; i < feats.size(); ++i) {
        if (i) os << ", ";
        if (feats[i].is_string()) os << feats[i].get<std::string>();
    }
    json params = task.spec.value("params", json::object());
    os << "\n参数: " << params.dump() << "\n";
    for (const auto& assumption : task.spec.value("assumptions",json::array()))
        os << "默认假设: " << assumption.get<std::string>() << "\n";
    os << "规划方式: " << (task.spec.value("planner", "rule") == "llm" ? "LLM 动态规划" : "规则引擎") << "\n";
    os << "引脚分配（默认，经校验后确定）:\n";
    for (auto& a : task.spec.value("assigns", json::array()))
        os << "  " << a.value("name", "?") << " -> " << a.value("pin", "-") << "\n";
    return os.str();
}

void Agent::execute(Task& task) {
    json ctx = json::object();
    int executed = 0;
    emit(task, "execute_start", -1, "开始执行任务", {{"steps", task.steps.size()}});
    flush(task);

    while (true) {
        // 1) 取消检查（跨线程标志轮询）
        if (is_cancelled(task)) {
            task.status = "cancelled";
            task.summary = "任务已取消";
            emit(task, "task_cancelled", -1, "任务已取消", json());
            return;
        }
        // 2) 全部步骤已落定（done/failed/skipped）→ 交由 summarize 判定
        bool all_settled = true, has_failed = false;
        for (auto& s : task.steps) {
            if (s.status == "failed") has_failed = true;
            if (s.status == "pending" || s.status == "running") all_settled = false;
        }
        if (all_settled) return;
        // 3) 最大执行步骤限制（防止无限循环）
        if (executed >= task.max_steps) {
            mark_remaining_skipped(task, "超过最大执行步骤数 " + std::to_string(task.max_steps));
            emit(task, "limit_reached", -1, "超过最大执行步骤数限制", {{"max_steps", task.max_steps}});
            return;
        }
        // 4) 找依赖已满足的待执行步骤
        Step* step = find_runnable_step(task);
        if (!step) {
            // 无可执行步骤：若存在失败，尝试重新规划（观察→反思→调整）
            if (has_failed && task.replans < task.max_replans && replan(task)) {
                task.replans++;
                emit(task, "replan", -1, "重新规划剩余任务（第 " + std::to_string(task.replans) + " 次）",
                     {{"replans", task.replans}});
                flush(task);
                continue;
            }
            mark_remaining_skipped(task, has_failed ? "依赖失败步骤，无法继续" : "无可执行步骤（可能存在依赖环）");
            emit(task, "execute_stall", -1, "执行停滞", {{"reason", has_failed ? "依赖失败" : "依赖环"}});
            return;
        }
        // 5) 执行单步（内含有限重试）
        ++executed;
        run_step(task, *step, ctx);
        flush(task);
        // 工程修改：计划生成成功后必须由用户确认 Diff 才能应用
        if (task.project_mode && step->tool == "project_plan" &&
            step->status == "done" && !task.confirmed) {
            task.status = "waiting_confirm";
            task.summary = "修改计划已生成（" +
                           std::to_string(step->data.value("patch_count", 0)) + " 处补丁 / " +
                           std::to_string(step->data.value("new_file_count", 0)) +
                           " 个新文件），请查看 Diff 后确认应用";
            emit(task, "await_confirm", step->id, "等待用户确认修改计划",
                 step->data.value("apply_preview", json()));
            flush(task);
            return;
        }
    }
}

Step* Agent::find_runnable_step(Task& task) {
    for (auto& s : task.steps) {
        if (s.status != "pending") continue;
        bool ready = true;
        for (int dep : s.deps) {
            auto it = std::find_if(task.steps.begin(), task.steps.end(),
                [dep](const Step& x) { return x.id == dep; });
            if (it == task.steps.end() || it->status != "done") { ready = false; break; }
        }
        if (ready) return &s;
    }
    return nullptr;
}

bool Agent::has_runnable_step(Task& task) { return find_runnable_step(task) != nullptr; }

void Agent::run_step(Task& task, Step& step, json& ctx) {
    // 内核内置步骤：需求解析
    if (step.tool == "require_parse") {
        step.status = "done";
        if (task.project_mode) {
            step.output = "工程：" + task.spec.value("project_name", "project") +
                          "\nMCU：" + task.mcu + "（" + task.platform + "）" +
                          "\n构建体系：" + task.spec.value("build_system", "unknown") +
                          "\n修改需求：" + task.input;
            step.data = task.spec;
            emit(task, "step_done", step.id, "现有工程分析完成",
                 {{"summary", "工程 " + task.spec.value("project_name", "") + " / " + task.mcu}});
            return;
        }
        step.output = render_spec(task);
        step.data = task.spec;
        emit(task, "step_done", step.id, "需求解析完成",
             {{"summary", "平台 " + task.platform + " / " + task.mcu}});
        return;
    }

    inject_args(task, step, ctx);

    Tool* t = tools_.get(step.tool);
    if (!t) {
        step.status = "failed";
        step.output = "工具不存在: " + step.tool;
        step.last_error = step.output;
        emit(task, "step_fail", step.id, step.title + " 失败", json());
        return;
    }

    // 有限重试循环
    while (true) {
        step.status = "running";
        emit(task, "step_start", step.id, step.title, json());
        emit(task, "tool_call", step.id, "调用工具 " + step.tool, json());
        flush(task);

        ToolResult r;
        LlmClient::set_cancellation(task.cancel_flag);
        try { r = t->run(step.args); }
        catch (const std::exception& e) { r.ok = false; r.error = e.what(); }
        LlmClient::set_cancellation(nullptr);

        if (step.tool == "compile_invoker" && !task.project_mode &&
            task.spec.value("delivery", "") == "source_export" && !r.ok && r.data.is_object()) {
            // The build report keeps success=false; only the source-delivery stage continues.
            r.data["source_export"] = true;
            r.data["delivery_note"] = "源码可导出；编译验证未通过，请在目标 IDE 中完成依赖配置和验证";
            r.output += "\n源码交付继续：编译失败信息保留在验证报告中，不代表已经可烧录。";
            r.ok = true;
        }

        if (r.ok) {
            if (r.data.is_object() && step.tool=="firmware_codegen" && r.data.contains("hardware_connections"))
                task.spec["hardware_connections"]=r.data["hardware_connections"];
            if (r.data.is_object() && step.tool=="hardware_doc_generator" && r.data.contains("assigns"))
                task.spec["assigns"]=r.data["assigns"];
            step.status = "done";
            step.output = r.output;
            step.files = r.files;
            step.data = r.data;
            update_ctx(step, ctx, r);
            if (task.project_mode) {
                if (step.tool == "project_scan") task.spec["project_index"] = r.data;
                else if (step.tool == "project_plan") task.spec["edit_plan"] = r.data;
                else if (step.tool == "project_apply") task.spec["apply_result"] = r.data;
                else if (step.tool == "project_export") task.spec["export"] = r.data;
            }
            emit_tool_events(task, step, r.data);
            emit(task, "step_done", step.id, step.title,
                 {{"summary", first_line(r.output)}});
            return;
        }

        // 失败：错误分类 + 有限重试（失败也要保留工具返回的数据，便于前端展示诊断）
        step.last_error = r.error;
        step.output = r.output.empty() ? r.error : r.output;
        step.data = r.data;
        if (!r.files.empty()) step.files = r.files;
        if (step.retries < step.max_retries && classify_retryable(step.tool, r.error)) {
            step.retries++;
            emit(task, "step_retry", step.id,
                 step.title + " 失败，重试 " + std::to_string(step.retries) + "/" + std::to_string(step.max_retries) + "：" + r.error,
                 {{"attempt", step.retries}, {"error", r.error}});
            flush(task);
            continue;
        }
        // 重试耗尽或不可恢复
        step.status = "failed";
        emit_tool_events(task, step, r.data);
        emit(task, "step_fail", step.id, step.title + " 失败：" + r.error,
             {{"retries", step.retries}, {"error", r.error}});
        return;
    }
}

void Agent::inject_args(Task& task, Step& step, json& ctx) {
    if (step.tool == "board_info_query") {
        step.args["mcu"] = task.mcu;
    } else if (step.tool == "pin_validate") {
        step.args["mcu"] = task.mcu;
        step.args["assigns"] = task.spec["assigns"];
        step.args["spec"] = task.spec;
    } else if (step.tool == "firmware_codegen") {
        step.args["platform"] = task.platform;
        step.args["mcu"] = task.mcu;
        json query = {{"input", task.input}, {"platform", task.platform}, {"mcu", task.mcu},
                      {"features", task.spec.value("features", json::array())}, {"purpose", "codegen"}};
        auto recalled = context_.recall(query);
        task.spec["recalled_memory"] = recalled.value("assembled", json::array());
        task.spec["recalled_preferences"] = recalled.value("preferences", json::array());
        step.args["spec"] = task.spec;
        step.args["spec"]["_task_id"] = task.id;
        try {
            std::ofstream rf("output/" + task.id + "/recall_codegen.json", std::ios::binary);
            rf << recalled.dump(2);
        } catch (...) {}
        emit(task, "memory_recall", step.id, "代码生成已召回相关长期记忆与历史任务",
             {{"tasks", recalled.value("tasks", json::array()).size()},
              {"preferences", recalled.value("preferences", json::array()).size()}});
    } else if (step.tool == "hardware_doc_generator") {
        step.args["mcu"] = task.mcu;
        step.args["assigns"] = task.spec["assigns"];
        step.args["spec"] = task.spec;
        step.args["codefiles"] = ctx.value("codefiles",json::array());
    } else if (step.tool == "bom_generator") {
        step.args["platform"] = task.platform;
        step.args["mcu"] = task.mcu;
        step.args["assigns"] = task.spec["assigns"];
        step.args["spec"] = task.spec;
    } else if (step.tool == "compile_invoker") {
        step.args["platform"] = task.platform;
        step.args["mcu"] = task.mcu;
        step.args["task_id"] = task.id;
        step.args["source_export"] = !task.project_mode && task.spec.value("delivery", "") == "source_export";
        json repair_query = {{"input", task.input}, {"platform", task.platform}, {"mcu", task.mcu},
                             {"features", task.spec.value("features", json::array())}, {"purpose", "repair"}};
        auto repair_recall = context_.recall(repair_query);
        step.args["repair_memory"] = repair_recall;
        try {
            std::ofstream rf("output/" + task.id + "/recall_repair.json", std::ios::binary);
            rf << repair_recall.dump(2);
        } catch (...) {}
        emit(task, "memory_recall", step.id, "编译修复已召回相关排错经验",
             {{"experiences", repair_recall.value("experiences", json::array()).size()}});
        if (task.project_mode) {
            // 编译修改后的工作副本，使用受控 arm-direct 构建
            std::map<std::string, std::string> files =
                read_project_text("output/" + task.id + "/work");
            json arr = json::array();
            for (const auto& kv : files)
                arr.push_back({{"name", kv.first}, {"content", kv.second}});
            step.args["codefiles"] = arr;
            step.args["strategy"] = "arm-direct";
        } else {
            step.args["codefiles"] = ctx.value("codefiles", json::array());
        }
    } else if (step.tool == "project_scan" || step.tool == "project_plan") {
        step.args["task_id"] = task.id;
        step.args["project_dir"] = "output/" + task.project_id + "/input";
        if (step.tool == "project_plan") step.args["instruction"] = task.input;
    } else if (step.tool == "project_apply") {
        step.args["task_id"] = task.id;
        step.args["project_dir"] = "output/" + task.project_id + "/input";
        step.args["work_dir"] = "output/" + task.id + "/work";
        step.args["instruction"] = task.input;
    } else if (step.tool == "project_export") {
        step.args["task_id"] = task.id;
        step.args["work_dir"] = "output/" + task.id + "/work";
        step.args["project_name"] = task.spec.value("project_name", "project");
        step.args["instruction"] = task.input;
    } else if (step.tool == "build_error_analyze") {
        step.args["task_id"] = task.id;
        step.args["codefiles"] = ctx.value("codefiles", json::array());
    } else if (step.tool == "project_assemble") {
        step.args["platform"] = task.platform;
        step.args["mcu"] = task.mcu;
        step.args["spec"] = task.spec;
        step.args["verification"] = ctx.value("compile_result", json::object());
        json codefiles = ctx.value("codefiles", json::array());
        for (auto& f : ctx.value("docfiles", json::array())) codefiles.push_back(f);
        for (auto& f : ctx.value("bomfiles", json::array())) codefiles.push_back(f);
        for (auto& f : ctx.value("scaffoldfiles", json::array())) codefiles.push_back(f);
        step.args["codefiles"] = codefiles;
    } else if (step.tool == "file_writer") {
        step.args["task_id"] = task.id;
        step.args["files"] = ctx.value("projectfiles", json::array());
    } else if (step.tool == "report_exporter") {
        step.args["task_id"] = task.id;
        step.args["input"] = task.input;
        json evs = json::array();
        for (const auto& e : task.events)
            evs.push_back({{"ts", e.ts}, {"type", e.type}, {"step_id", e.step_id},
                           {"message", e.message}, {"payload", e.payload}});
        step.args["events"] = evs;
        json report_steps = json::array();
        for (const auto& planned : task.steps) {
            report_steps.push_back({{"id", planned.id}, {"tool", planned.tool},
                                    {"title", planned.title}, {"status", planned.status},
                                    {"output", planned.output}});
        }
        step.args["steps"] = report_steps;
    }
}

void Agent::update_ctx(Step& step, json& ctx, const ToolResult& r) {
    if (step.tool == "board_info_query") ctx["board"] = r.data;
    if (step.tool == "pin_validate") ctx["pin_results"] = r.data;
    if (step.tool == "firmware_codegen") {
        json arr = json::array();
        for (auto& f : r.files) arr.push_back({{"name", f.first}, {"content", f.second}});
        ctx["codefiles"] = arr;
    }
    if (step.tool == "hardware_doc_generator") {
        json arr = json::array();
        for (auto& f : r.files) arr.push_back({{"name", f.first}, {"content", f.second}});
        ctx["docfiles"] = arr;
    }
    if (step.tool == "bom_generator") {
        json arr = json::array();
        for (auto& f : r.files) arr.push_back({{"name", f.first}, {"content", f.second}});
        ctx["bomfiles"] = arr;
    }
    if (step.tool == "compile_invoker") {
        if (!r.files.empty()) {
            json arr = json::array();
            for (auto& f : r.files) arr.push_back({{"name", f.first}, {"content", f.second}});
            ctx["codefiles"] = arr;
        }
        ctx["compile_result"] = r.data;
        // 启动文件/链接脚本/HAL 配置等脚手架，随工程一起交付
        if (r.data.is_object() && r.data.contains("scaffold") && r.data["scaffold"].is_array())
            ctx["scaffoldfiles"] = r.data["scaffold"];
    }
    if (step.tool == "project_assemble") {
        json arr = json::array();
        for (auto& f : r.files) arr.push_back({{"name", f.first}, {"content", f.second}});
        ctx["projectfiles"] = arr;
    }
    if (step.tool == "file_writer") ctx["zip"] = r.data;
}

bool Agent::classify_retryable(const std::string& tool, const std::string& err) const {
    // 构建工具内部已经完成「编译→诊断→AI 修复→重新编译」的有限重试，
    // 调度器再重试只会重复消耗时间与 Token，且结果必然相同。
    if (tool == "compile_invoker") return false;
    // The generator already retries the manifest/current file with feedback;
    // retrying the whole tool repeats completed requests and loses that context.
    if (tool == "firmware_codegen") return false;
    (void)err;
    return is_retryable_error(err);
}

bool Agent::replan(Task& task) {
    // 工程修改任务的步骤是固定的，失败即失败，不做 DAG 重规划
    if (task.project_mode) return false;
    // 构建失败是确定性的：compile_invoker 内部已完成「编译→诊断→AI 修复→重新编译」
    // 的有限重试，重新规划只会用同一份代码重复失败，因此不再触发。
    for (const auto& s : task.steps)
        if (s.status == "failed" && (s.tool == "compile_invoker" ||
            (s.tool == "firmware_codegen" && task.spec.value("mode","")=="custom"))) return false;

    // 1) 规则兜底：先跳过被失败步骤阻塞的待执行步骤，让不依赖失败的步骤继续
    bool skipped = skip_blocked_steps(task);
    if (has_runnable_step(task)) return true;

    // 2) LLM 重新规划剩余步骤（受 Token 上限约束）
    if (LlmClient::enabled() && task.llm_calls < task.max_llm_calls) {
        json state = build_replan_context(task);
        auto dag = LlmClient::plan(state, tools_.list());
        task.llm_calls++;
        if (dag && dag->is_array() && !dag->empty() && merge_replan(task, *dag)) {
            return true;
        }
    }
    return skipped;   // 返回是否做过调整
}

bool Agent::skip_blocked_steps(Task& task) {
    bool changed = false;
    for (auto& s : task.steps) {
        if (s.status != "pending") continue;
        for (int dep : s.deps) {
            auto it = std::find_if(task.steps.begin(), task.steps.end(),
                [dep](const Step& x) { return x.id == dep; });
            if (it != task.steps.end() && it->status == "failed") {
                s.status = "skipped";
                s.output = "依赖步骤「" + it->title + "」失败，已跳过";
                emit(task, "step_skipped", s.id, s.output, json());
                changed = true;
                break;
            }
        }
    }
    return changed;
}

bool Agent::merge_replan(Task& task, const json& dag) {
    std::set<std::string> done_tools;
    int max_id = 0;
    for (auto& s : task.steps) {
        max_id = std::max(max_id, s.id);
        if (s.status == "done") done_tools.insert(s.tool);
    }
    std::vector<Step> new_steps;
    std::set<std::string> seen;
    for (auto& s : dag) {
        if (!s.is_object() || !s.contains("tool") || !s["tool"].is_string()) continue;
        std::string tool = s["tool"].get<std::string>();
        if (done_tools.count(tool) || seen.count(tool)) continue;  // 已完成/重复跳过
        if (!tools_.get(tool)) continue;
        seen.insert(tool);
        Step st;
        st.id = ++max_id;
        st.tool = tool;
        st.title = s.contains("title") && s["title"].is_string() ? s["title"].get<std::string>() : tool;
        st.args = (s.contains("args") && s["args"].is_object()) ? s["args"] : json::object();
        new_steps.push_back(st);
    }
    if (new_steps.empty()) return false;
    // 旧步骤中只有「待执行」的会被替代；已失败步骤保留 failed 状态，
    // 避免把真实失败伪装成「已跳过」
    for (auto& s : task.steps)
        if (s.status == "pending") {
            s.status = "skipped";
            s.output = "已被重新规划替代";
        }
    for (auto& st : new_steps) task.steps.push_back(st);
    return true;
}

json Agent::build_replan_context(const Task& task) {
    json spec = task.spec;
    json done_tools = json::array();
    json failed = json::array();
    for (auto& s : task.steps) {
        if (s.status == "done") done_tools.push_back(s.tool);
        if (s.status == "failed") failed.push_back({{"tool", s.tool}, {"error", s.last_error}});
    }
    spec["_context"] = {{"done_tools", done_tools}, {"failed", failed}};
    return spec;
}

void Agent::mark_remaining_skipped(Task& task, const std::string& reason) {
    for (auto& s : task.steps)
        if (s.status == "pending" || s.status == "running") {
            s.status = "skipped";
            s.output = reason;
            emit(task, "step_skipped", s.id, s.title + "：" + reason, json());
        }
}

bool Agent::is_cancelled(const Task& task) const {
    return task.cancel_flag && task.cancel_flag->load();
}

// ============================================================
// 汇总落盘
// ============================================================
void Agent::summarize(Task& task) {
    if (task.status == "cancelled") return;   // 已取消，不覆盖状态

    std::string dir = "output/" + task.id;
    std::error_code ec;
    fs::create_directories(dir, ec);

    json evs = json::array();
    for (const auto& e : task.events)
        evs.push_back({{"ts", e.ts}, {"type", e.type}, {"step_id", e.step_id},
                       {"message", e.message}, {"payload", e.payload}});
    std::ofstream ef(dir + "/events.json", std::ios::binary);
    ef << evs.dump(2);
    ef.close();

    std::ofstream log(dir + "/execution_log.md", std::ios::binary);
    log << "# MiniEmbedBuddy 执行过程记录\n\n输入: " << task.input << "\n\n";
    log << "- 平台: " << task.platform << "（" << task.mcu << "）\n";
    log << "- 规划方式: " << (task.spec.value("planner", "rule") == "llm" ? "LLM 动态规划" : "规则引擎") << "\n\n";
    for (const auto& s : task.steps) {
        log << "## [" << (s.status == "done" ? "完成" : s.status) << "] "
            << s.title << "（" << s.tool << "）\n\n";
        if (!s.output.empty()) log << "```\n" << s.output << "\n```\n\n";
        for (const auto& f : s.files)
            if (f.first.find(".json") == std::string::npos)
                log << "- 文件: " << f.first << "\n";
        log << "\n";
    }
    log.close();

    bool has_failed = std::any_of(task.steps.begin(), task.steps.end(),
        [](const Step& s) { return s.status == "failed"; });
    if (has_failed) {
        task.status = "failed";
        std::ostringstream failures;
        bool first = true;
        for (const auto& s : task.steps) {
            if (s.status != "failed") continue;
            if (!first) failures << "；";
            first = false;
            failures << s.title;
            if (!s.last_error.empty()) failures << ": " << utf8_prefix(first_line(s.last_error), 120);
            else if (!s.output.empty()) failures << ": " << utf8_prefix(first_line(s.output), 120);
        }
        task.summary = "任务失败：" + failures.str();
        return;
    }

    // 严格成功判定：skipped / pending / 关键步骤缺失 / 编译未通过 /
    // 产物或交付文件不存在，都不能算 done。
    TaskVerdict verdict = evaluate_task_success(task, dir);
    if (!verdict.ok) {
        task.status = "failed";
        task.summary = "任务未完成：" + verdict.reason;
        emit(task, "task_fail", -1, task.summary, {{"reason", verdict.reason}});
        return;
    }

    task.status = "done";
    if (task.project_mode) {
        int changed = 0;
        if (task.spec.contains("apply_result") && task.spec["apply_result"].is_object() &&
            task.spec["apply_result"].contains("changed_files"))
            changed = (int)task.spec["apply_result"]["changed_files"].size();
        task.summary = "工程修改完成：修改 " + std::to_string(changed) +
                       " 个文件，交付物见 output/" + task.id + "/project.zip";
    } else {
        task.summary = task.spec.value("delivery", "") == "source_export"
            ? "源码与说明已导出：output/" + task.id + "/project.zip；请在 Keil / Arduino IDE 中完成目标板编译与烧录"
            : "已完成，共 " + std::to_string(task.steps.size()) + " 个步骤，成品见 output/" + task.id + "/project.zip";
    }

    // 把真实构建验证结论写进任务摘要（等级如实标注，绝不夸大）
    for (const auto& s : task.steps) {
        if (s.tool != "compile_invoker") continue;
        if (s.data.is_object() && s.data.contains("verification") &&
            s.data["verification"].is_object()) {
            const auto& v = s.data["verification"];
            std::string label = v.value("label", "");
            std::string level = v.value("level", "");
            if (!label.empty()) {
                task.summary += "；编译验证：" + label;
                if (level == "artifacts") task.summary += "（ELF/HEX/BIN/MAP）";
            }
        }
        if (s.data.is_object() && s.data.contains("flash") && s.data["flash"].is_object() &&
            s.data["flash"].value("used", 0LL) > 0)
            task.summary += "；Flash " + std::to_string(s.data["flash"].value("used", 0LL)) +
                            "B / RAM " + std::to_string(s.data.contains("ram")
                                ? s.data["ram"].value("used", 0LL) : 0LL) + "B";
        break;
    }

    if (!memory_.remember(task))
        emit(task, "memory_warning", -1, "源码已交付，会话记忆保存失败，请检查任务目录权限");
    else
        context_.maybe_compact();
}

} // namespace mwb
