#include "long_term_memory.h"
#include "context_manager.h"
#include "llm.h"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
#include <map>
#include <regex>
#include <set>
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

long long timestamp() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

int env_int(const char* name, int fallback, int min_value, int max_value) {
    if (const char* raw = std::getenv(name)) {
        try {
            int value = std::stoi(raw);
            if (value >= min_value && value <= max_value) return value;
        } catch (...) {}
    }
    return fallback;
}

json failure(int code, int& status, const char* message) {
    status = code;
    return {{"error", message}};
}

class LongTermLock {
public:
    explicit LongTermLock(const fs::path& dir) {
        std::error_code ec;
        fs::create_directories(dir, ec);
        auto path = dir / "long_term.lock";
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
    ~LongTermLock() {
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

bool atomic_write(const fs::path& path, const json& record) {
    auto tmp = fs::path(path.string() + ".tmp");
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f << record.dump(2);
        f.close();
        if (!f) {
            std::error_code ec;
            fs::remove(tmp, ec);
            return false;
        }
    }
#ifdef _WIN32
    const bool ok = MoveFileExW(tmp.c_str(), path.c_str(),
                                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    std::error_code ec;
    fs::rename(tmp, path, ec);
    const bool ok = !ec;
#endif
    if (!ok) {
        std::error_code ec;
        fs::remove(tmp, ec);
    }
    return ok;
}

std::string upper_copy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return s;
}

std::string lower_copy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string record_blob(const json& row) {
    std::ostringstream os;
    os << row.value("input", "") << " " << row.value("summary", "") << " "
       << row.value("mcu", "") << " " << row.value("platform", "");
    if (row.contains("features") && row["features"].is_array())
        for (const auto& f : row["features"])
            if (f.is_string()) os << " " << f.get<std::string>();
    return os.str();
}

json history_entry(const json& record) {
    json previous = record;
    previous.erase("history");
    return previous;
}

json empty_store() {
    return {
        {"revision", 0},
        {"updated_at", 0},
        {"preferences", json::array()},
        {"experiences", json::array()},
        {"merge", {
            {"interval", LongTermMemory::merge_interval()},
            {"last_merged_at", 0},
            {"mode", ""},
            {"merged_task_ids", json::array()},
            {"merged_count", 0},
            {"tasks_since_merge", 0},
            {"tasks_until_next", LongTermMemory::merge_interval()}
        }},
        {"history", json::array()}
    };
}

bool valid_item(const json& item) {
    return item.is_object() && item.contains("id") && item["id"].is_string() &&
           item.contains("title") && item["title"].is_string() &&
           item.contains("content") && item["content"].is_string() &&
           item.contains("enabled") && item["enabled"].is_boolean();
}

json normalize_items(const json& items, const char* kind) {
    json out = json::array();
    if (!items.is_array()) return out;
    int seq = 1;
    for (const auto& item : items) {
        if (!item.is_object()) continue;
        json row = item;
        if (!row.contains("id") || !row["id"].is_string() || row["id"].get<std::string>().empty())
            row["id"] = std::string(kind) + "_" + std::to_string(seq);
        if (!row.contains("title") || !row["title"].is_string()) row["title"] = "";
        if (!row.contains("content") || !row["content"].is_string()) row["content"] = "";
        if (!row.contains("enabled") || !row["enabled"].is_boolean()) row["enabled"] = true;
        row["kind"] = kind;
        if (row["title"].get<std::string>().empty() && row["content"].get<std::string>().empty()) continue;
        out.push_back(std::move(row));
        ++seq;
        if (out.size() >= 40) break;
    }
    return out;
}

void add_pref(json& prefs, const std::string& key, const std::string& title,
              const std::string& content, const json& extra) {
    for (auto& item : prefs) {
        if (item.value("key", "") == key) {
            item["content"] = content;
            item["title"] = title;
            for (auto it = extra.begin(); it != extra.end(); ++it) item[it.key()] = it.value();
            return;
        }
    }
    json row = extra;
    row["id"] = "pref_" + std::to_string(prefs.size() + 1);
    row["key"] = key;
    row["kind"] = "preference";
    row["title"] = title;
    row["content"] = content;
    row["enabled"] = true;
    prefs.push_back(std::move(row));
}

void add_exp(json& exps, const std::string& key, const std::string& title,
             const std::string& content, const json& extra) {
    for (auto& item : exps) {
        if (item.value("key", "") == key) {
            item["content"] = content;
            item["title"] = title;
            for (auto it = extra.begin(); it != extra.end(); ++it) item[it.key()] = it.value();
            return;
        }
    }
    json row = extra;
    row["id"] = "exp_" + std::to_string(exps.size() + 1);
    row["key"] = key;
    row["kind"] = "experience";
    row["title"] = title;
    row["content"] = content;
    row["enabled"] = true;
    exps.push_back(std::move(row));
}

} // namespace

int LongTermMemory::merge_interval() {
    return env_int("MINIBUDDY_LONGTERM_INTERVAL", 5, 1, 100);
}

LongTermMemory::LongTermMemory(std::filesystem::path root)
    : root_(std::move(root)), memory_(root_) {}

void LongTermMemory::set_merger_for_test(Merger merger) {
    merger_ = std::move(merger);
}

json LongTermMemory::load() const {
    auto path = root_ / "memory" / "long_term.json";
    std::ifstream f(path, std::ios::binary);
    if (!f) return empty_store();
    try {
        json record = json::parse(f);
        if (!record.is_object()) return empty_store();
        if (!record.contains("preferences") || !record["preferences"].is_array())
            record["preferences"] = json::array();
        if (!record.contains("experiences") || !record["experiences"].is_array())
            record["experiences"] = json::array();
        if (!record.contains("history") || !record["history"].is_array())
            record["history"] = json::array();
        if (!record.contains("revision") || !record["revision"].is_number_integer())
            record["revision"] = 0;
        if (!record.contains("merge") || !record["merge"].is_object())
            record["merge"] = empty_store()["merge"];
        return record;
    } catch (...) {
        return empty_store();
    }
}

bool LongTermMemory::save(const json& record) {
    std::error_code ec;
    fs::create_directories(root_ / "memory", ec);
    return atomic_write(root_ / "memory" / "long_term.json", record);
}

json LongTermMemory::load_records() const {
    json records = json::array();
    auto rows = memory_.list();
    if (!rows.is_array()) return records;
    for (const auto& row : rows) {
        if (!row.value("enabled", false)) continue;
        int status = 200;
        auto detail = memory_.detail(row.value("id", ""), status);
        records.push_back(status == 200 ? detail : row);
    }
    return records;
}

json LongTermMemory::rule_merge(const json& records, const json& current) const {
    json prefs = current.value("preferences", json::array());
    json exps = current.value("experiences", json::array());
    std::map<std::string, int> mcu_count;
    std::map<std::string, int> feature_count;
    std::map<std::string, std::set<std::string>> pin_roles;
    std::map<std::string, int> baud_count;
    std::vector<std::string> failures;

    static const std::regex pin_re(R"(\b(P[A-E][0-9]{1,2}|GPIO[0-9]{1,2}|[DA][0-9]{1,2})\b)", std::regex::icase);
    static const std::regex baud_re(R"((?:波特率|baud(?:rate)?)\s*[:=]?\s*([0-9]{3,7})|([0-9]{3,7})\s*(?:bps|波特))", std::regex::icase);

    for (const auto& row : records) {
        if (!row.is_object()) continue;
        const auto mcu = row.value("mcu", "");
        if (!mcu.empty()) mcu_count[mcu]++;
        if (row.contains("features") && row["features"].is_array()) {
            for (const auto& f : row["features"])
                if (f.is_string()) feature_count[f.get<std::string>()]++;
        }
        const auto blob = record_blob(row);
        const auto low = [&] {
            std::string s = blob;
            std::transform(s.begin(), s.end(), s.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return s;
        }();
        for (std::sregex_iterator it(blob.begin(), blob.end(), pin_re), end; it != end; ++it) {
            const auto pin = upper_copy(it->str());
            const auto begin = it->position() > 12 ? static_cast<size_t>(it->position() - 12) : 0;
            const auto window = lower_copy(blob.substr(begin, 28));
            std::string role = "常用引脚";
            const bool analog = pin.size() >= 2 && pin[0] == 'A' && std::isdigit(static_cast<unsigned char>(pin[1]));
            const bool serial_pin = pin == "PA9" || pin == "PA10" || pin == "PA2" || pin == "PA3" ||
                                    pin == "PB10" || pin == "PB11" || pin == "D0" || pin == "D1";
            if (analog && window.find("usart") == std::string::npos && window.find("uart") == std::string::npos &&
                window.find("串口") == std::string::npos && window.find("tx") == std::string::npos)
                role = "模拟";
            else if (serial_pin || window.find("usart") != std::string::npos || window.find("uart") != std::string::npos ||
                     window.find("串口") != std::string::npos || window.find("tx") != std::string::npos ||
                     window.find("rx") != std::string::npos)
                role = "串口";
            else if (window.find("led") != std::string::npos || blob.find("灯") != std::string::npos ||
                     pin == "PC13" || pin == "D13" || pin == "GPIO2")
                role = "LED";
            else if (window.find("key") != std::string::npos || window.find("按键") != std::string::npos || pin == "PB5")
                role = "按键";
            pin_roles[role].insert(pin);
        }
        for (std::sregex_iterator it(blob.begin(), blob.end(), baud_re), end; it != end; ++it) {
            auto value = it->str(1).empty() ? it->str(2) : it->str(1);
            if (!value.empty()) baud_count[value]++;
        }
        const auto summary = row.value("summary", "");
        if (summary.find("失败") != std::string::npos || low.find("error") != std::string::npos ||
            blob.find("冲突") != std::string::npos || blob.find("失败原因") != std::string::npos) {
            std::string reason = summary.empty() ? utf8_prefix(row.value("input", ""), 60) : summary;
            failures.push_back(row.value("id", "") + "\t" + reason);
        }
    }

    if (!mcu_count.empty()) {
        auto best = std::max_element(mcu_count.begin(), mcu_count.end(),
            [](const auto& a, const auto& b) { return a.second < b.second; });
        add_pref(prefs, "mcu:" + best->first, "常用芯片",
                 "常用目标芯片 " + best->first + "，累计 " + std::to_string(best->second) + " 次任务。",
                 {{"mcu", best->first}, {"count", best->second}});
    }
    if (!feature_count.empty()) {
        std::ostringstream os;
        os << "常见外设：";
        bool first = true;
        for (const auto& kv : feature_count) {
            if (!first) os << "、";
            first = false;
            os << kv.first << "×" << kv.second;
        }
        add_pref(prefs, "features", "常用外设", os.str(), json::object());
    }
    for (const auto& kv : pin_roles) {
        if (kv.second.empty()) continue;
        std::ostringstream os;
        os << kv.first << "习惯引脚：";
        bool first = true;
        json pins = json::array();
        for (const auto& pin : kv.second) {
            if (!first) os << "、";
            first = false;
            os << pin;
            pins.push_back(pin);
        }
        const std::string title = kv.first.find("引脚") != std::string::npos ? kv.first + "偏好" : kv.first + "引脚偏好";
        add_pref(prefs, "pins:" + kv.first, title, os.str(), {{"pins", pins}});
    }
    if (!baud_count.empty()) {
        auto best = std::max_element(baud_count.begin(), baud_count.end(),
            [](const auto& a, const auto& b) { return a.second < b.second; });
        add_pref(prefs, "baud:" + best->first, "串口波特率",
                 "常用波特率 " + best->first + "。", {{"baudrate", best->first}});
    }
    add_pref(prefs, "style", "代码风格",
             "生成工程时优先沿用已验证的芯片、默认引脚和模块化驱动写法，避免无故改板型。",
             json::object());

    std::map<std::string, std::pair<std::string, std::vector<std::string>>> grouped;
    for (const auto& failure_text : failures) {
        auto tab = failure_text.find('\t');
        std::string id = tab == std::string::npos ? "" : failure_text.substr(0, tab);
        std::string reason = tab == std::string::npos ? failure_text : failure_text.substr(tab + 1);
        std::string key = "fail:" + upper_copy(reason);
        grouped[key].first = reason;
        if (!id.empty()) grouped[key].second.push_back(id);
    }
    int exp_n = 0;
    for (const auto& kv : grouped) {
        std::string sources;
        for (const auto& id : kv.second.second) {
            if (!sources.empty()) sources += "、";
            sources += id;
        }
        add_exp(exps, kv.first, "排错经验",
                kv.second.first + "。来源任务：" + (sources.empty() ? "未知" : sources) +
                    "。后续遇到同类问题先核对其芯片、引脚冲突和失败原因，再改代码。",
                {{"sources", kv.second.second}});
        if (++exp_n >= 12) break;
    }
    if (failures.empty()) {
        add_exp(exps, "compile-check", "编译与验证注意",
                "源码导出成功不等于已经完成目标板编译或烧录；编译失败时应保留原始报错并核对启动文件、引脚和外设时钟。",
                json::object());
    }

    json next = current;
    next["preferences"] = normalize_items(prefs, "preference");
    next["experiences"] = normalize_items(exps, "experience");
    return next;
}

json LongTermMemory::merge_locked(bool force) {
    json current = load();
    auto records = load_records();
    json ids = json::array();
    for (const auto& row : records)
        if (row.contains("id") && row["id"].is_string()) ids.push_back(row["id"]);
    json merged_ids = current["merge"].value("merged_task_ids", json::array());
    std::set<std::string> already;
    for (const auto& id : merged_ids) if (id.is_string()) already.insert(id.get<std::string>());
    int pending = 0;
    for (const auto& id : ids)
        if (id.is_string() && !already.count(id.get<std::string>())) ++pending;
    const int interval = merge_interval();
    current["merge"]["interval"] = interval;
    current["merge"]["tasks_since_merge"] = pending;
    current["merge"]["tasks_until_next"] = std::max(0, interval - pending);
    if (!force && pending < interval) {
        save(current);
        return current;
    }
    if (records.empty() && !force) return current;

    std::string mode = "rule";
    json merged = rule_merge(records, current);
    const bool force_rule = [] {
        const char* v = std::getenv("MINIBUDDY_CONTEXT_FORCE_RULE");
        return v && *v && std::string(v) != "0";
    }();
    std::optional<json> llm_result;
    if (!force_rule) {
        if (merger_) llm_result = merger_(records, current);
        else if (LlmClient::enabled()) {
            auto text = LlmClient::summarize_text(
                "请把下列嵌入式任务记忆归并为 JSON，字段 preferences 与 experiences。"
                "每项含 title、content。必须保留真实芯片、引脚和错误码，合并重复项，不要编造。\n" +
                records.dump());
            if (text) {
                try {
                    auto parsed = json::parse(*text);
                    if (parsed.is_object()) llm_result = parsed;
                } catch (...) {}
            }
        }
    }
    if (llm_result && llm_result->is_object()) {
        json candidate = current;
        if (llm_result->contains("preferences"))
            candidate["preferences"] = normalize_items((*llm_result)["preferences"], "preference");
        if (llm_result->contains("experiences"))
            candidate["experiences"] = normalize_items((*llm_result)["experiences"], "experience");
        auto entities = ContextEntities::extract(records);
        const auto blob = candidate.dump();
        bool kept = true;
        for (const auto& mcu : entities.mcus)
            if (mcu.is_string() && blob.find(mcu.get<std::string>()) == std::string::npos) kept = false;
        if (kept) {
            merged = candidate;
            mode = "llm";
        }
    }

    json next = merged;
    next["history"] = current.value("history", json::array());
    if (current.value("revision", 0) > 0)
        next["history"].push_back(history_entry(current));
    if (next["history"].size() > 20) next["history"].erase(next["history"].begin());
    next["revision"] = current.value("revision", 0) + 1;
    next["updated_at"] = timestamp();
    next["merge"] = {
        {"interval", interval},
        {"last_merged_at", timestamp()},
        {"mode", mode},
        {"merged_task_ids", ids},
        {"merged_count", ids.size()},
        {"tasks_since_merge", 0},
        {"tasks_until_next", interval}
    };
    save(next);
    return next;
}

json LongTermMemory::snapshot() const {
    return load();
}

json LongTermMemory::status() {
    LongTermLock lock(root_ / "memory");
    json current = load();
    auto records = load_records();
    json ids = json::array();
    for (const auto& row : records)
        if (row.contains("id") && row["id"].is_string()) ids.push_back(row["id"]);
    std::set<std::string> already;
    for (const auto& id : current["merge"].value("merged_task_ids", json::array()))
        if (id.is_string()) already.insert(id.get<std::string>());
    int pending = 0;
    for (const auto& id : ids)
        if (id.is_string() && !already.count(id.get<std::string>())) ++pending;
    const int interval = merge_interval();
    current["merge"]["interval"] = interval;
    current["merge"]["tasks_since_merge"] = pending;
    current["merge"]["tasks_until_next"] = std::max(0, interval - pending);
    current["task_count"] = ids.size();
    return current;
}

json LongTermMemory::update(const json& body, int& status) {
    if (!body.is_object() || !body.contains("revision") || !body["revision"].is_number_integer())
        return failure(400, status, "请提供长期记忆版本");
    LongTermLock lock(root_ / "memory");
    if (!lock.acquired) return failure(500, status, "无法锁定长期记忆文件");
    json current = load();
    if (current.value("revision", 0) != body.at("revision").get<long long>())
        return failure(409, status, "长期记忆已在其他窗口更新，请重新载入后再保存");
    json next = current;
    if (body.contains("preferences")) next["preferences"] = normalize_items(body["preferences"], "preference");
    if (body.contains("experiences")) next["experiences"] = normalize_items(body["experiences"], "experience");
    if (body.contains("action") && body["action"].is_string()) {
        const auto action = body["action"].get<std::string>();
        const auto kind = body.value("kind", "");
        const auto id = body.value("id", "");
        json* list = kind == "experience" ? &next["experiences"] : &next["preferences"];
        for (auto it = list->begin(); it != list->end(); ++it) {
            if (it->value("id", "") != id) continue;
            if (action == "delete") { list->erase(it); break; }
            if (action == "toggle") { (*it)["enabled"] = !it->value("enabled", true); break; }
            if (action == "update") {
                if (body.contains("title") && body["title"].is_string()) (*it)["title"] = body["title"];
                if (body.contains("content") && body["content"].is_string()) (*it)["content"] = body["content"];
                if (body.contains("enabled") && body["enabled"].is_boolean()) (*it)["enabled"] = body["enabled"];
                break;
            }
        }
    }
    next["history"] = current.value("history", json::array());
    if (current.value("revision", 0) > 0) next["history"].push_back(history_entry(current));
    next["revision"] = current.value("revision", 0) + 1;
    next["updated_at"] = timestamp();
    if (!save(next)) return failure(500, status, "写入长期记忆失败，请检查写权限及可用空间");
    status = 200;
    return next;
}

json LongTermMemory::rollback(const json& body, int& status) {
    if (!body.is_object() || !body.contains("revision") || !body["revision"].is_number_integer() ||
        !body.contains("target_revision") || !body["target_revision"].is_number_integer())
        return failure(400, status, "请提供当前版本和要恢复的历史版本");
    LongTermLock lock(root_ / "memory");
    if (!lock.acquired) return failure(500, status, "无法锁定长期记忆文件");
    json current = load();
    if (current.value("revision", 0) != body.at("revision").get<long long>())
        return failure(409, status, "长期记忆已在其他窗口更新，请重新载入后再回滚");
    const auto target = body.at("target_revision").get<long long>();
    json found;
    for (const auto& item : current.value("history", json::array()))
        if (item.is_object() && item.value("revision", 0LL) == target) found = item;
    if (!found.is_object()) return failure(404, status, "找不到要恢复的历史版本");
    json next = current;
    next["history"] = current.value("history", json::array());
    next["history"].push_back(history_entry(current));
    for (auto key : {"preferences", "experiences", "merge"})
        if (found.contains(key)) next[key] = found[key];
    next["revision"] = current.value("revision", 0) + 1;
    next["updated_at"] = timestamp();
    if (!save(next)) return failure(500, status, "回滚长期记忆失败，请检查写权限及可用空间");
    status = 200;
    return next;
}

json LongTermMemory::consolidate(bool force, int& status) {
    LongTermLock lock(root_ / "memory");
    if (!lock.acquired) return failure(500, status, "无法锁定长期记忆文件");
    status = 200;
    return merge_locked(force);
}

bool LongTermMemory::maybe_auto_merge() {
    int status = 200;
    consolidate(false, status);
    return status == 200;
}

json LongTermMemory::enabled_digest(size_t byte_limit) const {
    auto current = load();
    std::ostringstream os;
    os << "【长期记忆】\n硬件与开发偏好：\n";
    int n = 0;
    for (const auto& item : current.value("preferences", json::array())) {
        if (!item.value("enabled", true)) continue;
        os << "- " << item.value("title", "") << "：" << item.value("content", "") << "\n";
        if (++n >= 8) break;
    }
    os << "排错与编译经验：\n";
    n = 0;
    for (const auto& item : current.value("experiences", json::array())) {
        if (!item.value("enabled", true)) continue;
        os << "- " << item.value("title", "") << "：" << item.value("content", "") << "\n";
        if (++n >= 8) break;
    }
    auto text = os.str();
    if (text.size() > byte_limit) text = utf8_prefix(text, byte_limit);
    bool any = false;
    for (const auto& item : current.value("preferences", json::array()))
        if (item.value("enabled", true)) any = true;
    for (const auto& item : current.value("experiences", json::array()))
        if (item.value("enabled", true)) any = true;
    if (!any) return json();
    return {{"kind", "long_term"}, {"role", "memory"}, {"input", text},
            {"platform", ""}, {"mcu", ""}, {"features", json::array()}};
}

} // namespace mwb
