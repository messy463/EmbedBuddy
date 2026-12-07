// ============================================================
// 工程导入 / 确定性代码理解 / 补丁计划 / Diff 实现
// ============================================================
#include "project.h"
#include "build.h"   // run_process（ZIP 外部解压兜底）

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>

namespace mwb {

namespace fs = std::filesystem;

namespace {

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}

// 在 PATH/系统目录中解析可执行文件（CreateProcess 不会自动搜索 PATH）
std::string resolve_exe(const std::string& name) {
#ifdef _WIN32
    std::wstring w(name.begin(), name.end());
    w += L".exe";
    wchar_t buf[4096];
    DWORD n = SearchPathW(nullptr, w.c_str(), nullptr, 4096, buf, nullptr);
    if (n > 0 && n < 4096) {
        std::wstring ws(buf, n);
        return std::string(ws.begin(), ws.end());
    }
#endif
    return name;
}
bool contains(const std::string& s, const std::string& sub) {
    return s.find(sub) != std::string::npos;
}
bool ends_with(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() &&
           s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string read_text(const std::string& path, size_t max_bytes = 512 * 1024) {
    std::ifstream f(fs::u8path(path), std::ios::binary);
    if (!f) return "";
    std::ostringstream ss;
    ss << f.rdbuf();
    std::string s = ss.str();
    if (s.size() > max_bytes) s = utf8_prefix(s, max_bytes);
    return s;
}

bool write_text(const std::string& path, const std::string& content) {
    std::error_code ec;
    auto p = fs::u8path(path);
    if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
    std::ofstream f(fs::u8path(path), std::ios::binary);
    if (!f) return false;
    f.write(content.data(), (std::streamsize)content.size());
    return f.good();
}

std::string join(const std::vector<std::string>& v, const std::string& sep = ", ") {
    std::string s;
    for (size_t i = 0; i < v.size(); ++i) {
        if (i) s += sep;
        s += v[i];
    }
    return s;
}

int count_lines(const std::string& s) {
    if (s.empty()) return 0;
    int n = 1;
    for (char c : s) if (c == '\n') ++n;
    return n;
}

bool safe_rel_path(const std::string& raw, std::string& norm) {
    if (raw.empty() || raw.size() > 260) return false;
    std::string p = raw;
    std::replace(p.begin(), p.end(), '\\', '/');
    if (p[0] == '/') return false;
    if (p.size() > 1 && p[1] == ':') return false;
    std::vector<std::string> parts;
    std::string cur;
    for (char c : p) {
        if (c == '/') {
            if (cur.empty()) return false;
            parts.push_back(cur);
            cur.clear();
        } else {
            cur += c;
        }
    }
    if (cur.empty()) return false;
    parts.push_back(cur);

    static const std::set<std::string> reserved = {
        "con", "prn", "aux", "nul",
        "com1", "com2", "com3", "com4", "com5", "com6", "com7", "com8", "com9",
        "lpt1", "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9"};
    for (const auto& s : parts) {
        if (s == "." || s == "..") return false;
        if (s.size() > 120) return false;
        if (s.back() == '.' || s.back() == ' ') return false;  // Windows 会去掉尾部点/空格
        for (char c : s) {
            unsigned char u = (unsigned char)c;
            if (u < 0x20) return false;
            // Windows 非法字符 / NTFS 备用数据流
            if (c == ':' || c == '<' || c == '>' || c == '"' || c == '|' ||
                c == '?' || c == '*') return false;
        }
        std::string base = lower(s.substr(0, s.find('.')));
        if (reserved.count(base)) return false;  // CON.txt 同样保留
    }
    norm = p;
    return true;
}

// ---------------- ZIP ----------------
struct ZipEntry {
    std::string name;       // 已归一化
    bool is_dir = false;
    uint16_t method = 0;
    uint32_t comp_size = 0;
    uint32_t uncomp_size = 0;
    uint32_t local_offset = 0;
};

uint16_t rd16(const std::string& d, size_t p) {
    return (uint16_t)((unsigned char)d[p] | ((unsigned char)d[p + 1] << 8));
}
uint32_t rd32(const std::string& d, size_t p) {
    return (uint32_t)((unsigned char)d[p] | ((unsigned char)d[p + 1] << 8) |
                      ((unsigned char)d[p + 2] << 16) | ((unsigned char)d[p + 3] << 24));
}

bool read_zip_entries(const std::string& zip_path, std::vector<ZipEntry>& entries,
                      std::string& error) {
    std::ifstream f(zip_path, std::ios::binary);
    if (!f) { error = "无法打开 ZIP 文件"; return false; }
    std::ostringstream ss;
    ss << f.rdbuf();
    std::string data = ss.str();
    if (data.size() < 22) { error = "ZIP 文件过小或损坏"; return false; }
    if (data.size() > 200u * 1024 * 1024) { error = "ZIP 文件超过 200MB 上限"; return false; }

    // 找 EOCD
    size_t eocd = std::string::npos;
    size_t begin = data.size() > 65557 ? data.size() - 65557 : 0;
    size_t endpos = data.size() >= 22 ? data.size() - 22 : 0;
    size_t i = endpos + 1;
    while (i > begin) {
        --i;
        if (rd32(data, i) == 0x06054b50u) { eocd = i; break; }
    }
    if (eocd == std::string::npos) { error = "ZIP 缺少中央目录（可能不是有效 ZIP）"; return false; }
    uint16_t count = rd16(data, eocd + 10);
    uint32_t cd_offset = rd32(data, eocd + 16);
    if (count == 0xFFFF || cd_offset == 0xFFFFFFFFu) {
        error = "暂不支持 ZIP64（条目数或偏移过大）";
        return false;
    }
    if (count > 3000) { error = "ZIP 条目数超过 3000 上限"; return false; }
    if (cd_offset >= data.size()) { error = "ZIP 中央目录偏移非法"; return false; }

    size_t p = cd_offset;
    unsigned long long total_uncompressed = 0;
    std::set<std::string> seen_names;
    for (uint16_t i = 0; i < count; ++i) {
        if (p + 46 > data.size() || rd32(data, p) != 0x02014b50u) {
            error = "ZIP 中央目录损坏";
            return false;
        }
        uint16_t made_by = rd16(data, p + 4);
        uint16_t method = rd16(data, p + 10);
        uint32_t comp = rd32(data, p + 20);
        uint32_t uncomp = rd32(data, p + 24);
        uint16_t name_len = rd16(data, p + 28);
        uint16_t extra_len = rd16(data, p + 30);
        uint16_t comment_len = rd16(data, p + 32);
        uint32_t local = rd32(data, p + 42);
        uint32_t ext_attr = rd32(data, p + 38);
        if (comp == 0xFFFFFFFFu || uncomp == 0xFFFFFFFFu || local == 0xFFFFFFFFu) {
            error = "暂不支持 ZIP64 条目";
            return false;
        }
        // 拒绝 Unix 符号链接（tar 解压可能据此写出目录外文件）
        if ((made_by >> 8) == 3 && ((ext_attr >> 16) & 0xF000u) == 0xA000u) {
            error = "ZIP 包含符号链接条目，出于安全拒绝导入";
            return false;
        }
        // 只允许普通文件 / 目录；FIFO、设备文件等一律拒绝
        if ((made_by >> 8) == 3) {
            uint32_t mode = (ext_attr >> 16) & 0xF000u;
            if (mode != 0 && mode != 0x4000u && mode != 0x8000u) {
                error = "ZIP 包含特殊文件条目（FIFO/设备等），拒绝导入";
                return false;
            }
        }
        if (p + 46 + name_len > data.size()) { error = "ZIP 条目名越界"; return false; }
        std::string raw = data.substr(p + 46, name_len);
        p += 46 + name_len + extra_len + comment_len;

        // 目录条目（以 / 结尾）是合法 ZIP 结构，不能按文件路径拒绝；
        // 去掉末尾斜杠后仍要做路径安全校验。
        std::string entry_name = raw;
        bool is_dir = false;
        while (!entry_name.empty() &&
               (entry_name.back() == '/' || entry_name.back() == '\\')) {
            is_dir = true;
            entry_name.pop_back();
        }
        std::string norm;
        if (entry_name.empty() || !safe_rel_path(entry_name, norm)) {
            error = "ZIP 中包含不安全路径（绝对路径/盘符/.. 穿越/Windows 保留名）: " + raw;
            return false;
        }
        if (!seen_names.insert(norm).second) {
            error = "ZIP 包含重复条目: " + norm;
            return false;
        }
        total_uncompressed += uncomp;
        if (total_uncompressed > 200ull * 1024 * 1024) {
            error = "ZIP 解压后总大小超过 200MB 上限（疑似压缩炸弹）";
            return false;
        }
        ZipEntry e;
        e.name = norm;
        e.is_dir = is_dir;
        e.method = method;
        e.comp_size = comp;
        e.uncomp_size = uncomp;
        e.local_offset = local;
        entries.push_back(e);
    }

    // 再校验每个条目的本地头文件名：外部 tar 解压使用本地头，
    // 防止“中央目录安全、本地头 ../ 穿越”的构造 ZIP 绕过检查。
    for (const auto& e : entries) {
        size_t lp = e.local_offset;
        if (lp + 30 > data.size() || rd32(data, lp) != 0x04034b50u) {
            error = "ZIP 本地头损坏: " + e.name;
            return false;
        }
        uint16_t lname_len = rd16(data, lp + 26);
        uint16_t lextra_len = rd16(data, lp + 28);
        if (lp + 30 + lname_len > data.size()) {
            error = "ZIP 本地头文件名越界: " + e.name;
            return false;
        }
        std::string local_name = data.substr(lp + 30, lname_len);
        while (!local_name.empty() &&
               (local_name.back() == '/' || local_name.back() == '\\'))
            local_name.pop_back();
        std::string local_norm;
        if (local_name.empty() || !safe_rel_path(local_name, local_norm)) {
            error = "ZIP 本地头包含不安全路径: " + local_name;
            return false;
        }
        if (local_norm != e.name) {
            error = "ZIP 本地头与中央目录文件名不一致: " + local_norm + " != " + e.name;
            return false;
        }
        (void)lextra_len;
    }
    return true;
}

bool extract_stored(const std::string& zip_path, const std::vector<ZipEntry>& entries,
                    const std::string& dest, std::string& error) {
    std::ifstream f(zip_path, std::ios::binary);
    if (!f) { error = "无法打开 ZIP 文件"; return false; }
    std::ostringstream ss;
    ss << f.rdbuf();
    std::string data = ss.str();
    for (const auto& e : entries) {
        if (e.is_dir) {
            std::error_code ec;
            fs::create_directories(fs::u8path(dest) / fs::u8path(e.name), ec);
            continue;
        }
        if (e.method != 0) { error = "包含压缩条目，需要外部解压工具"; return false; }
        size_t p = e.local_offset;
        if (p + 30 > data.size() || rd32(data, p) != 0x04034b50u) {
            error = "ZIP 本地头损坏: " + e.name;
            return false;
        }
        uint16_t name_len = rd16(data, p + 26);
        uint16_t extra_len = rd16(data, p + 28);
        size_t start = p + 30 + name_len + extra_len;
        if (start + e.comp_size > data.size()) { error = "ZIP 数据越界: " + e.name; return false; }
        std::string content = data.substr(start, e.comp_size);
        std::error_code ec;
        fs::path out = fs::u8path(dest) / fs::u8path(e.name);
        fs::create_directories(out.parent_path(), ec);
        if (!write_text(out.u8string(), content)) {
            error = "写入解压文件失败: " + e.name;
            return false;
        }
    }
    return true;
}

bool copy_tree(const std::string& src, const std::string& dst, std::string& error,
               json& info) {
    static const std::set<std::string> skip_dirs = {
        ".git", ".svn", ".vs", ".idea", "build", "Build", "Debug", "Release",
        "node_modules", "__pycache__", ".vscode", ".mwb-trash", "out", "Objects", "Listings"};
    std::error_code ec;
    auto s = fs::u8path(src);
    if (!fs::is_directory(s, ec)) { error = "目录不存在: " + src; return false; }
    if (fs::is_symlink(s, ec)) { error = "工程根目录是符号链接，出于安全拒绝导入"; return false; }
    const auto inside = fs::relative(fs::u8path(dst), s, ec);
    if (!ec && !inside.empty() && *inside.begin() != "..") {
        error = "请选择独立工程文件夹，不能将包含工作区 output 的上级目录作为修改任务输入";
        return false;
    }
    ec.clear();
    int files = 0;
    long long total = 0;
    for (fs::recursive_directory_iterator it(s, ec), end; it != end; it.increment(ec)) {
        if (ec) { error = "遍历目录失败: " + ec.message(); return false; }
        std::string name = it->path().filename().u8string();
        if (it->is_symlink()) {
            error = "工程包含符号链接，出于安全拒绝导入: " +
                    fs::relative(it->path(), s, ec).generic_u8string();
            return false;
        }
        if (it->is_directory()) {
            if (skip_dirs.count(name)) it.disable_recursion_pending();
            continue;
        }
        if (!it->is_regular_file()) continue;
        std::error_code e2;
        auto sz = fs::file_size(it->path(), e2);
        if (e2 || sz > 10u * 1024 * 1024) continue;
        std::string rel = fs::relative(it->path(), s, e2).generic_u8string();
        if (e2) continue;
        std::string norm;
        if (!safe_rel_path(rel, norm)) continue;
        if (++files > 3000) { error = "工程文件数超过 3000 上限"; return false; }
        total += (long long)sz;
        if (total > 100LL * 1024 * 1024) { error = "工程总大小超过 100MB 上限"; return false; }
        fs::path out = fs::u8path(dst) / fs::u8path(norm);
        fs::create_directories(out.parent_path(), e2);
        fs::copy_file(it->path(), out, fs::copy_options::overwrite_existing, e2);
        if (e2) { error = "复制文件失败: " + rel + " (" + e2.message() + ")"; return false; }
    }
    if (files == 0) { error = "工程中没有可导入的文件（或全部被过滤）"; return false; }
    info["files"] = files;
    info["bytes"] = total;
    return true;
}

void flatten_single_root(const std::string& dir) {
    std::error_code ec;
    std::vector<fs::path> entries;
    for (fs::directory_iterator it(dir, ec), end; it != end && !ec; it.increment(ec))
        entries.push_back(it->path());
    if (entries.size() != 1 || !fs::is_directory(entries[0], ec)) return;
    fs::path root = entries[0];
    // 仅当只有一个顶层目录时，把它当工程根
    std::vector<fs::path> children;
    for (fs::directory_iterator it(root, ec), end; it != end && !ec; it.increment(ec))
        children.push_back(it->path());
    for (const auto& c : children) {
        std::string name = c.filename().u8string();
        std::error_code e2;
        fs::rename(c, fs::u8path(dir) / fs::u8path(name), e2);
        if (e2) {
            fs::copy(c, fs::u8path(dir) / fs::u8path(name),
                     fs::copy_options::recursive | fs::copy_options::overwrite_existing, e2);
            if (!e2) fs::remove_all(c, e2);
        }
    }
    fs::remove_all(root, ec);
}

} // namespace

// ============================================================
// JSON 序列化
// ============================================================
json ProjectFileInfo::to_json() const {
    return json{{"path", path}, {"kind", kind}, {"size", size}, {"lines", lines}};
}

json ProjectSymbol::to_json() const {
    return json{{"name", name}, {"kind", kind}, {"file", file},
                {"line", line}, {"signature", signature}};
}

json ProjectIndex::to_json() const {
    json fs_json = json::array();
    for (const auto& f : files) fs_json.push_back(f.to_json());
    json sym = json::array();
    for (const auto& s : symbols) sym.push_back(s.to_json());
    json bf = json::array();
    for (const auto& b : build_files) bf.push_back(b);
    return json{
        {"root", root}, {"name", name}, {"mcu", mcu}, {"platform", platform},
        {"build_system", build_system}, {"files", fs_json}, {"symbols", sym},
        {"headers", headers}, {"peripheral_usage", peripheral_usage},
        {"build_files", bf},
        {"has_startup", has_startup}, {"has_linker", has_linker},
        {"has_hal_conf", has_hal_conf}
    };
}

std::string ProjectIndex::summary() const {
    std::ostringstream os;
    os << "工程: " << name << "\n";
    os << "MCU: " << mcu << "（" << platform << "）\n";
    os << "构建体系: " << build_system << "\n";
    int sources = 0, headers = 0;
    for (const auto& f : files) {
        if (f.kind == "source") ++sources;
        if (f.kind == "header") ++headers;
    }
    os << "文件: " << files.size() << " 个（源码 " << sources << " / 头文件 " << headers << "）\n";
    if (!build_files.empty()) os << "构建配置: " << join(build_files) << "\n";
    os << "函数/宏符号: " << symbols.size() << " 个\n";
    if (!peripheral_usage.empty()) {
        os << "外设使用: ";
        bool first = true;
        for (auto it = peripheral_usage.begin(); it != peripheral_usage.end(); ++it) {
            if (!first) os << ", ";
            first = false;
            os << it.key();
        }
        os << "\n";
    }
    return os.str();
}

// ============================================================
// 导入
// ============================================================
bool import_project_files(const std::string& source, bool is_zip,
                          const std::string& dest_root,
                          std::string& error, json& info) {
    std::error_code ec;
    fs::path dst = fs::u8path(dest_root) / "input";
    fs::remove_all(dst, ec);
    fs::create_directories(dst, ec);
    if (ec) { error = "无法创建导入目录: " + ec.message(); return false; }

    if (!is_zip) {
        if (!copy_tree(source, dst.u8string(), error, info)) return false;
        info["source"] = source;
        info["type"] = "directory";
        return true;
    }

    // ZIP：先校验条目名（防路径穿越），再解压
    std::vector<ZipEntry> entries;
    if (!read_zip_entries(source, entries, error)) return false;
    if (entries.empty()) { error = "ZIP 中没有文件"; return false; }

    bool all_stored = true;
    for (const auto& e : entries)
        if (!e.is_dir && e.method != 0) all_stored = false;

    if (all_stored) {
        if (!extract_stored(source, entries, dst.u8string(), error)) return false;
    } else {
        // 使用系统 bsdtar（先校验过条目名，且解压目录受限于临时目录）
        std::string tar = resolve_exe("tar");
        ProcResult pr = run_process(tar, {"-xf", source, "-C", dst.u8string()},
                                    "", 120000, 1024 * 1024);
        if (!pr.started || pr.exit_code != 0) {
            error = "ZIP 解压失败（需要 tar/bsdtar 支持）: " + utf8_prefix(pr.error + " " + pr.stderr_text, 200);
            return false;
        }
    }

    // 解压后核对实际文件大小与中央目录声明，识别“声明很小、实际很大”的压缩炸弹
    {
        std::map<std::string, uint32_t> declared;
        for (const auto& e : entries)
            if (!e.is_dir) declared[e.name] = e.uncomp_size;
        unsigned long long actual_total = 0;
        for (fs::recursive_directory_iterator it(dst, ec), end; it != end; it.increment(ec)) {
            if (!it->is_regular_file()) continue;
            fs::path rel = fs::relative(it->path(), dst, ec);
            if (ec) continue;
            std::string name = rel.generic_u8string();
            auto dit = declared.find(name);
            if (dit == declared.end()) {
                error = "ZIP 解压出现未声明文件，拒绝导入: " + name;
                fs::remove_all(dst, ec);
                return false;
            }
            std::error_code e2;
            auto size = fs::file_size(it->path(), e2);
            if (e2 || size != (uint64_t)dit->second) {
                error = "ZIP 条目大小与声明不一致（疑似压缩炸弹）: " + name;
                fs::remove_all(dst, ec);
                return false;
            }
            actual_total += size;
            if (actual_total > 200ull * 1024 * 1024) {
                error = "ZIP 实际解压大小超过 200MB 上限（疑似压缩炸弹）";
                fs::remove_all(dst, ec);
                return false;
            }
        }
    }

    flatten_single_root(dst.u8string());

    // 解压后再校验：拒绝符号链接（tar 兜底解压时尤其重要）
    for (fs::recursive_directory_iterator it(dst, ec), end; it != end; it.increment(ec)) {
        if (ec) break;
        if (it->is_symlink()) {
            error = "ZIP 解压产生符号链接，出于安全拒绝导入: " +
                    fs::relative(it->path(), dst, ec).generic_u8string();
            fs::remove_all(dst, ec);
            return false;
        }
    }

    // 解压后再校验：所有落盘文件必须位于 dst 内
    fs::path dst_abs = fs::absolute(dst, ec);
    int files = 0;
    long long total = 0;
    for (fs::recursive_directory_iterator it(dst, ec), end; it != end && !ec; it.increment(ec)) {
        if (!it->is_regular_file()) continue;
        fs::path rel = fs::relative(it->path(), dst_abs, ec);
        if (ec || rel.empty()) continue;
        std::string norm;
        if (!safe_rel_path(rel.generic_u8string(), norm)) {
            error = "ZIP 解压越界: " + rel.generic_u8string();
            return false;
        }
        ++files;
        std::error_code e2;
        total += (long long)fs::file_size(it->path(), e2);
        if (files > 3000 || total > 100LL * 1024 * 1024) {
            error = "ZIP 内容超过 3000 文件 / 100MB 上限";
            return false;
        }
    }
    if (files == 0) { error = "ZIP 中没有可导入的文件"; return false; }
    info["files"] = files;
    info["bytes"] = total;
    info["source"] = source;
    info["type"] = "zip";
    return true;
}

// ============================================================
// 扫描
// ============================================================
std::vector<std::string> list_project_files(const std::string& project_dir) {
    static const std::set<std::string> skip_dirs = {
        ".git", ".svn", ".vs", ".idea", "build", "Build", "Debug", "Release",
        "node_modules", "__pycache__", ".mwb-trash", "obj", "out"};
    std::vector<std::string> out;
    std::error_code ec;
    auto root = fs::u8path(project_dir);
    for (fs::recursive_directory_iterator it(root, ec), end; it != end; it.increment(ec)) {
        if (ec) break;
        std::string name = it->path().filename().u8string();
        if (it->is_directory()) {
            if (skip_dirs.count(name)) it.disable_recursion_pending();
            continue;
        }
        if (!it->is_regular_file()) continue;
        std::string rel = fs::relative(it->path(), root, ec).generic_u8string();
        if (ec) continue;
        std::string norm;
        if (!safe_rel_path(rel, norm)) continue;
        out.push_back(norm);
        if (out.size() > 5000) break;
    }
    std::sort(out.begin(), out.end());
    return out;
}

namespace {

struct ParsedFile {
    std::string path;
    std::string content;
    std::string kind;
};

std::string classify(const std::string& path) {
    std::string low = lower(path);
    std::string name = lower(fs::u8path(path).filename().u8string());
    if (name == "cmakelists.txt" || name == "makefile" || ends_with(low, ".mk") ||
        ends_with(low, ".uvprojx") || ends_with(low, ".uvproj") ||
        ends_with(low, ".cproject") || name == "platformio.ini")
        return "build";
    if (ends_with(low, ".c") || ends_with(low, ".cpp") || ends_with(low, ".cc") ||
        ends_with(low, ".cxx"))
        return "source";
    if (ends_with(low, ".h") || ends_with(low, ".hpp") || ends_with(low, ".hh"))
        return "header";
    if (ends_with(low, ".s") || ends_with(low, ".asm")) return "asm";
    if (ends_with(low, ".ioc") || ends_with(low, ".ld") || ends_with(low, ".json") ||
        ends_with(low, ".xml") || ends_with(low, ".ini") || ends_with(low, ".cfg"))
        return "config";
    if (ends_with(low, ".md") || ends_with(low, ".txt") || ends_with(low, ".rst"))
        return "doc";
    return "other";
}

bool text_like(const std::string& path) {
    std::string kind = classify(path);
    if (kind == "source" || kind == "header" || kind == "build" ||
        kind == "config" || kind == "doc" || kind == "asm")
        return true;
    return false;
}

int line_of(const std::string& content, size_t pos) {
    int line = 1;
    for (size_t i = 0; i < pos && i < content.size(); ++i)
        if (content[i] == '\n') ++line;
    return line;
}

std::string trim_str(std::string s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

} // namespace

ProjectIndex scan_project(const std::string& project_dir) {
    ProjectIndex idx;
    idx.root = project_dir;
    std::error_code ec;
    auto root = fs::u8path(project_dir);
    idx.name = fs::absolute(root, ec).filename().u8string();
    if (idx.name.empty()) idx.name = "project";

    std::vector<ParsedFile> texts;
    for (const auto& rel : list_project_files(project_dir)) {
        std::string full = (root / fs::u8path(rel)).u8string();
        ProjectFileInfo fi;
        fi.path = rel;
        fi.kind = classify(rel);
        std::error_code e2;
        fi.size = (long long)fs::file_size(fs::u8path(full), e2);
        if (e2) fi.size = 0;
        idx.files.push_back(fi);

        if (!text_like(rel)) continue;
        std::string content = read_text(full);
        if (content.empty()) continue;
        idx.files.back().lines = count_lines(content);
        texts.push_back({rel, content, fi.kind});

        std::string low = lower(rel);
        std::string base = lower(fs::u8path(rel).filename().u8string());
        if (fi.kind == "build") idx.build_files.push_back(rel);
        if (base.rfind("startup_", 0) == 0) idx.has_startup = true;
        if (ends_with(low, ".ld")) idx.has_linker = true;
        if (base == "stm32f1xx_hal_conf.h") idx.has_hal_conf = true;
        if (ends_with(low, ".s") || ends_with(low, ".asm")) idx.has_startup = true;
    }

    // 构建体系
    for (const auto& f : idx.files) {
        std::string low = lower(f.path);
        std::string base = lower(fs::u8path(f.path).filename().u8string());
        if (base == "platformio.ini") idx.build_system = "platformio";
        else if (ends_with(low, ".cproject") && idx.build_system.empty()) idx.build_system = "stm32cubeide";
        else if (ends_with(low, ".uvprojx") && idx.build_system.empty()) idx.build_system = "keil";
        else if (base == "cmakelists.txt" && idx.build_system.empty()) idx.build_system = "cmake";
        else if (base == "makefile" && idx.build_system.empty()) idx.build_system = "makefile";
    }
    if (idx.build_system.empty()) idx.build_system = "unknown";

    // include 依赖
    std::set<std::string> all_headers;
    std::map<std::string, std::string> header_by_base;
    std::map<std::string, int> base_count;
    for (const auto& f : idx.files) {
        if (f.kind != "header") continue;
        all_headers.insert(f.path);
        std::string base = lower(fs::u8path(f.path).filename().u8string());
        header_by_base[base] = f.path;
        base_count[base]++;
    }
    // 同名头文件不唯一时不参与按文件名解析，避免猜错
    for (const auto& kv : base_count)
        if (kv.second > 1) header_by_base.erase(kv.first);

    std::regex inc_re(R"RE(#[ \t]*include[ \t]*"([^"]+)")RE");
    std::regex func_re(
        R"((?:^|\n)[ \t]*(?:static[ \t]+|inline[ \t]+|__weak[ \t]+|extern[ \t]+)*[A-Za-z_][A-Za-z0-9_]*[ \t\*]+([A-Za-z_][A-Za-z0-9_]*)[ \t]*\(([^;{}]{0,300})\)[ \t\n]*\{)");
    std::regex proto_re(
        R"((?:^|\n)[ \t]*(?:extern[ \t]+)?[A-Za-z_][A-Za-z0-9_]*[ \t\*]+([A-Za-z_][A-Za-z0-9_]*)[ \t]*\(([^;{}]{0,300})\)[ \t]*;)");
    std::regex macro_re(R"((?:^|\n)[ \t]*#[ \t]*define[ \t]+([A-Za-z_][A-Za-z0-9_]*))");
    std::regex periph_re(R"(\b(GPIO[A-E]|USART[1-3]|UART[1-3]|TIM[1-9]|ADC[1-3]|I2C[1-2]|SPI[1-2]|EXTI[0-9_]*|RCC|NVIC|DMA[12])\b)");
    std::regex mcu_re(R"(STM32F[0-9]{3}[A-Z0-9]{2,6})");

    std::set<std::string> seen_sym;
    std::map<std::string, int> mcu_votes;
    for (const auto& pf : texts) {
        json inc = json::array();
        for (std::sregex_iterator it(pf.content.begin(), pf.content.end(), inc_re), end;
             it != end; ++it) {
            std::string header = (*it)[1].str();
            std::string dir = fs::u8path(pf.path).parent_path().generic_u8string();
            std::vector<std::string> cands = {header};
            if (!dir.empty()) cands.push_back(dir + "/" + header);
            std::string resolved;
            for (const auto& c : cands) {
                std::string norm;
                if (safe_rel_path(c, norm) && all_headers.count(norm)) { resolved = norm; break; }
            }
            if (resolved.empty()) {
                // 头文件目录（如 Core/Inc）中的同名文件
                std::string base = lower(fs::u8path(header).filename().u8string());
                auto hit = header_by_base.find(base);
                if (hit != header_by_base.end()) resolved = hit->second;
            }
            if (!resolved.empty()) inc.push_back(resolved);
        }
        if (!inc.empty()) idx.headers[pf.path] = inc;

        auto add = [&](std::smatch m, const char* kind) {
            ProjectSymbol s;
            s.name = m[1].str();
            s.kind = kind;
            s.file = pf.path;
            s.line = line_of(pf.content, (size_t)m.position(0));
            s.signature = trim_str(m.str(0));
            if (s.signature.size() > 180) s.signature = utf8_prefix(s.signature, 180);
            if (s.name.size() < 2) return;
            std::string key = s.file + "|" + s.name + "|" + std::to_string(s.line);
            if (!seen_sym.insert(key).second) return;
            idx.symbols.push_back(s);
        };
        if (pf.kind == "source" || pf.kind == "header") {
            for (std::sregex_iterator it(pf.content.begin(), pf.content.end(), func_re), end;
                 it != end; ++it) add(*it, "function");
            for (std::sregex_iterator it(pf.content.begin(), pf.content.end(), proto_re), end;
                 it != end; ++it) add(*it, "prototype");
            for (std::sregex_iterator it(pf.content.begin(), pf.content.end(), macro_re), end;
                 it != end; ++it) add(*it, "macro");
        }
        for (std::sregex_iterator it(pf.content.begin(), pf.content.end(), periph_re), end;
             it != end; ++it) {
            std::string name = (*it)[1].str();
            json& arr = idx.peripheral_usage[name];
            bool exists = false;
            if (arr.is_array())
                for (auto& v : arr) if (v.is_string() && v.get<std::string>() == pf.path) exists = true;
            if (!exists) {
                if (!arr.is_array()) arr = json::array();
                arr.push_back(pf.path);
            }
        }
        for (std::sregex_iterator it(pf.content.begin(), pf.content.end(), mcu_re), end;
             it != end; ++it) mcu_votes[(*it)[0].str()]++;
    }

    // MCU：取出现次数最多者；STM32F103C8TX 归一为 C8T6
    std::string best;
    int best_n = 0;
    for (const auto& kv : mcu_votes) {
        if (kv.second > best_n) { best = kv.first; best_n = kv.second; }
    }
    if (!best.empty()) {
        if (ends_with(best, "X") || ends_with(best, "x")) best.pop_back();
        if (best.rfind("STM32F103", 0) == 0 && best.size() >= 6) {
            if (best.find("C8") != std::string::npos) best = "STM32F103C8T6";
            else if (best.find("RB") != std::string::npos) best = "STM32F103RBT6";
        }
        idx.mcu = best;
    }
    idx.platform = idx.mcu.rfind("STM32", 0) == 0 ? "stm32" : "unknown";
    return idx;
}

std::map<std::string, std::string> read_project_text(
    const std::string& project_dir, const std::vector<std::string>& only) {
    std::map<std::string, std::string> out;
    auto root = fs::u8path(project_dir);
    std::vector<std::string> list = only;
    if (list.empty()) list = list_project_files(project_dir);
    for (const auto& rel : list) {
        if (!text_like(rel)) continue;
        std::string content = read_text((root / fs::u8path(rel)).u8string());
        if (content.empty()) continue;
        out[rel] = content;
    }
    return out;
}

bool write_project_file(const std::string& project_dir, const std::string& rel,
                        const std::string& content, std::string& error) {
    std::string norm;
    if (!safe_rel_path(rel, norm)) { error = "非法文件路径: " + rel; return false; }
    if (!write_text((fs::u8path(project_dir) / fs::u8path(norm)).u8string(), content)) {
        error = "写入文件失败: " + rel;
        return false;
    }
    return true;
}

bool project_path_ok(const std::string& rel) {
    std::string norm;
    return safe_rel_path(rel, norm);
}

bool copy_project_dir(const std::string& src, const std::string& dst, std::string& error) {
    static const std::set<std::string> skip_dirs = {
        ".git", ".svn", ".vs", ".idea", "build", "Build", "Debug", "Release",
        "node_modules", "__pycache__", ".mwb-trash", "obj", "out"};
    std::error_code ec;
    auto s = fs::u8path(src), d = fs::u8path(dst);
    if (!fs::is_directory(s, ec)) { error = "工程目录不存在: " + src; return false; }
    fs::remove_all(d, ec);
    fs::create_directories(d, ec);
    if (ec) { error = "无法创建目录: " + ec.message(); return false; }
    for (fs::recursive_directory_iterator it(s, ec), end; it != end; it.increment(ec)) {
        if (ec) { error = "遍历工程失败: " + ec.message(); return false; }
        std::string name = it->path().filename().u8string();
        if (it->is_directory()) {
            if (skip_dirs.count(name)) it.disable_recursion_pending();
            continue;
        }
        if (!it->is_regular_file()) continue;
        std::string rel = fs::relative(it->path(), s, ec).generic_u8string();
        if (ec) continue;
        std::string norm;
        if (!safe_rel_path(rel, norm)) continue;
        fs::path out = d / fs::u8path(norm);
        fs::create_directories(out.parent_path(), ec);
        fs::copy_file(it->path(), out, fs::copy_options::overwrite_existing, ec);
        if (ec) { error = "复制文件失败: " + rel + " (" + ec.message() + ")"; return false; }
    }
    return true;
}

// ============================================================
// 修改计划
// ============================================================
json EditPlan::to_json() const {
    json ps = json::array();
    for (const auto& p : patches)
        ps.push_back({{"file", p.file}, {"find", p.find}, {"replace", p.replace},
                      {"reason", p.reason}});
    json nf = json::array();
    for (const auto& f : new_files)
        nf.push_back({{"path", f.path}, {"content", f.content}, {"reason", f.reason}});
    json fl = json::array();
    for (const auto& f : files) fl.push_back(f);
    return json{{"supported", supported}, {"analysis", analysis}, {"reason", reason},
                {"risk", risk}, {"files", fl}, {"patches", ps}, {"new_files", nf},
                {"apply_report", apply_report}};
}

std::string EditPlan::summary() const {
    std::ostringstream os;
    if (!supported) {
        os << "不支持该修改：" << reason;
        return os.str();
    }
    os << analysis << "\n";
    os << "修改 " << files.size() << " 个文件，补丁 " << patches.size()
       << " 处，新增文件 " << new_files.size() << " 个";
    if (!risk.empty()) os << "\n风险：" << risk;
    return os.str();
}

bool parse_edit_plan(const json& j, EditPlan& plan, std::string& error) {
    if (!j.is_object()) { error = "修改计划不是 JSON 对象"; return false; }
    plan = EditPlan();
    plan.supported = j.value("supported", true);
    plan.analysis = j.value("analysis", "");
    plan.reason = j.value("reason", "");
    plan.risk = j.value("risk", "");
    if (!plan.supported) {
        if (plan.reason.empty()) plan.reason = "该需求超出当前工程支持范围";
        return true;
    }
    if (j.contains("patches") && j["patches"].is_array()) {
        for (const auto& p : j["patches"]) {
            if (!p.is_object()) continue;
            FilePatch fp;
            fp.file = p.value("file", "");
            fp.find = p.value("find", "");
            fp.replace = p.value("replace", "");
            fp.reason = p.value("reason", "");
            if (fp.file.empty() || fp.find.empty()) continue;
            plan.patches.push_back(std::move(fp));
        }
    }
    if (j.contains("new_files") && j["new_files"].is_array()) {
        for (const auto& n : j["new_files"]) {
            if (!n.is_object()) continue;
            NewFileSpec nf;
            nf.path = n.value("path", "");
            nf.content = n.value("content", "");
            nf.reason = n.value("reason", "");
            if (nf.path.empty() || nf.content.empty()) continue;
            plan.new_files.push_back(std::move(nf));
        }
    }
    if (j.contains("files") && j["files"].is_array()) {
        for (const auto& f : j["files"])
            if (f.is_string()) plan.files.push_back(f.get<std::string>());
    }
    std::set<std::string> touched(plan.files.begin(), plan.files.end());
    for (const auto& p : plan.patches) touched.insert(p.file);
    for (const auto& n : plan.new_files) touched.insert(n.path);
    plan.files.assign(touched.begin(), touched.end());
    if (plan.patches.empty() && plan.new_files.empty()) {
        error = "修改计划为空（没有补丁或新文件）";
        return false;
    }
    return true;
}

bool validate_edit_plan(const EditPlan& plan,
                        const std::map<std::string, std::string>& files,
                        std::string& error) {
    if (!plan.supported) return true;
    if (plan.patches.size() > 12) { error = "补丁数量超过 12 个上限"; return false; }
    if (plan.new_files.size() > 6) { error = "新增文件超过 6 个上限"; return false; }
    if (plan.files.size() > 8) { error = "涉及文件超过 8 个上限"; return false; }

    std::set<std::string> patched_files;
    struct Span { size_t pos; size_t len; };
    std::map<std::string, std::vector<Span>> spans;
    for (const auto& p : plan.patches) {
        auto it = files.find(p.file);
        if (it == files.end()) { error = "补丁指向不存在的文件: " + p.file; return false; }
        if (p.find.empty()) { error = "补丁 find 不能为空: " + p.file; return false; }
        if (p.find.size() > 4000) { error = "补丁片段过长（>4000 字符）: " + p.file; return false; }
        if (p.find == p.replace) { error = "补丁 find 与 replace 相同: " + p.file; return false; }
        if (it->second.size() > 200 &&
            p.find.size() * 100 > it->second.size() * 90) {
            error = "补丁覆盖文件比例过大（疑似整文件重写）: " + p.file;
            return false;
        }
        size_t pos = it->second.find(p.find);
        if (pos == std::string::npos) {
            error = "补丁片段在文件中不存在: " + p.file + "（大模型复述的代码与实际不一致）";
            return false;
        }
        if (it->second.find(p.find, pos + 1) != std::string::npos) {
            error = "补丁片段在文件中不唯一，无法安全应用: " + p.file;
            return false;
        }
        patched_files.insert(p.file);
        spans[p.file].push_back({pos, p.find.size()});
    }
    // 同一文件内的补丁区间不得重叠（重叠会导致顺序应用时互相破坏）
    for (auto& kv : spans) {
        auto& list = kv.second;
        std::sort(list.begin(), list.end(),
                  [](const Span& a, const Span& b) { return a.pos < b.pos; });
        for (size_t i = 1; i < list.size(); ++i) {
            if (list[i - 1].pos + list[i - 1].len > list[i].pos) {
                error = "补丁区间重叠，无法安全应用: " + kv.first;
                return false;
            }
        }
    }

    std::set<std::string> new_paths;
    for (const auto& n : plan.new_files) {
        std::string norm;
        if (!safe_rel_path(n.path, norm)) { error = "新增文件路径非法: " + n.path; return false; }
        if (!new_paths.insert(norm).second) { error = "新增文件路径重复: " + n.path; return false; }
        if (files.count(norm)) { error = "新增文件已存在: " + n.path; return false; }
        if (n.content.size() > 32768) { error = "新增文件过大（>32KB）: " + n.path; return false; }
        std::string low = lower(n.path);
        if (!(ends_with(low, ".c") || ends_with(low, ".h") || ends_with(low, ".cpp") ||
              ends_with(low, ".hpp")))
            { error = "新增文件类型不受支持: " + n.path; return false; }
    }
    return true;
}

bool apply_edit_plan(std::map<std::string, std::string>& files, const EditPlan& plan,
                     std::string& error, json* report) {
    if (!plan.supported) { error = plan.reason; return false; }
    if (!validate_edit_plan(plan, files, error)) return false;

    // 原子应用：所有修改先写到 staging，全部成功后再一次性提交。
    auto staged = files;
    for (size_t i = 0; i < plan.patches.size(); ++i) {
        const auto& p = plan.patches[i];
        auto it = staged.find(p.file);
        if (it == staged.end()) { error = "补丁目标文件丢失: " + p.file; return false; }
        size_t pos = it->second.find(p.find);
        if (pos == std::string::npos) {
            error = "补丁顺序应用时失配（可能被前序补丁覆盖）: " + p.file;
            return false;
        }
        if (it->second.find(p.find, pos + 1) != std::string::npos) {
            error = "补丁顺序应用后不再唯一: " + p.file;
            return false;
        }
        it->second.replace(pos, p.find.size(), p.replace);

        // 前序补丁不得破坏后续补丁的目标片段
        for (size_t j = i + 1; j < plan.patches.size(); ++j) {
            const auto& q = plan.patches[j];
            auto jt = staged.find(q.file);
            if (jt == staged.end()) { error = "补丁目标文件丢失: " + q.file; return false; }
            size_t qpos = jt->second.find(q.find);
            if (qpos == std::string::npos) {
                error = "补丁互相覆盖：前序补丁破坏了 " + q.file + " 的目标片段";
                return false;
            }
            if (jt->second.find(q.find, qpos + 1) != std::string::npos) {
                error = "补丁互相干扰：前序补丁使 " + q.file + " 的目标片段不唯一";
                return false;
            }
        }
    }

    json changed = json::array();
    for (const auto& p : plan.patches) changed.push_back(p.file);
    for (const auto& n : plan.new_files) {
        std::string norm;
        if (!safe_rel_path(n.path, norm) || staged.count(norm)) {
            error = "新增文件路径冲突: " + n.path;
            return false;
        }
        staged[norm] = n.content;
        changed.push_back(norm);
    }
    std::sort(changed.begin(), changed.end());
    changed.erase(std::unique(changed.begin(), changed.end()), changed.end());

    files = std::move(staged);   // 全部成功后才提交
    if (report) {
        *report = json{{"changed_files", changed},
                       {"patch_count", (int)plan.patches.size()},
                       {"new_file_count", (int)plan.new_files.size()}};
    }
    return true;
}

// ============================================================
// Diff（统一 diff，前后缀裁剪 + 小范围 LCS）
// ============================================================
namespace {

std::vector<std::string> split_lines(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == '\n') { out.push_back(cur); cur.clear(); }
        else if (c != '\r') cur += c;
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

} // namespace

std::string unified_diff(const std::string& path, const std::string& before,
                         const std::string& after) {
    if (before == after) return "";
    std::vector<std::string> a = split_lines(before), b = split_lines(after);
    size_t pre = 0;
    while (pre < a.size() && pre < b.size() && a[pre] == b[pre]) ++pre;
    size_t suf = 0;
    while (suf < a.size() - pre && suf < b.size() - pre &&
           a[a.size() - 1 - suf] == b[b.size() - 1 - suf]) ++suf;

    size_t a_mid = a.size() - pre - suf;
    size_t b_mid = b.size() - pre - suf;

    // 简化：中间部分整体替换（保留上下文 3 行），diff 仍然正确可读
    size_t ctx_start = pre > 3 ? pre - 3 : 0;
    size_t a_end = a.size() - (suf > 3 ? suf - 3 : 0);
    size_t b_end = b.size() - (suf > 3 ? suf - 3 : 0);
    size_t a_count = a_end > ctx_start ? a_end - ctx_start : 0;
    size_t b_count = b_end > ctx_start ? b_end - ctx_start : 0;

    std::ostringstream os;
    os << "--- a/" << path << "\n";
    os << "+++ b/" << path << "\n";
    os << "@@ -" << (ctx_start + 1) << "," << a_count << " +" << (ctx_start + 1)
       << "," << b_count << " @@\n";
    // 前 3 行上下文
    size_t ctx_prefix = pre > 3 ? 3 : pre;
    for (size_t i = pre - ctx_prefix; i < pre; ++i) os << " " << a[i] << "\n";
    // 中间：删除 a_mid 行，增加 b_mid 行
    for (size_t i = pre; i < pre + a_mid; ++i) os << "-" << a[i] << "\n";
    for (size_t i = pre; i < pre + b_mid; ++i) os << "+" << b[i] << "\n";
    // 后 3 行上下文
    size_t ctx_suffix = suf > 3 ? 3 : suf;
    for (size_t i = a.size() - suf; i < a.size() - suf + ctx_suffix; ++i)
        os << " " << a[i] << "\n";
    return os.str();
}

std::string build_diff(const std::map<std::string, std::string>& before,
                       const std::map<std::string, std::string>& after) {
    std::ostringstream os;
    for (const auto& kv : after) {
        auto it = before.find(kv.first);
        std::string old_text = it == before.end() ? "" : it->second;
        std::string d = unified_diff(kv.first, old_text, kv.second);
        if (!d.empty()) os << d << "\n";
    }
    for (const auto& kv : before) {
        if (after.count(kv.first)) continue;
        os << unified_diff(kv.first, kv.second, "") << "\n";
    }
    return os.str();
}

// ============================================================
// 不合理需求拦截
// ============================================================
bool instruction_allowed(const std::string& instruction, const ProjectIndex& index,
                         std::string& reason) {
    std::string text = trim_str(instruction);
    if (text.size() < 4) { reason = "需求描述过短，无法判断修改意图"; return false; }
    std::string low = lower(text);
    const std::vector<std::string> platform_changes = {
        "esp32", "arduino", "树莓派", "stm32h7", "stm32f4", "stm32f7",
        "换芯片", "更换芯片", "改mcu", "更改mcu", "移植到"};
    for (const auto& k : platform_changes) {
        if (contains(low, k)) {
            reason = "当前只支持 STM32F1（" + index.mcu +
                     "）工程的代码修改，不能更换芯片/平台（检测到：" + k + "）";
            return false;
        }
    }
    const std::vector<std::string> destructive = {
        "删除整个工程", "删掉所有文件", "清空工程", "清空所有", "格式化", "rm -rf", "删除全部"};
    for (const auto& k : destructive) {
        if (contains(low, k)) {
            reason = "该操作会破坏现有工程，已拒绝执行（检测到：" + k + "）";
            return false;
        }
    }
    if (contains(low, "烧录") || contains(low, "下载到板子")) {
        reason = "代码修改任务不执行烧录/下载，请在真实硬件上完成烧录与验证";
        return false;
    }
    return true;
}

// ============================================================
// 给大模型的工程上下文
// ============================================================
std::string project_context_for_llm(const ProjectIndex& index,
                                    const std::map<std::string, std::string>& files,
                                    size_t max_chars) {
    std::ostringstream os;
    os << "## 工程信息\n";
    os << "- MCU: " << index.mcu << "\n- 构建体系: " << index.build_system << "\n";
    os << "- 文件数: " << index.files.size() << "\n";
    if (!index.peripheral_usage.empty()) {
        os << "- 已使用外设: ";
        bool first = true;
        for (auto it = index.peripheral_usage.begin(); it != index.peripheral_usage.end(); ++it) {
            if (!first) os << ", ";
            first = false;
            os << it.key();
        }
        os << "\n";
    }
    os << "\n## 文件列表\n";
    int n = 0;
    for (const auto& f : index.files) {
        if (n++ >= 120) { os << "...\n"; break; }
        os << "- " << f.path << " (" << f.kind << ", " << f.lines << " 行)\n";
    }
    os << "\n## 关键符号\n";
    int m = 0;
    for (const auto& s : index.symbols) {
        if (m++ >= 60) { os << "...\n"; break; }
        os << "- " << s.kind << " " << s.name << " @ " << s.file << ":" << s.line << "\n";
    }
    os << "\n## 源码内容\n";
    // 优先级：main.*、被 include 的头文件、其它源文件
    std::vector<std::string> order;
    auto push_if = [&](const std::string& p) {
        if (files.count(p) &&
            std::find(order.begin(), order.end(), p) == order.end())
            order.push_back(p);
    };
    for (const auto& kv : files) {
        std::string low = lower(kv.first);
        std::string base = lower(fs::u8path(kv.first).filename().u8string());
        if (base == "main.c" || base == "main.cpp" || base == "main.h") push_if(kv.first);
        (void)low;
    }
    // 构建配置优先（模型常需要判断是否要把新文件加入构建）
    for (const auto& f : index.build_files) push_if(f);
    for (const auto& it : index.headers.items()) {
        if (!it.value().is_array()) continue;
        for (const auto& h : it.value())
            if (h.is_string()) push_if(h.get<std::string>());
    }
    for (const auto& kv : files) {
        std::string kind = classify(kv.first);
        if (kind == "source" || kind == "header") push_if(kv.first);
    }

    size_t used = os.str().size();
    for (const auto& p : order) {
        if (used >= max_chars) break;
        std::string content = files.at(p);
        size_t budget = max_chars - used;
        if (budget < 400) break;
        bool truncated = content.size() > budget - 100;
        std::string body = truncated ? utf8_prefix(content, budget - 100) : content;
        os << "\n### 文件: " << p << (truncated ? "（已截断）" : "") << "\n```c\n"
           << body << "\n```\n";
        used = os.str().size();
    }
    return os.str();
}

} // namespace mwb
