// 本地文件夹读写 API 实现
// 设计要点：
//   1) 浏览 / 读取（list / read）只读放开，用于在 Studio 里挑目录、看文件；
//   2) 所有写操作（write / mkdir / rename / delete）必须带上 root（工作区根目录），
//      目标路径经 weakly_canonical 规范化后必须仍位于 root 之内，防止 ../ 穿越与符号链接逃逸；
//   3) 删除不硬删，移到 <root>/.mwb-trash/ 下，可人工找回；
//   4) 文件在相邻临时目录写完再替换，编辑器使用磁盘版本检测冲突；
//   5) 路径一律按 UTF-8 处理（fs::u8path / path::u8string），中文目录不会乱码。

#include "fsapi.h"
#include "common.h"
#include "periph.h"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <atomic>
#include <mutex>
#include <regex>
#include <cstdlib>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#endif

namespace mwb {
namespace fsapi {

namespace fs = std::filesystem;
using mwb::json;

static constexpr std::uintmax_t kMaxReadBytes  = 4ull * 1024 * 1024;   // 单文件读取上限
static constexpr std::uintmax_t kMaxWriteBytes = 8ull * 1024 * 1024;   // 单文件写入上限
static constexpr size_t         kMaxListItems  = 5000;                 // 单目录列举上限
static std::mutex mutation_mutex;

/* ---------------- 路径工具 ---------------- */

static std::string to_utf8(const fs::path& p) {
    const auto u8 = p.u8string();          // C++17: std::string
    return std::string(u8.begin(), u8.end());
}

static fs::path from_utf8(const std::string& s) { return fs::u8path(s); }

static std::string to_slash(std::string s) {
    std::replace(s.begin(), s.end(), '\\', '/');
    return s;
}

static std::string lower_ascii(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// 规范化后的比较键：Windows 大小写不敏感，分隔符统一为 '/'
static std::string key_of(const fs::path& p) {
    std::string s = to_slash(to_utf8(p));
    while (s.size() > 1 && s.back() == '/') s.pop_back();
#ifdef _WIN32
    s = lower_ascii(s);
#endif
    return s;
}

static bool within_root(const fs::path& root, const fs::path& target) {
    const std::string r = key_of(root);
    const std::string t = key_of(target);
    if (t == r) return true;
    if (t.size() > r.size() && t.compare(0, r.size(), r) == 0) {
        const char sep = t[r.size()];
        return r.back() == '/' || sep == '/';
    }
    return false;
}

// 系统目录禁止写入（防止误操作把系统搞坏）
static bool write_denied(const fs::path& p) {
    std::string s = key_of(p);
    if (s.size() >= 2 && std::isalpha(static_cast<unsigned char>(s[0])) && s[1] == ':')
        s = s.substr(2);                                   // 去掉盘符，如 c:/windows -> /windows
    static const char* denies[] = {
        "/windows", "/program files", "/program files (x86)", "/programdata",
        "/$recycle.bin", "/system volume information", "/recovery", "/perflogs"
    };
    for (const char* d : denies) {
        const std::string ds(d);
        if (s == ds || s.rfind(ds + "/", 0) == 0) return true;
    }
    return false;
}

// Windows 上把路径转成绝对路径并尽量解析符号链接；不存在的尾部按字面拼接
static fs::path normalize_abs(const fs::path& p, std::error_code& ec) {
    fs::path abs = p.is_absolute() ? p : fs::absolute(p, ec);
    if (ec) return {};
    return fs::weakly_canonical(abs, ec);
}

static bool portable_name(const std::string& name) {
    if (name.empty() || name.size() > 240 || name.back() == '.' || name.back() == ' ' ||
        name.find_first_of("<>:\"/\\|?*") != std::string::npos ||
        std::any_of(name.begin(), name.end(), [](unsigned char c) { return c < 32; }))
        return false;
    static const std::regex reserved("^(CON|PRN|AUX|NUL|COM[1-9]|LPT[1-9])(\\..*)?$", std::regex::icase);
    return !std::regex_match(name, reserved);
}

static std::string revision_of(const fs::path& path) {
    std::error_code ec;
    const auto stamp = fs::last_write_time(path, ec);
    return ec ? "" : std::to_string(stamp.time_since_epoch().count()) + "-" +
                     std::to_string(fs::file_size(path, ec));
}

// Reserve a unique sibling directory without touching existing user files.
static fs::path make_stage(const fs::path& parent, std::error_code& ec) {
    static std::atomic<unsigned long> counter{0};
    for (int i = 0; i < 20; ++i) {
        const auto tick = std::chrono::steady_clock::now().time_since_epoch().count();
        auto stage = parent / (".mwb-stage-" + std::to_string(tick) + "-" + std::to_string(++counter));
        if (fs::create_directory(stage, ec)) return stage;
        if (ec && ec != std::errc::file_exists) break;
    }
    return {};
}

static double mtime_of(const fs::path& p) {
    std::error_code ec;
    const auto t = fs::last_write_time(p, ec);
    if (ec) return 0.0;
    const auto sctp = std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        t - fs::file_time_type::clock::now() + std::chrono::system_clock::now());
    return std::chrono::duration<double>(sctp.time_since_epoch()).count();
}

/* ---------------- HTTP 辅助 ---------------- */

static void jres(httplib::Response& res, const json& j, int status = 200) {
    res.status = status;
    res.set_content(j.dump(), "application/json; charset=utf-8");
}

static void fail(httplib::Response& res, const std::string& msg, int status = 400) {
    jres(res, json{{"ok", false}, {"error", msg}}, status);
}

static bool parse_body(const httplib::Request& req, json& out, httplib::Response& res) {
    try {
        out = json::parse(req.body.empty() ? "{}" : req.body);
    } catch (...) {
        fail(res, "请求体不是合法 JSON");
        return false;
    }
    if (!out.is_object()) {
        fail(res, "请求体必须是 JSON 对象");
        return false;
    }
    return true;
}

// 取 root 并解析出规范化的 root 目录（必须已存在且是目录）
static bool take_root(const json& body, fs::path& root, httplib::Response& res) {
    const std::string rs = body.value("root", "");
    if (rs.empty()) { fail(res, "缺少 root（工作区根目录）"); return false; }
    std::error_code ec;
    fs::path r = from_utf8(rs);
    if (!fs::is_directory(r, ec)) { fail(res, "root 不是已存在的目录: " + rs); return false; }
    r = normalize_abs(r, ec);
    if (ec) { fail(res, "无法解析 root: " + ec.message()); return false; }
    root = r;
    return true;
}

// 取目标路径并校验其位于 root 之内
static bool take_target(const json& body, const std::string& field, const fs::path& root,
                        const std::string& root_s, fs::path& target, httplib::Response& res) {
    const std::string ps = body.value(field, "");
    if (ps.empty()) { fail(res, "缺少 " + field); return false; }
    std::error_code ec;
    fs::path t = normalize_abs(from_utf8(ps), ec);
    if (ec) { fail(res, "无法解析路径: " + ec.message()); return false; }
    if (key_of(t) == key_of(root) || !within_root(root, t)) {
        fail(res, "拒绝访问：" + to_utf8(t) + " 不在工作区根目录 " + root_s + " 之内", 403);
        return false;
    }
    for (const auto& part : t.lexically_relative(root)) {
        if (!portable_name(to_utf8(part))) { fail(res, "文件名无效"); return false; }
    }
    target = t;
    return true;
}

// 同一文件系统中替换已写完的文件，避免临时文件名覆盖用户内容。
static bool atomic_write(const fs::path& target, const std::string& content, std::string& err) {
    std::error_code ec;
    const fs::path dir = target.parent_path();
    if (!dir.empty()) {
        fs::create_directories(dir, ec);
        if (ec) { err = "无法创建父目录: " + ec.message(); return false; }
    }
    auto stage = make_stage(dir, ec);
    if (stage.empty()) { err = "无法创建临时目录"; return false; }
    fs::path tmp = stage / "content";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f.write(content.data(), static_cast<std::streamsize>(content.size()));
        f.close();
        if (!f) { err = "写临时文件失败（磁盘满或无权限）"; fs::remove_all(stage, ec); return false; }
    }
    fs::rename(tmp, target, ec);
    if (ec) err = "替换文件失败: " + ec.message();
    std::error_code cleanup;
    fs::remove_all(stage, cleanup);
    return !ec;
}

/* ---------------- 路由 ---------------- */

void register_routes(httplib::Server& svr) {
    svr.Post("/api/fs/project", [](const httplib::Request& req, httplib::Response& res) {
        json body;
        if (!parse_body(req, body, res)) return;
        for (const auto* k : {"root", "name", "template"})
            if (!body.contains(k) || !body[k].is_string()) { fail(res, "请选择工程位置并填写名称和模板"); return; }
        fs::path parent;
        if (!take_root(body, parent, res)) return;
        const auto name = body["name"].get<std::string>();
        const auto kind = body["template"].get<std::string>();
        if (!portable_name(name)) { fail(res, "工程名应为单个有效文件夹名"); return; }
        const fs::path target = parent / from_utf8(name);
        if (write_denied(target)) { fail(res, "请选择可写的用户目录", 403); return; }
        std::map<std::string, std::string> files;
        std::string entry;
        if (kind == "stm32") {
            files = generate_stm32_spl_template(json{{"assigns", json::array({json{{"name","led"},{"pin","PC13"}}})}}).files;
            entry = "Core/Src/main.c";
        } else if (kind == "arduino") {
            // Keep the sketch folder and file names identical, including for non-ASCII project names.
            entry = "Sketch/Sketch.ino";
            files[entry] = "void setup() {\n    pinMode(LED_BUILTIN, OUTPUT);\n}\n\nvoid loop() {\n    digitalWrite(LED_BUILTIN, HIGH);\n    delay(500);\n    digitalWrite(LED_BUILTIN, LOW);\n    delay(500);\n}\n";
            files["README.md"] = "# " + name + "\n\n用 Arduino IDE 打开 Sketch/Sketch.ino，选择开发板和串口后编译、上传。\n";
        } else if (kind != "empty") { fail(res, "未知的工程模板"); return; }
        std::lock_guard<std::mutex> lock(mutation_mutex);
        std::error_code ec;
        // Reserve the new root exclusively. File and directory collisions are never adopted.
        if (!fs::create_directory(target, ec)) {
            if (!ec || ec == std::errc::file_exists) fail(res, "该名称已存在，请更换工程名", 409);
            else fail(res, "创建工程目录失败: " + ec.message());
            return;
        }
        std::vector<fs::path> created, folders;
        for (const auto& file : files) {
            const auto path = target / from_utf8(file.first);
            for (auto p = path.parent_path(); p != target && !fs::exists(p, ec); p = p.parent_path())
                folders.push_back(p);
            fs::create_directories(path.parent_path(), ec);
            std::ofstream out(path, std::ios::binary);
            if (out) created.push_back(path);
            out << file.second;
            out.close();
            if (ec || !out) {
                for (const auto& p : created) fs::remove(p, ec);
                std::sort(folders.begin(), folders.end(), [](const auto& a, const auto& b) { return a.native().size() > b.native().size(); });
                for (const auto& p : folders) fs::remove(p, ec);
                fs::remove(target, ec);
                fail(res, "工程文件写入失败，请检查磁盘可用空间和权限", 500);
                return;
            }
        }
        jres(res, json{{"ok",true},{"path",to_utf8(target)},{"entry",entry},{"files",files.size()}}, 201);
    });
    // 可选的根目录候选：当前项目目录、用户目录、各盘符
    svr.Get("/api/fs/roots", [](const httplib::Request&, httplib::Response& res) {
        json roots = json::array();
        std::error_code ec;
        const fs::path cwd = fs::current_path(ec);
        if (!ec) roots.push_back(json{{"label", "当前项目"}, {"path", to_utf8(cwd)}});
        if (const char* home = std::getenv("USERPROFILE"))
            roots.push_back(json{{"label", "用户目录"}, {"path", std::string(home)}});
#ifdef _WIN32
        char drives[512] = {0};
        const DWORD n = GetLogicalDriveStringsA(sizeof(drives) - 1, drives);
        for (DWORD i = 0; i < n;) {
            const std::string d(drives + i);
            if (!d.empty()) roots.push_back(json{{"label", d.substr(0, 2)}, {"path", d}});
            i += static_cast<DWORD>(d.size()) + 1;
        }
#endif
        jres(res, json{{"ok", true}, {"roots", roots}, {"sep", "/"},
                       {"cwd", ec ? std::string() : to_utf8(cwd)}});
    });

    // 列目录（path 为空时列出盘符）
    svr.Get("/api/fs/list", [](const httplib::Request& req, httplib::Response& res) {
        const std::string ps = req.has_param("path") ? req.get_param_value("path") : "";
        if (ps.empty()) {
            json items = json::array();
#ifdef _WIN32
            char drives[512] = {0};
            const DWORD n = GetLogicalDriveStringsA(sizeof(drives) - 1, drives);
            for (DWORD i = 0; i < n;) {
                const std::string d(drives + i);
                if (!d.empty()) items.push_back(json{{"name", d.substr(0, 2)}, {"path", d},
                                                     {"dir", true}, {"size", 0}, {"mtime", 0.0}});
                i += static_cast<DWORD>(d.size()) + 1;
            }
#else
            items.push_back(json{{"name", "/"}, {"path", "/"}, {"dir", true}, {"size", 0}, {"mtime", 0.0}});
#endif
            jres(res, json{{"ok", true}, {"path", ""}, {"parent", ""}, {"entries", items}});
            return;
        }
        std::error_code ec;
        const fs::path dir = normalize_abs(from_utf8(ps), ec);
        if (!fs::is_directory(dir, ec)) { fail(res, "不是目录: " + ps, 404); return; }
        json items = json::array();
        size_t count = 0;
        bool truncated = false;
        std::error_code it_ec;
        fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, it_ec);
        const fs::directory_iterator end;
        while (it != end) {
            if (count >= kMaxListItems) { truncated = true; break; }
            std::error_code e2;
            const fs::directory_entry& e = *it;
            const bool is_dir = e.is_directory(e2);
            const std::uintmax_t sz = is_dir ? 0 : e.file_size(e2);
            bool link = e.is_symlink(e2);
#ifdef _WIN32
            const auto attrs = GetFileAttributesW(e.path().c_str());
            link = link || (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT));
#endif
            items.push_back(json{{"name", to_utf8(e.path().filename())},
                                 {"path", to_utf8(e.path())},
                                 {"link", link},
                                 {"dir", is_dir},
                                 {"size", sz},
                                 {"mtime", mtime_of(e.path())}});
            ++count;
            it.increment(it_ec);
            if (it_ec) break;
        }
        std::sort(items.begin(), items.end(), [](const json& a, const json& b) {
            const bool da = a.value("dir", false), db = b.value("dir", false);
            if (da != db) return da;
            return a.value("name", std::string()) < b.value("name", std::string());
        });
        const fs::path parent = dir.parent_path();
        jres(res, json{{"ok", true}, {"path", to_utf8(fs::absolute(dir).lexically_normal())},
                       {"parent", parent.empty() ? std::string() : to_utf8(parent)},
                       {"entries", items}, {"truncated", truncated}});
    });

    // 读文件（带大小上限与二进制判定）
    svr.Get("/api/fs/read", [](const httplib::Request& req, httplib::Response& res) {
        if (!req.has_param("path")) { fail(res, "缺少 path"); return; }
        const std::string ps = req.get_param_value("path");
        const fs::path f = from_utf8(ps);
        std::error_code ec;
        if (!fs::is_regular_file(f, ec)) { fail(res, "文件不存在: " + ps, 404); return; }
        const auto revision = revision_of(f);
        const std::uintmax_t sz = fs::file_size(f, ec);
        if (ec) { fail(res, "无法读取文件属性: " + ec.message()); return; }
        const std::uintmax_t want = std::min<std::uintmax_t>(sz, kMaxReadBytes);
        std::string content;
        content.resize(static_cast<size_t>(want));
        {
            std::ifstream in(f, std::ios::binary);
            if (!in) { fail(res, "无法打开文件（可能无读权限）", 403); return; }
            in.read(&content[0], static_cast<std::streamsize>(want));
            content.resize(static_cast<size_t>(in.gcount()));
        }
        const bool binary = content.find('\0') != std::string::npos;
        if (revision != revision_of(f)) { fail(res, "读取期间文件已改变，请重新打开", 409); return; }
        json out{{"ok", true}, {"path", to_utf8(f)}, {"size", sz},
                 {"mtime", mtime_of(f)}, {"revision", revision}, {"binary", binary},
                 {"truncated", sz > kMaxReadBytes}};
        if (!binary) {
            try { (void)json(content).dump(); out["content"] = std::move(content); }
            catch (const json::type_error&) { out["encoding_error"] = true; }
        }
        jres(res, out);
    });

    // 写文件（原子写 + mtime 冲突检测）
    svr.Post("/api/fs/write", [](const httplib::Request& req, httplib::Response& res) {
        json body;
        if (!parse_body(req, body, res)) return;
        fs::path root;
        if (!take_root(body, root, res)) return;
        const std::string root_s = body.value("root", "");
        fs::path target;
        if (!take_target(body, "path", root, root_s, target, res)) return;
        if (!body.contains("content") || !body["content"].is_string()) {
            fail(res, "content 必须是字符串");
            return;
        }
        const std::string content = body["content"].get<std::string>();
        if (content.size() > kMaxWriteBytes) { fail(res, "内容超过 8MB 上限", 413); return; }
        if (write_denied(target)) { fail(res, "拒绝写入系统目录: " + to_utf8(target), 403); return; }

        std::error_code ec;
        std::lock_guard<std::mutex> lock(mutation_mutex);
        const bool exists = fs::exists(target, ec);
        if (exists && (body.value("create_only", false) || !fs::is_regular_file(target, ec))) {
            fail(res, "该路径已存在，请更换名称", 409); return;
        }
        if (body.contains("revision") && (!exists || body["revision"] != revision_of(target))) {
            fail(res, "文件已被外部修改或移除", 409); return;
        }
        // 冲突检测：前端带过来的 mtime 与磁盘不一致说明文件已被别人改过
        if (exists && body.contains("mtime") && body["mtime"].is_number()) {
            const double want = body["mtime"].get<double>();
            const double cur = mtime_of(target);
            if (cur > 0 && want > 0 && std::abs(cur - want) > 1.0) {
                jres(res, json{{"ok", false}, {"conflict", true}, {"mtime", cur},
                               {"path", to_utf8(target)},
                               {"error", "文件已被外部修改，请先重新加载"}}, 409);
                return;
            }
        }
        std::string err;
        if (!atomic_write(target, content, err)) { fail(res, err, 500); return; }
        jres(res, json{{"ok", true}, {"path", to_utf8(target)},
                       {"size", content.size()}, {"mtime", mtime_of(target)},
                       {"revision", revision_of(target)}, {"created", !exists}});
    });

    // 新建目录
    svr.Post("/api/fs/mkdir", [](const httplib::Request& req, httplib::Response& res) {
        std::lock_guard<std::mutex> lock(mutation_mutex);
        json body;
        if (!parse_body(req, body, res)) return;
        fs::path root;
        if (!take_root(body, root, res)) return;
        const std::string root_s = body.value("root", "");
        fs::path target;
        if (!take_target(body, "path", root, root_s, target, res)) return;
        if (write_denied(target)) { fail(res, "拒绝写入系统目录", 403); return; }
        std::error_code ec;
        const bool existed = fs::is_directory(target, ec);
        fs::create_directories(target, ec);
        if (ec) { fail(res, "创建目录失败: " + ec.message(), 500); return; }
        jres(res, json{{"ok", true}, {"path", to_utf8(target)}, {"existed", existed}});
    });

    // 重命名 / 移动（目标必须也在 root 内且不存在）
    svr.Post("/api/fs/rename", [](const httplib::Request& req, httplib::Response& res) {
        std::lock_guard<std::mutex> lock(mutation_mutex);
        json body;
        if (!parse_body(req, body, res)) return;
        fs::path root;
        if (!take_root(body, root, res)) return;
        const std::string root_s = body.value("root", "");
        fs::path from, to;
        if (!take_target(body, "from", root, root_s, from, res)) return;
        if (!take_target(body, "to", root, root_s, to, res)) return;
        if (write_denied(to) || write_denied(from)) { fail(res, "拒绝操作系统目录", 403); return; }
        std::error_code ec;
        if (!fs::exists(from, ec)) { fail(res, "源不存在: " + to_utf8(from), 404); return; }
        if (fs::exists(to, ec)) { fail(res, "目标已存在: " + to_utf8(to), 409); return; }
        fs::create_directories(to.parent_path(), ec);
        ec.clear();
        fs::rename(from, to, ec);
        if (ec) { fail(res, "重命名失败: " + ec.message(), 500); return; }
        jres(res, json{{"ok", true}, {"from", to_utf8(from)}, {"to", to_utf8(to)}});
    });

    // 删除（移到 .mwb-trash，不硬删）
    svr.Post("/api/fs/delete", [](const httplib::Request& req, httplib::Response& res) {
        std::lock_guard<std::mutex> lock(mutation_mutex);
        json body;
        if (!parse_body(req, body, res)) return;
        fs::path root;
        if (!take_root(body, root, res)) return;
        const std::string root_s = body.value("root", "");
        fs::path target;
        if (!take_target(body, "path", root, root_s, target, res)) return;
        if (key_of(target) == key_of(root)) { fail(res, "不能删除工作区根目录本身", 403); return; }
        if (write_denied(target)) { fail(res, "拒绝操作系统目录", 403); return; }
        std::error_code ec;
        if (!fs::exists(target, ec)) { fail(res, "目标不存在: " + to_utf8(target), 404); return; }
        const bool recursive = body.value("recursive", false);
        if (fs::is_directory(target, ec) && !recursive) {
            if (!fs::is_empty(target, ec)) {
                fail(res, "目录非空，需显式 recursive=true 才能删除", 409);
                return;
            }
        }
        const auto trash = normalize_abs(root / ".mwb-trash", ec);
        if (ec || key_of(trash) != key_of(root / ".mwb-trash")) { fail(res, "回收目录无效", 403); return; }
        fs::create_directories(trash, ec);
        const auto stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::system_clock::now().time_since_epoch()).count();
        fs::path dest = trash / from_utf8(std::to_string(stamp) + "_" + to_utf8(target.filename()));
        ec.clear();
        fs::rename(target, dest, ec);
        if (ec) { fail(res, "删除失败: " + ec.message(), 500); return; }
        jres(res, json{{"ok", true}, {"path", to_utf8(target)}, {"trash", to_utf8(dest)}});
    });
}

} // namespace fsapi
} // namespace mwb
