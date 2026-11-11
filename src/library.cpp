#include "library.h"
#include "llm.h"
#include <fstream>
#include <filesystem>
#include <chrono>
#include <algorithm>

namespace mwb {

namespace fs = std::filesystem;

static const char* kLibFile = "library.json";

static bool ends_with(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() &&
           s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

static long long now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch()).count();
}

Library::Library() { load(); }

void Library::load() {
    std::ifstream f(kLibFile);
    if (!f) return;
    try {
        json j = json::parse(f);
        if (j.is_array()) {
            for (auto& it : j)
                if (it.is_object()) items_.push_back(it);  // 过滤 null/非对象元素
        }
        // 恢复 seq_
        for (auto& it : items_) {
            std::string id = it.value("id", "");
            if (id.rfind("lib_", 0) == 0) {
                int n = std::stoi(id.substr(4));
                if (n >= seq_.load()) seq_.store(n);
            }
        }
    } catch (...) {}
}

void Library::persist() const {
    std::ofstream f(kLibFile, std::ios::binary);
    f << json(items_).dump(2);
}

json Library::list() const {
    std::lock_guard<std::mutex> lk(mtx_);
    json arr = json::array();
    for (const auto& it : items_) {
        arr.push_back({
            {"id", it.value("id", "")},
            {"title", it.value("title", "")},
            {"created_at", it.value("created_at", 0LL)},
            {"platform", it.value("platform", "")},
            {"mcu", it.value("mcu", "")},
            {"features", it.value("features", json::array())}
        });
    }
    return arr;
}

json Library::get(const std::string& id) const {
    std::lock_guard<std::mutex> lk(mtx_);
    for (const auto& it : items_)
        if (it.value("id", "") == id) return it;
    return json{{"error", "not found"}};
}

bool Library::remove(const std::string& id) {
    std::lock_guard<std::mutex> lk(mtx_);
    auto it = std::find_if(items_.begin(), items_.end(),
                           [&](const json& x) { return x.value("id", "") == id; });
    if (it == items_.end()) return false;
    items_.erase(it);
    persist();
    return true;
}

json Library::create(const json& entry) {
    std::lock_guard<std::mutex> lk(mtx_);
    json item = entry;
    item["id"] = "lib_" + std::to_string(++seq_);
    if (!item.contains("created_at")) item["created_at"] = now_ms();
    items_.push_back(item);
    persist();
    return item;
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
                (ends_with(name, ".c") || ends_with(name, ".h") || ends_with(name, ".ino")))
                files.push_back(f);
        }
    }
    entry["wiring"] = wiring;
    entry["files"] = files;

    // 代码讲解（LLM 生成，失败降级为默认说明）
    json explanation = json{{"overview", "（未生成讲解，可稍后查看代码文件）"}};
    std::string main_code;
    for (const auto& f : files)
        if (f.value("name", "") == "src/main.c" || f.value("name", "") == "src/main.ino")
            main_code = f.value("content", "");
    if (!main_code.empty()) {
        auto expl = LlmClient::summarize_code(main_code);
        if (expl) explanation = *expl;
    }
    entry["code_explanation"] = explanation;

    return create(entry);
}

} // namespace mwb
