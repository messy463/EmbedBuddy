#include "memory.h"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <sstream>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace mwb {
namespace fs = std::filesystem;
namespace {
constexpr size_t context_limit = 10;

long long timestamp() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

bool task_id(const std::string& id) {
    return id.size() > 5 && id.size() <= 15 && id.compare(0, 5, "task_") == 0 &&
           id.find_first_not_of("0123456789", 5) == std::string::npos;
}

json failure(int code, int& status, const char* message) {
    status = code;
    return {{"error", message}};
}

// Serializes read/check/replace even when two local services open the same workspace.
class TaskLock {
public:
    explicit TaskLock(const fs::path& dir) {
        auto path = dir / "memory.lock";
#ifdef _WIN32
        handle = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle != INVALID_HANDLE_VALUE)
            acquired = LockFileEx(handle, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &offset);
#else
        handle = open(path.c_str(), O_CREAT | O_RDWR, 0600);
        acquired = handle >= 0 && flock(handle, LOCK_EX) == 0;
#endif
    }
    ~TaskLock() {
#ifdef _WIN32
        if (acquired) UnlockFileEx(handle, 0, 1, 0, &offset);
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
#else
        if (handle >= 0) close(handle);
#endif
    }
    bool acquired = false;
private:
#ifdef _WIN32
    HANDLE handle = INVALID_HANDLE_VALUE;
    OVERLAPPED offset{};
#else
    int handle = -1;
#endif
};

bool save(const fs::path& dir, const json& record) {
    auto tmp = dir / "memory.json.tmp";
    auto path = dir / "memory.json";
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    f << record.dump(2);
    f.close();
    std::error_code ec;
    if (f) {
        fs::rename(tmp, path, ec);
        if (!ec) return true;
    }
    fs::remove(tmp, ec);
    return false;
}

json make_record(const std::string& id, const json& source, long long created, bool archived) {
    return {{"id", id}, {"source", source}, {"input", source.at("input")},
        {"platform", source.at("platform")}, {"mcu", source.at("mcu")},
        {"features", source.at("features")}, {"enabled", !archived},
        {"created_at", created}, {"updated_at", created}, {"revision", 1}, {"archived", archived}};
}

// Old versions only kept memory in RAM. Recover fields actually present in an export log.
json from_export(const fs::path& dir, const std::string& id) {
    std::error_code ec;
    if (!fs::is_regular_file(dir / "project.zip", ec)) return nullptr;
    std::ifstream f(dir / "execution_log.md", std::ios::binary);
    if (!f) return nullptr;
    std::string header(16384, '\0');
    f.read(header.data(), static_cast<std::streamsize>(header.size()));
    header.resize(static_cast<size_t>(f.gcount()));
    header.erase(std::remove(header.begin(), header.end(), '\r'), header.end());
    const std::string start = "# MiniEmbedBuddy 执行过程记录\n\n输入: ";
    const std::string board = "\n\n- 平台: ";
    auto mark = header.find(board, start.size());
    if (header.compare(0, start.size(), start) != 0 || mark == std::string::npos) return nullptr;
    auto p = mark + board.size(), open = header.find("（", p), close = header.find("）\n- 规划方式:", p);
    if (open == std::string::npos || close == std::string::npos || open > close || close - p > 180) return nullptr;
    json features = json::array();
    const std::string tag = "\n外设: ";
    auto feature = header.find(tag, close);
    if (feature != std::string::npos) {
        auto begin = feature + tag.size();
        std::istringstream names(header.substr(begin, header.find('\n', begin) - begin));
        for (std::string name; std::getline(names, name, ',');) {
            name.erase(0, name.find_first_not_of(' '));
            if (!name.empty() && name.size() < 64 && features.size() < 24) features.push_back(name);
        }
    }
    json source = {{"input", header.substr(start.size(), mark - start.size())},
        {"platform", header.substr(p, open-p)}, {"mcu", header.substr(open+3, close-open-3)},
        {"features", features}, {"summary", "从历史导出工程恢复"}, {"project_mode", fs::exists(dir / "CHANGES.md", ec)}};
    return make_record(id, source, 0, true);
}

bool valid_record(const json& j, const std::string& id) {
    if (!j.is_object() || j.value("id", "") != id || !j.contains("source") || !j["source"].is_object()) return false;
    for (const json* part : {&j, &j["source"]}) {
        for (auto key : {"input", "platform", "mcu"})
            if (!part->contains(key) || !part->at(key).is_string()) return false;
        if (!part->contains("features") || !part->at("features").is_array()) return false;
        for (const auto& feature : part->at("features")) if (!feature.is_string()) return false;
    }
    return j.at("revision").is_number_integer() && j.at("enabled").is_boolean() &&
           j.at("created_at").is_number_integer() && j.at("updated_at").is_number_integer();
}
std::vector<std::string> newest_first(const fs::path& root) {
    std::vector<std::string> ids;
    std::error_code ec;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        auto name = it->path().filename().u8string();
        if (task_id(name) && it->is_directory(ec)) ids.push_back(name);
    }
    std::sort(ids.begin(), ids.end(), [](const auto& a, const auto& b) {
        return a.size() != b.size() ? a.size() > b.size() : a > b;
    });
    return ids;
}
} // namespace

