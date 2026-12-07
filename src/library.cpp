#include "library.h"
#include "llm.h"
#include <fstream>
#include <filesystem>
#include <chrono>
#include <algorithm>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace mwb {

namespace fs = std::filesystem;

static bool ends_with(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() &&
           s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

static long long now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch()).count();
}

namespace {

json failure(int status, const std::string& message) {
    return {{"error", message}, {"http_status", status}};
}

std::string fold_ascii(std::string text) {
    for (char& c : text) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return text;
}

long long revision(const json& item) {
    return item.value("revision", 1LL);
}

std::string validate(const json& patch) {
    if (!patch.is_object()) return "资料必须是一个对象";
    for (auto key : {"title", "collection", "notes", "platform", "mcu", "summary"}) {
        if (patch.contains(key) && !patch.at(key).is_string()) return std::string(key) + " 必须是文本";
    }
    if (patch.contains("title") && patch["title"].get_ref<const std::string&>().find_first_not_of(" \n\r\t") == std::string::npos)
        return "请填写标题";
    if (patch.contains("tags")) {
        if (!patch["tags"].is_array()) return "标签必须是字符串列表";
        for (const auto& tag : patch["tags"]) if (!tag.is_string()) return "标签必须是文本";
    }
    if (patch.contains("favorite") && !patch["favorite"].is_boolean()) return "收藏状态必须为布尔值";
    if (patch.contains("files")) {
        if (!patch["files"].is_array()) return "附件必须是列表";
        for (const auto& f : patch["files"])
            if (!f.is_object() || !f.contains("name") || !f["name"].is_string() ||
                !f.contains("content") || !f["content"].is_string()) return "附件字段格式不正确";
    }
    return {};
}

bool matches(const json& value, const std::string& query) {
    if (value.is_string()) return fold_ascii(value.get_ref<const std::string&>()).find(query) != std::string::npos;
    if (value.is_structured()) {
        for (const auto& v : value) if (matches(v, query)) return true;
    }
    return false;
}

} // namespace

Library::Library(std::string path) : path_(std::move(path)) { load(); }

void Library::load() {
    try {
        auto path = fs::u8path(path_);
        if (!fs::exists(path)) return;
        std::ifstream f(path, std::ios::binary);
        auto records = json::parse(f);
        if (!records.is_array()) throw std::runtime_error("invalid library");
        for (auto& item : records) {
            if (!item.is_object()) continue;
            std::string id = item.value("id", "");
            if (id.rfind("lib_", 0) == 0) {
                try { seq_.store(std::max(seq_.load(), std::stoi(id.substr(4)))); }
                catch (const std::exception&) { /* Preserve legacy IDs with nonnumeric suffixes. */ }
            }
            items_.push_back(std::move(item));
        }
    } catch (const std::exception&) {
        load_failed_ = true;
    }
}

void Library::commit(std::vector<json> next) {
    if (load_failed_) throw std::runtime_error("学习库文件无法读取，请检查 library.json 后重新启动");
    const fs::path path = fs::u8path(path_);
    fs::path temp = path;
    temp += ".tmp";
    try {
        std::ofstream f(temp, std::ios::binary | std::ios::trunc);
        f.exceptions(std::ios::failbit | std::ios::badbit);
        f << json(next).dump(2);
        f.close();
#ifdef _WIN32
        if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error("replace failed");
#else
        fs::rename(temp, path);
#endif
    } catch (const std::exception&) {
        std::error_code ec;
        fs::remove(temp, ec);
        throw std::runtime_error("无法写入学习库，请检查磁盘空间及 library.json 的写入权限");
    }
    items_.swap(next);
}

json Library::list(const std::string& query) const {
    std::lock_guard<std::mutex> lk(mtx_);
    if (load_failed_) return failure(500, "无法读取 library.json，请检查文件后重新启动");
    json arr = json::array();
    const auto needle = fold_ascii(query);
    for (const auto& it : items_) {
        if (!needle.empty() && !matches(it, needle)) continue;
        json summary = {{"platform", ""}, {"mcu", ""}, {"features", json::array()}};
        for (auto key : {"id", "title", "created_at", "platform", "mcu", "features",
                         "collection", "tags", "favorite", "updated_at", "source_task"}) {
            if (it.contains(key)) summary[key] = it.at(key);
        }
        arr.push_back(std::move(summary));
    }
    return arr;
}

