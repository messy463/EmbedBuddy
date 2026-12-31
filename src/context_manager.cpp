#include "context_manager.h"
#include "llm.h"
#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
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

class SummaryLock {
public:
    explicit SummaryLock(const fs::path& dir) {
        std::error_code ec;
        fs::create_directories(dir, ec);
        auto path = dir / "rolling_summary.lock";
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
    ~SummaryLock() {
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

std::string utf8_clean(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size();) {
        const unsigned char c = static_cast<unsigned char>(in[i]);
        size_t need = 1;
        if (c < 0x80) need = 1;
        else if ((c & 0xE0) == 0xC0) need = 2;
        else if ((c & 0xF0) == 0xE0) need = 3;
        else if ((c & 0xF8) == 0xF0) need = 4;
        else { ++i; continue; }
        if (i + need > in.size()) break;
        bool ok = true;
        for (size_t k = 1; k < need; ++k)
            if ((static_cast<unsigned char>(in[i + k]) & 0xC0) != 0x80) { ok = false; break; }
        if (!ok) { ++i; continue; }
        out.append(in, i, need);
        i += need;
    }
    return out;
}

void add_unique(json& arr, const std::string& value) {
    if (value.empty()) return;
    const auto key = upper_copy(value);
    for (const auto& item : arr)
        if (item.is_string() && upper_copy(item.get<std::string>()) == key) return;
    arr.push_back(value);
}

std::string join_json(const json& arr, const char* sep = "、") {
    std::string out;
    for (const auto& item : arr) {
        if (!item.is_string()) continue;
        if (!out.empty()) out += sep;
        out += item.get<std::string>();
    }
    return out.empty() ? "无" : out;
}

std::string record_text(const json& row) {
    std::ostringstream os;
    os << row.value("id", "") << " " << row.value("input", "") << " "
       << row.value("platform", "") << " " << row.value("mcu", "") << " "
       << row.value("summary", "");
    if (row.contains("features") && row["features"].is_array()) {
        for (const auto& f : row["features"])
            if (f.is_string()) os << " " << f.get<std::string>();
    }
    if (row.contains("source") && row["source"].is_object()) {
        os << " " << row["source"].value("input", "") << " "
           << row["source"].value("summary", "");
    }
    return os.str();
}

void collect_regex(const std::string& text, const std::regex& pattern, json& dest, bool upper) {
    for (std::sregex_iterator it(text.begin(), text.end(), pattern), end; it != end; ++it) {
        std::string value = it->str();
        if (upper) value = upper_copy(value);
        add_unique(dest, utf8_clean(value));
    }
}

bool over_budget(const json& enabled, const ContextBudget& budget, size_t& bytes, size_t& tokens) {
    bytes = 0;
    tokens = 0;
    for (const auto& row : enabled) {
        const auto text = record_text(row);
        bytes += text.size();
        tokens += ContextManager::estimate_tokens(text);
    }
    return static_cast<int>(enabled.size()) > budget.round_limit ||
           bytes > budget.byte_limit || tokens > budget.token_limit;
}

json history_entry(const json& record) {
    json previous = record;
    previous.erase("history");
    return previous;
}

} // namespace

json ContextEntities::to_json() const {
    return {{"mcus", mcus}, {"pins", pins}, {"peripherals", peripherals}, {"errors", errors}};
}

bool is_summary_meta_text(const std::string& text) {
    return text.find("【滚动摘要】") != std::string::npos ||
           text.find("已压缩") != std::string::npos ||
           text.find("原文仍完整保存") != std::string::npos ||
           text.find("【关键约束保留】") != std::string::npos ||
           text.find("任务要点") != std::string::npos;
}

bool is_real_error_text(const std::string& text) {
    if (text.empty() || is_summary_meta_text(text)) return false;
    std::string low = text;
    std::transform(low.begin(), low.end(), low.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return low.find("error") != std::string::npos ||
           low.find("fail") != std::string::npos ||
           text.find("失败") != std::string::npos ||
           text.find("报错") != std::string::npos ||
           text.find("错误") != std::string::npos ||
           text.find("冲突") != std::string::npos ||
           text.find("HardFault") != std::string::npos ||
           low.find("undefined reference") != std::string::npos;
}

ContextEntities ContextEntities::from_json(const json& j) {
    ContextEntities e;
    if (!j.is_object()) return e;
    if (j.contains("mcus") && j["mcus"].is_array()) e.mcus = j["mcus"];
    if (j.contains("pins") && j["pins"].is_array()) e.pins = j["pins"];
    if (j.contains("peripherals") && j["peripherals"].is_array()) e.peripherals = j["peripherals"];
    if (j.contains("errors") && j["errors"].is_array()) {
        for (const auto& item : j["errors"])
            if (item.is_string() && is_real_error_text(item.get<std::string>()))
                add_unique(e.errors, item.get<std::string>());
    }
    return e;
}

void ContextEntities::merge(const ContextEntities& other) {
    for (const auto& v : other.mcus) if (v.is_string()) add_unique(mcus, v.get<std::string>());
    for (const auto& v : other.pins) if (v.is_string()) add_unique(pins, v.get<std::string>());
    for (const auto& v : other.peripherals) if (v.is_string()) add_unique(peripherals, v.get<std::string>());
    for (const auto& v : other.errors)
        if (v.is_string() && is_real_error_text(v.get<std::string>()))
            add_unique(errors, v.get<std::string>());
}

bool ContextEntities::contains_all(const ContextEntities& required) const {
    auto has = [](const json& hay, const json& needle) {
        for (const auto& n : needle) {
            if (!n.is_string()) continue;
            bool found = false;
            for (const auto& h : hay)
                if (h.is_string() && h.get<std::string>() == n.get<std::string>()) { found = true; break; }
            if (!found) return false;
        }
        return true;
    };
    return has(mcus, required.mcus) && has(pins, required.pins) &&
           has(peripherals, required.peripherals) && has(errors, required.errors);
}

ContextEntities ContextEntities::extract(const json& records) {
    ContextEntities e;
    static const std::regex mcu_re(
        R"((STM32[A-Z][0-9]{3}[A-Z0-9]*|ATMEGA[0-9]+[A-Z]*|ESP32(?:-[A-Z0-9]+)?))",
        std::regex::icase);
    static const std::regex pin_re(
        R"(\b(P[A-E][0-9]{1,2}|GPIO[0-9]{1,2}|[DA][0-9]{1,2})\b)",
        std::regex::icase);
    static const std::regex err_re(
        R"((?:error[:：]\s*[^\n。；;]{2,80}|失败原因[:：]?\s*[^\n。；;]{2,80}|undefined reference[^\n]{0,60}|HardFault|错误码[:：]?\s*[A-Za-z0-9_\-]{2,32}|E[0-9]{2,5}))",
        std::regex::icase);
    if (!records.is_array()) return e;
    for (const auto& row : records) {
        if (!row.is_object()) continue;
        if (row.contains("mcu") && row["mcu"].is_string())
            add_unique(e.mcus, row["mcu"].get<std::string>());
        if (row.contains("features") && row["features"].is_array()) {
            for (const auto& f : row["features"])
                if (f.is_string()) add_unique(e.peripherals, f.get<std::string>());
        }
        const auto text = record_text(row);
        collect_regex(text, mcu_re, e.mcus, false);
        collect_regex(text, pin_re, e.pins, true);
        json extracted_errors = json::array();
        collect_regex(text, err_re, extracted_errors, false);
        for (const auto& item : extracted_errors)
            if (item.is_string() && is_real_error_text(item.get<std::string>()))
                add_unique(e.errors, utf8_clean(item.get<std::string>()));
        if (row.contains("summary") && row["summary"].is_string()) {
            const auto& summary = row["summary"].get_ref<const std::string&>();
            if (is_real_error_text(summary) && summary.size() <= 120)
                add_unique(e.errors, utf8_clean(utf8_prefix(summary, 80)));
        }
    }
    return e;
}

ContextBudget ContextManager::load_budget() {
    ContextBudget b;
    b.round_limit = env_int("MINIBUDDY_CONTEXT_ROUNDS", 8, 1, 100);
    b.keep_recent = env_int("MINIBUDDY_CONTEXT_KEEP", 4, 1, 50);
    if (b.keep_recent >= b.round_limit) b.keep_recent = std::max(1, b.round_limit - 1);
    b.byte_limit = static_cast<size_t>(env_int("MINIBUDDY_CONTEXT_BYTES", 12000, 200, 1000000));
    b.token_limit = static_cast<size_t>(env_int("MINIBUDDY_CONTEXT_TOKENS", 3000, 50, 250000));
    return b;
}

size_t ContextManager::estimate_tokens(const std::string& text) {
    size_t tokens = 0, ascii = 0;
    for (size_t i = 0; i < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c < 0x80) {
            ++ascii;
            ++i;
        } else {
            if (ascii) { tokens += (ascii + 3) / 4; ascii = 0; }
            if ((c & 0xE0) == 0xC0) i += 2;
            else if ((c & 0xF0) == 0xE0) i += 3;
            else if ((c & 0xF8) == 0xF0) i += 4;
            else ++i;
            if (i > text.size()) i = text.size();
            ++tokens;
        }
    }
    if (ascii) tokens += (ascii + 3) / 4;
    return tokens;
}

std::string ContextManager::rule_compress(const json& records, const ContextEntities& entities) {
    std::ostringstream os;
    os << "【滚动摘要】已压缩 " << records.size() << " 条较早会话记忆，原文仍完整保存在各任务目录。\n";
    os << "目标芯片：" << join_json(entities.mcus) << "\n";
    os << "外设列表：" << join_json(entities.peripherals) << "\n";
    os << "引脚约束：" << join_json(entities.pins) << "\n";
    os << "关键报错：" << join_json(entities.errors) << "\n";
    os << "任务要点：\n";
    for (const auto& row : records) {
        os << "- " << row.value("id", "") << "｜" << row.value("mcu", "")
           << "｜" << utf8_clean(utf8_prefix(row.value("input", ""), 80));
        if (row.contains("features") && row["features"].is_array() && !row["features"].empty())
            os << "｜外设 " << join_json(row["features"], ",");
        os << "\n";
    }
    return os.str();
}

ContextManager::ContextManager(std::filesystem::path root)
    : root_(root), memory_(root), long_term_(std::move(root)) {}

void ContextManager::set_compressor_for_test(Compressor compressor) {
    compressor_ = std::move(compressor);
}

json ContextManager::load_enabled() const {
    json enabled = json::array();
    auto rows = memory_.list();
    if (!rows.is_array()) return enabled;
    for (const auto& row : rows) {
        if (!row.is_object() || !row.value("enabled", false)) continue;
        int status = 200;
        auto detail = memory_.detail(row.value("id", ""), status);
        if (status == 200) enabled.push_back(std::move(detail));
        else enabled.push_back(row);
    }
    return enabled;
}

json ContextManager::load_summary() const {
    auto path = root_ / "rolling_summary.json";
    std::ifstream f(path, std::ios::binary);
    if (!f) return json();
    try {
        json record = json::parse(f);
        if (record.is_object() && record.contains("summary") && record["summary"].is_string() &&
            record.contains("revision") && record["revision"].is_number_integer())
            return record;
    } catch (...) {}
    return json();
}

bool ContextManager::save_summary(const json& record) {
    std::error_code ec;
    fs::create_directories(root_, ec);
    return atomic_write(root_ / "rolling_summary.json", record);
}

json ContextManager::compact_locked(const json& enabled, const ContextBudget& budget) {
    size_t bytes = 0, tokens = 0;
    json current = load_summary();
    if (!over_budget(enabled, budget, bytes, tokens)) return current;

    const int keep = std::min(budget.keep_recent, std::max(1, static_cast<int>(enabled.size()) - 1));
    json older = json::array();
    json covered = json::array();
    const int split = std::max(0, static_cast<int>(enabled.size()) - keep);
    for (int i = 0; i < split; ++i) {
        older.push_back(enabled[i]);
        covered.push_back(enabled[i].value("id", ""));
    }
    if (older.empty()) return current;
    if (current.is_object() && current.contains("covered_task_ids") && current["covered_task_ids"] == covered)
        return current;

    auto entities = ContextEntities::extract(older);
    if (current.is_object())
        entities.merge(ContextEntities::from_json(current.value("entities", json::object())));

    std::string mode = "rule";
    std::string summary = rule_compress(older, entities);
    const bool force_rule = [] {
        const char* v = std::getenv("MINIBUDDY_CONTEXT_FORCE_RULE");
        return v && *v && std::string(v) != "0";
    }();
    std::optional<std::string> llm_text;
    if (!force_rule) {
        std::ostringstream payload;
        payload << "请把下列嵌入式会话记忆压缩为简洁中文滚动摘要。"
                << "必须原样保留芯片型号、外设、引脚号和报错原因，不得编造。\n";
        payload << older.dump(2);
        if (compressor_) llm_text = compressor_(payload.str());
        else if (LlmClient::enabled()) {
            llm_text = LlmClient::summarize_text(payload.str());
        }
    }
    if (llm_text && !llm_text->empty()) {
        summary = utf8_clean(*llm_text);
        mode = "llm";
        auto present = ContextEntities::extract(json::array({json{{"input", summary}, {"summary", summary}}}));
        if (!present.contains_all(entities)) {
            summary += "\n【关键约束保留】芯片：" + join_json(entities.mcus) +
                       "；外设：" + join_json(entities.peripherals) +
                       "；引脚：" + join_json(entities.pins) +
                       "；报错：" + join_json(entities.errors);
        }
    }

    json next = {
        {"revision", current.is_object() ? current.value("revision", 0) + 1 : 1},
        {"updated_at", timestamp()},
        {"mode", mode},
        {"summary", summary},
        {"entities", entities.to_json()},
        {"covered_task_ids", covered},
        {"budget", {
            {"round_limit", budget.round_limit},
            {"keep_recent", budget.keep_recent},
            {"byte_limit", budget.byte_limit},
            {"token_limit", budget.token_limit},
            {"enabled_count", enabled.size()},
            {"bytes", bytes},
            {"tokens", tokens}
        }},
        {"history", json::array()}
    };
    if (current.is_object()) {
        next["history"] = current.value("history", json::array());
        next["history"].push_back(history_entry(current));
        if (next["history"].size() > 20) next["history"].erase(next["history"].begin());
    }
    if (!save_summary(next)) return current;
    return next;
}

json ContextManager::assemble_locked(bool compact) {
    const auto budget = load_budget();
    auto enabled = load_enabled();
    json summary = compact ? compact_locked(enabled, budget) : load_summary();
    json history = json::array();
    auto digest = long_term_.enabled_digest(std::max<size_t>(400, budget.byte_limit / 4));
    if (digest.is_object() && digest.contains("input"))
        history.push_back(std::move(digest));
    std::set<std::string> covered;
    if (summary.is_object() && summary.contains("covered_task_ids") && summary["covered_task_ids"].is_array()) {
        for (const auto& id : summary["covered_task_ids"])
            if (id.is_string()) covered.insert(id.get<std::string>());
        json item = {
            {"kind", "rolling_summary"},
            {"role", "summary"},
            {"input", summary.value("summary", "")},
            {"platform", ""},
            {"mcu", ""},
            {"features", json::array()}
        };
        auto entities = ContextEntities::from_json(summary.value("entities", json::object()));
        if (!entities.mcus.empty() && entities.mcus.back().is_string())
            item["mcu"] = entities.mcus.back();
        history.push_back(std::move(item));
    }
    json recent = json::array();
    for (const auto& row : enabled) {
        const auto id = row.value("id", "");
        if (covered.count(id)) continue;
        json item;
        item["input"] = row.value("input", "");
        item["platform"] = row.value("platform", "");
        item["mcu"] = row.value("mcu", "");
        item["features"] = row.value("features", json::array());
        recent.push_back(std::move(item));
    }
    // 与旧 context() 一样：未压缩时最多取最近 10 条，且最旧在前、最新在后。
    const bool only_long_term = history.size() == 1 && history.front().value("kind", "") == "long_term";
    if ((history.empty() || only_long_term) && recent.size() > 10)
        recent.erase(recent.begin(), recent.end() - 10);
    for (auto& item : recent) history.push_back(std::move(item));
    while (history.size() > 1 &&
           (history.dump().size() > budget.byte_limit ||
            estimate_tokens(history.dump()) > budget.token_limit)) {
        // 优先丢掉较早的未压缩原文，保留长期记忆与滚动摘要。
        auto it = history.begin();
        if (it->value("kind", "") == "long_term" || it->value("kind", "") == "rolling_summary") ++it;
        if (it != history.end() && it + 1 != history.end()) history.erase(it);
        else break;
    }
    return history;
}

json ContextManager::status() {
    SummaryLock lock(root_);
    const auto budget = load_budget();
    auto enabled = load_enabled();
    json summary = compact_locked(enabled, budget);
    size_t bytes = 0, tokens = 0;
    over_budget(enabled, budget, bytes, tokens);
    std::set<std::string> covered;
    if (summary.is_object() && summary.contains("covered_task_ids"))
        for (const auto& id : summary["covered_task_ids"])
            if (id.is_string()) covered.insert(id.get<std::string>());
    int compressed = 0, uncompressed = 0;
    for (const auto& row : enabled) {
        if (covered.count(row.value("id", ""))) ++compressed;
        else ++uncompressed;
    }
    json assembled = assemble_locked(false);
    size_t assembled_bytes = assembled.dump().size();
    size_t assembled_tokens = estimate_tokens(assembled.dump());
    return {
        {"budget", {
            {"round_limit", budget.round_limit},
            {"keep_recent", budget.keep_recent},
            {"byte_limit", budget.byte_limit},
            {"token_limit", budget.token_limit},
            {"enabled_count", enabled.size()},
            {"compressed_count", compressed},
            {"uncompressed_count", uncompressed},
            {"bytes", bytes},
            {"tokens", tokens},
            {"assembled_bytes", assembled_bytes},
            {"assembled_tokens", assembled_tokens},
            {"over_budget", static_cast<int>(enabled.size()) > budget.round_limit ||
                            bytes > budget.byte_limit || tokens > budget.token_limit}
        }},
        {"summary", [&] {
            if (!summary.is_object()) return json(nullptr);
            auto cleaned = summary;
            cleaned["entities"] = ContextEntities::from_json(summary.value("entities", json::object())).to_json();
            return cleaned;
        }()},
        {"assembled", assembled}
    };
}

json ContextManager::assemble_for_understand() {
    SummaryLock lock(root_);
    return assemble_locked(true);
}

json ContextManager::assemble_for_codegen() {
    return assemble_for_understand();
}

json ContextManager::assemble_for_repair() {
    return assemble_for_understand();
}

bool ContextManager::maybe_compact() {
    SummaryLock lock(root_);
    if (!lock.acquired) return false;
    compact_locked(load_enabled(), load_budget());
    long_term_.maybe_auto_merge();
    return true;
}

json ContextManager::consolidate(const json& body, int& status) {
    (void)body;
    SummaryLock lock(root_);
    if (!lock.acquired) return failure(500, status, "无法锁定上下文文件");
    auto enabled = load_enabled();
    auto budget = load_budget();
    // 手动整理时即使尚未超限，也把较早记忆压进滚动摘要，便于界面立即看到压缩结果。
    ContextBudget forced = budget;
    if (static_cast<int>(enabled.size()) > forced.keep_recent)
        forced.round_limit = std::min(forced.round_limit, std::max(1, forced.keep_recent));
    auto summary = compact_locked(enabled, forced);
    int merge_status = 200;
    auto merged = long_term_.consolidate(true, merge_status);
    if (merge_status != 200) {
        status = merge_status;
        return merged;
    }
    status = 200;
    return {{"ok", true}, {"summary", summary.is_object() ? summary : json(nullptr)},
            {"long_term", merged}};
}

json ContextManager::update_summary(const json& body, int& status) {
    if (!body.is_object() || !body.contains("revision") || !body["revision"].is_number_integer() ||
        !body.contains("summary") || !body["summary"].is_string())
        return failure(400, status, "请提供滚动摘要文本和版本");
    const auto& text = body["summary"].get_ref<const std::string&>();
    if (text.find_first_not_of(" \r\n\t") == std::string::npos || text.size() > 16000)
        return failure(400, status, "滚动摘要不能为空，最长 16000 字节");
    SummaryLock lock(root_);
    if (!lock.acquired) return failure(500, status, "无法锁定滚动摘要文件");
    json current = load_summary();
    if (!current.is_object()) return failure(404, status, "当前还没有滚动摘要");
    if (current.at("revision") != body.at("revision"))
        return failure(409, status, "滚动摘要已在其他窗口更新，请重新载入后再保存");
    json next = current;
    next["history"] = current.value("history", json::array());
    next["history"].push_back(history_entry(current));
    next["summary"] = utf8_clean(text);
    auto extracted = ContextEntities::extract(json::array({json{{"input", text}, {"summary", text}}}));
    auto previous = ContextEntities::from_json(current.value("entities", json::object()));
    extracted.merge(previous);
    next["entities"] = extracted.to_json();
    next["revision"] = current.at("revision").get<long long>() + 1;
    next["updated_at"] = timestamp();
    next["mode"] = "manual";
    if (!save_summary(next)) return failure(500, status, "写入滚动摘要失败，请检查写权限及可用空间");
    status = 200;
    return next;
}

json ContextManager::rollback_summary(const json& body, int& status) {
    if (!body.is_object() || !body.contains("revision") || !body["revision"].is_number_integer() ||
        !body.contains("target_revision") || !body["target_revision"].is_number_integer())
        return failure(400, status, "请提供当前版本和要恢复的历史版本");
    SummaryLock lock(root_);
    if (!lock.acquired) return failure(500, status, "无法锁定滚动摘要文件");
    json current = load_summary();
    if (!current.is_object()) return failure(404, status, "当前还没有滚动摘要");
    if (current.at("revision") != body.at("revision"))
        return failure(409, status, "滚动摘要已在其他窗口更新，请重新载入后再回滚");
    const auto target = body.at("target_revision").get<long long>();
    json found;
    for (const auto& item : current.value("history", json::array())) {
        if (item.is_object() && item.value("revision", 0LL) == target) found = item;
    }
    if (!found.is_object()) return failure(404, status, "找不到要恢复的历史版本");
    json next = current;
    next["history"] = current.value("history", json::array());
    next["history"].push_back(history_entry(current));
    for (auto key : {"summary", "entities", "covered_task_ids", "mode", "budget"})
        if (found.contains(key)) next[key] = found[key];
    next["revision"] = current.at("revision").get<long long>() + 1;
    next["updated_at"] = timestamp();
    next["mode"] = "rollback";
    if (!save_summary(next)) return failure(500, status, "回滚滚动摘要失败，请检查写权限及可用空间");
    status = 200;
    return next;
}

} // namespace mwb