json SessionMemory::detail(const std::string& id, int& status) const {
    if (!task_id(id)) return failure(404, status, "找不到这条记忆");
    auto dir = root_ / id, path = dir / "memory.json";
    status = 200;
    try {
        if (fs::exists(path)) {
            std::ifstream f(path, std::ios::binary);
            auto record = json::parse(f);
            if (valid_record(record, id)) return record;
            return failure(500, status, "记忆文件格式异常，原文件已保留");
        }
        auto record = from_export(dir, id);
        if (record.is_object()) {
            (void)record.dump(); // Reject invalid UTF-8 in damaged legacy logs.
            return record;
        }
    } catch (const std::exception&) {
        return failure(500, status, "读取记忆文件失败，请检查本地任务目录");
    }
    return failure(404, status, "找不到这条记忆");
}

json SessionMemory::list() const {
    std::error_code ec;
    size_t legacy = 0;
    json rows = json::array();
    for (const auto& id : newest_first(root_)) {
        const bool saved = fs::exists(root_ / id / "memory.json", ec);
        if (!saved && legacy >= context_limit) continue;
        int status;
        auto item = detail(id, status);
        if (status != 200) continue;
        if (!saved) ++legacy;
        item.erase("source");
        rows.push_back(std::move(item));
    }
    std::reverse(rows.begin(), rows.end()); // GET /api/memory historically returned oldest first.
    return rows;
}

json SessionMemory::context() const {
    std::error_code ec;
    json history = json::array();
    for (const auto& id : newest_first(root_)) {
        if (!fs::is_regular_file(root_ / id / "memory.json", ec)) continue;
        int status;
        auto row = detail(id, status);
        if (status != 200 || !row.at("enabled").get<bool>()) continue;
        json item;
        for (auto key : {"input", "platform", "mcu", "features"}) item[key] = row.at(key);
        history.push_back(std::move(item));
        if (history.size() == context_limit) break;
    }
    std::reverse(history.begin(), history.end());
    return history;
}

bool SessionMemory::remember(const Task& task) {
    auto dir = root_ / task.id;
    if (!task_id(task.id)) return false;
    TaskLock lock(dir);
    if (!lock.acquired) return false;
    std::error_code ec;
    if (fs::exists(dir / "memory.json", ec)) return true;
    json source = {{"input", task.input}, {"mcu", task.mcu}, {"platform", task.platform},
        {"features", task.spec.value("features", json::array())}, {"summary", task.summary},
        {"project_mode", task.project_mode}, {"project_id", task.project_id}};
    return save(dir, make_record(task.id, source, timestamp(), false));
}

json SessionMemory::update(const std::string& id, const json& body, int& status) {
    if (!task_id(id) || !fs::is_directory(root_ / id)) return failure(404, status, "找不到这条记忆");
    if (!body.is_object() || !body.contains("revision") || !body.at("revision").is_number_integer() ||
        !body.contains("enabled") || !body.at("enabled").is_boolean() ||
        !body.contains("input") || !body.at("input").is_string() ||
        !body.contains("mcu") || !body.at("mcu").is_string() ||
        !body.contains("features") || !body.at("features").is_array())
        return failure(400, status, "请提供记忆内容、目标芯片、外设列表、启用状态和版本");
    const auto& input = body.at("input").get_ref<const std::string&>();
    if (input.find_first_not_of(" \r\n\t") == std::string::npos || input.size() > 8000)
        return failure(400, status, "记忆内容不能为空，最长 8000 字节");
    if (body.at("features").size() > 24) return failure(400, status, "最多可填写 24 个外设标签");
    for (const auto& f : body.at("features"))
        if (!f.is_string() || f.get_ref<const std::string&>().size() > 64 || f == "")
            return failure(400, status, "外设名称需为 1–64 字节的文本");
    TaskLock lock(root_ / id);
    if (!lock.acquired) return failure(500, status, "无法锁定本地记忆文件");
    json item = detail(id, status);
    if (status != 200) return item;
    if (item.at("revision") != body.at("revision")) return failure(409, status, "这条记忆已在其他窗口更新，请重新载入后再保存");
    const auto& mcu = body.at("mcu").get_ref<const std::string&>();
    if (item.at("mcu") != mcu || body.at("enabled") == true) {
        auto board = find_board(mcu);
        if (!board.is_object() || board.value("mcu", "") != mcu)
            return failure(400, status, "请选择工作台支持的目标芯片");
        item["platform"] = board.at("platform");
    }
    auto previous = item;
    previous.erase("history");
    if (!item.contains("history")) item["history"] = json::array();
    item["history"].push_back(previous);
    for (auto key : {"input", "mcu", "features", "enabled"}) item[key] = body.at(key);
    if (body.contains("summary")) {
        if (!body["summary"].is_string()) return failure(400, status, "总结必须是文本");
        item["summary"] = body["summary"];
    }
    item["revision"] = item.at("revision").get<long long>() + 1;
    item["updated_at"] = timestamp();
    if (!save(root_ / id, item)) return failure(500, status, "写入本地记忆文件失败，请检查写权限及可用空间");
    return item;
}
} // namespace mwb