json Library::get(const std::string& id) const {
    std::lock_guard<std::mutex> lk(mtx_);
    for (const auto& item : items_) {
        if (item.value("id", "") != id) continue;
        auto result = item;
        result["revision"] = revision(item);
        return result;
    }
    return failure(404, "未找到该条目");
}

json Library::remove(const std::string& id, const std::string& expected) {
    std::lock_guard<std::mutex> lk(mtx_);
    auto next = items_;
    for (auto it = next.begin(); it != next.end(); ++it) {
        if (it->value("id", "") != id) continue;
        if (!expected.empty() && expected != std::to_string(revision(*it)))
            return failure(409, "这份资料已在其他窗口更新，请重新打开后删除");
        next.erase(it);
        commit(std::move(next));
        return {{"ok", true}};
    }
    return failure(404, "未找到该条目");
}

json Library::create(const json& entry) {
    std::lock_guard<std::mutex> lk(mtx_);
    auto err = validate(entry);
    if (!err.empty()) return failure(400, err);
    if (!entry.contains("title")) return failure(400, "请填写标题");
    if (entry.contains("error") || entry.contains("http_status")) return failure(400, "资料包含保留字段");
    json item = entry;
    item["id"] = "lib_" + std::to_string(++seq_);
    if (!item.contains("created_at") || !item["created_at"].is_number_integer()) item["created_at"] = now_ms();
    item["revision"] = 1;
    item["updated_at"] = now_ms();
    auto next = items_;
    next.push_back(item);
    commit(std::move(next));
    return item;
}

json Library::update(const std::string& id, const json& patch) {
    std::lock_guard<std::mutex> lk(mtx_);
    auto err = validate(patch);
    if (!err.empty()) return failure(400, err);
    if (!patch.contains("revision") || !patch["revision"].is_number_integer())
        return failure(400, "编辑资料时需要提供版本号");
    auto next = items_;
    for (auto& item : next) {
        if (item.value("id", "") != id) continue;
        const long long current = revision(item);
        if (patch["revision"] != current) return failure(409, "这份资料已在其他窗口更新。请先保留你的笔记，再重新打开最新版");
        for (auto key : {"title", "notes", "collection", "tags", "favorite", "platform", "mcu", "summary", "files"}) {
            if (patch.contains(key)) item[key] = patch.at(key);
        }
        item["revision"] = current + 1;
        item["updated_at"] = now_ms();
        auto result = item;
        commit(std::move(next));
        return result;
    }
    return failure(404, "未找到该条目");
}
json Library::save_from_task(const json& task) {
    json entry;
    entry["created_at"] = now_ms();
    entry["platform"] = task.value("platform", "");
    entry["mcu"] = task.value("mcu", "");
    entry["input"] = task.value("input", "");
    std::string input = task.value("input", "项目");
    entry["title"] = input.size() > 40 ? utf8_prefix(input, 40) + "…" : input;
    entry["source_task"] = task.value("id", "");

    json spec = task.value("spec", json::object());
    entry["features"] = spec.value("features", json::array());
    entry["pin_config"] = spec.value("assigns", json::array());

    // wiring.md 与代码文件
    std::string wiring;
    json files = json::array();
    for (const auto& s : task.value("steps", json::array())) {
        std::string tool = s.value("tool", "");
        for (const auto& f : s.value("files", json::array())) {
            std::string name = f.value("name", "");
            if (name == "wiring.md") wiring = f.value("content", "");
            if (tool == "project_assemble" &&
                (ends_with(name, ".c") || ends_with(name, ".h") || ends_with(name, ".cpp") ||
                 ends_with(name, ".hpp") || ends_with(name, ".ino") || ends_with(name, ".s") || ends_with(name, ".S")))
                files.push_back(f);
        }
    }
    entry["wiring"] = wiring;
    entry["files"] = files;

    // 代码讲解（LLM 生成，失败降级为默认说明）
    json explanation = json{{"overview", "（未生成讲解，可稍后查看代码文件）"}};
    std::string main_code;
    for (const auto& f : files)
        if (f.value("name", "") == "Core/Src/main.c" || f.value("name", "") == "src/main.c" || f.value("name", "") == "src/main.ino")
            main_code = f.value("content", "");
    if (!main_code.empty()) {
        auto expl = LlmClient::summarize_code(main_code);
        if (expl) explanation = *expl;
    }
    entry["code_explanation"] = explanation;

    return create(entry);
}

} // namespace mwb
