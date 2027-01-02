// ============================================================
// MiniEmbedBuddy 构建引擎实现
//  - 受控进程执行（CreateProcessW + 参数数组 + Job 对象，无 shell）
//  - Arm GNU Toolchain / CubeF1 固件包探测
//  - STM32F103 真实编译 → 链接 → ELF/HEX/BIN/MAP → 资源占用
//  - 编译诊断解析（文件/行号/类型/上下文）
//  - 编译失败 → AI 补丁 → 重新编译（有限轮次）→ 失败回滚
// ============================================================
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#endif
#include "build.h"
#include "llm.h"
#include "arduino_boards.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <thread>
#include <vector>

namespace mwb {

// 选择一个「纯 ASCII 且可写」的临时目录注入给编译器。
// 原因：gcc 的链接器 collect2 处理不了含中文等非 ASCII 字符的临时目录
// （实测项目路径 C++大作业 会被转成 ???? 后报
//  "Cannot create temporary file in ...: No such file or directory"），
// 所以不能直接用项目下的构建目录做 TMP/TEMP。
#ifdef _WIN32
static std::wstring pick_ascii_temp_dir() {
    auto ascii_only = [](const std::wstring& s) {
        for (const wchar_t c : s) if (c > 127) return false;
        return true;
    };
    auto writable = [](const std::wstring& s) {
        if (s.empty()) return false;
        const DWORD attr = GetFileAttributesW(s.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) return false;
        const std::wstring probe = s + L"\\~mwb_tmp_probe.tmp";
        HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        CloseHandle(h);
        DeleteFileW(probe.c_str());
        return true;
    };

    std::vector<std::wstring> cands;
    wchar_t buf[MAX_PATH * 2] = {0};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH * 2);
    if (n > 0 && n < MAX_PATH * 2) cands.push_back(std::wstring(buf, n) + L"\\Temp");
    wchar_t win[MAX_PATH] = {0};
    n = GetWindowsDirectoryW(win, MAX_PATH);
    if (n > 0 && n < MAX_PATH) cands.push_back(std::wstring(win, n) + L"\\Temp");
    for (const wchar_t* key : {L"TEMP", L"TMP"}) {
        wchar_t t[MAX_PATH * 2] = {0};
        n = GetEnvironmentVariableW(key, t, MAX_PATH * 2);
        if (n > 0 && n < MAX_PATH * 2) cands.push_back(std::wstring(t, n));
    }
    for (const auto& c : cands) if (ascii_only(c) && writable(c)) return c;
    for (const auto& c : cands) if (writable(c)) return c;   // 没有纯 ASCII 的再退而求其次
    return std::wstring();
}
#endif


namespace fs = std::filesystem;

// ============================================================
// 基础辅助
// ============================================================
namespace {

long long now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}

std::string upper(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return (char)std::toupper(c); });
    return s;
}

bool ends_with(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() &&
           s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool contains(const std::string& s, const std::string& sub) {
    return s.find(sub) != std::string::npos;
}

std::string replace_all(std::string s, const std::string& from, const std::string& to) {
    if (from.empty()) return s;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

std::string read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return "";
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

bool write_file(const std::string& path, const std::string& content) {
    std::error_code ec;
    fs::path p(path);
    if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f.write(content.data(), (std::streamsize)content.size());
    return f.good();
}

long long file_size(const std::string& path) {
    std::error_code ec;
    auto n = fs::file_size(path, ec);
    return ec ? 0 : (long long)n;
}

bool safe_task_id(const std::string& id) {
    if (id.empty() || id.size() > 64) return false;
    for (char c : id)
        if (!(std::isalnum((unsigned char)c) || c == '_')) return false;
    return true;
}

// 相对路径安全检查：禁止绝对路径、盘符、反斜杠、.. 穿越
bool safe_rel_name(const std::string& name) {
    if (name.empty() || name.size() > 200) return false;
    if (name[0] == '/' || name[0] == '\\') return false;
    if (name.find('\\') != std::string::npos) return false;
    if (name.find(':') != std::string::npos) return false;
    if (name.find("..") != std::string::npos) return false;
    if (name.find("//") != std::string::npos) return false;
    if (name.back() == '/' || name.back() == ' ') return false;
    return true;
}

#ifdef _WIN32
std::wstring widen(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}

std::string narrow(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

// Windows 命令行参数转义（CommandLineToArgvW 规则）
std::wstring quote_arg(const std::wstring& arg) {
    if (arg.empty()) return L"\"\"";
    bool need = arg.find_first_of(L" \t\n\v\"") != std::wstring::npos;
    if (!need) return arg;
    std::wstring out = L"\"";
    for (auto it = arg.begin();; ++it) {
        size_t backslashes = 0;
        while (it != arg.end() && *it == L'\\') { ++it; ++backslashes; }
        if (it == arg.end()) { out.append(backslashes * 2, L'\\'); break; }
        if (*it == L'"') { out.append(backslashes * 2 + 1, L'\\'); out += L'"'; }
        else { out.append(backslashes, L'\\'); out += *it; }
    }
    out += L'"';
    return out;
}
#endif

std::string format_cmd(const std::string& exe, const std::vector<std::string>& args) {
    std::string s = "\"" + exe + "\"";
    for (const auto& a : args) {
        bool need = a.find_first_of(" \t\n\"") != std::string::npos || a.empty();
        s += " ";
        s += need ? ("\"" + a + "\"") : a;
    }
    return s;
}

std::vector<std::string> split_ws(const std::string& line) {
    std::vector<std::string> out;
    std::istringstream iss(line);
    std::string tok;
    while (iss >> tok) out.push_back(tok);
    return out;
}

long long to_number(const std::string& s) {
    try {
        if (s.rfind("0x", 0) == 0 || s.rfind("0X", 0) == 0)
            return std::stoll(s.substr(2), nullptr, 16);
        return std::stoll(s, nullptr, 10);
    } catch (...) { return 0; }
}

} // namespace

// ============================================================
// UTF-8 清洗
// ============================================================
std::string utf8_sanitize(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    size_t i = 0, n = in.size();
    while (i < n) {
        unsigned char c = (unsigned char)in[i];
        if (c < 0x80) { out.push_back((char)c); ++i; continue; }
        size_t len = 0;
        unsigned cp = 0;
        if ((c & 0xE0) == 0xC0) { len = 2; cp = c & 0x1Fu; }
        else if ((c & 0xF0) == 0xE0) { len = 3; cp = c & 0x0Fu; }
        else if ((c & 0xF8) == 0xF0) { len = 4; cp = c & 0x07u; }
        else { out.push_back('?'); ++i; continue; }
        if (i + len > n) { out.push_back('?'); ++i; continue; }
        bool ok = true;
        for (size_t k = 1; k < len; ++k) {
            unsigned char cc = (unsigned char)in[i + k];
            if ((cc & 0xC0) != 0x80) { ok = false; break; }
            cp = (cp << 6) | (cc & 0x3Fu);
        }
        bool overlong = (len == 2 && cp < 0x80) || (len == 3 && cp < 0x800) ||
                        (len == 4 && cp < 0x10000);
        if (!ok || overlong || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
            out.push_back('?');
            ++i;
            continue;
        }
        out.append(in, i, len);
        i += len;
    }
    return out;
}

// ============================================================
// 受控进程执行
// ============================================================
std::string ProcResult::joined() const {
    std::string s = stderr_text;
    if (!stdout_text.empty()) {
        if (!s.empty() && s.back() != '\n') s += "\n";
        s += stdout_text;
    }
    return s;
}

ProcResult run_process(const std::string& exe,
                       const std::vector<std::string>& args,
                       const std::string& workdir,
                       int timeout_ms,
                       size_t max_output_bytes) {
    ProcResult r;
    auto t0 = now_ms();
    if (exe.empty()) { r.error = "可执行文件路径为空"; return r; }

#ifndef _WIN32
    int out_pipe[2] = {-1, -1};
    int err_pipe[2] = {-1, -1};
    if (pipe(out_pipe) != 0 || pipe(err_pipe) != 0) {
        r.error = "创建管道失败";
        if (out_pipe[0] >= 0) { close(out_pipe[0]); close(out_pipe[1]); }
        return r;
    }
    const pid_t pid = fork();
    if (pid < 0) {
        close(out_pipe[0]); close(out_pipe[1]);
        close(err_pipe[0]); close(err_pipe[1]);
        r.error = "无法启动进程: " + exe;
        r.duration_ms = now_ms() - t0;
        return r;
    }
    if (pid == 0) {
        if (!workdir.empty() && chdir(workdir.c_str()) != 0) _exit(127);
        dup2(out_pipe[1], STDOUT_FILENO);
        dup2(err_pipe[1], STDERR_FILENO);
        close(out_pipe[0]); close(out_pipe[1]);
        close(err_pipe[0]); close(err_pipe[1]);
        std::vector<char*> argv;
        argv.push_back(const_cast<char*>(exe.c_str()));
        for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        execvp(exe.c_str(), argv.data());
        _exit(127);
    }
    r.started = true;
    close(out_pipe[1]);
    close(err_pipe[1]);
    fcntl(out_pipe[0], F_SETFL, O_NONBLOCK);
    fcntl(err_pipe[0], F_SETFL, O_NONBLOCK);
    auto drain = [&](int fd, std::string* sink, bool& open) {
        char buf[8192];
        for (;;) {
            const ssize_t n = read(fd, buf, sizeof(buf));
            if (n > 0) {
                if (sink->size() < max_output_bytes) {
                    const size_t take = std::min(static_cast<size_t>(n), max_output_bytes - sink->size());
                    sink->append(buf, take);
                    if (take < static_cast<size_t>(n)) r.truncated = true;
                } else {
                    r.truncated = true;
                }
                continue;
            }
            if (n == 0) { open = false; close(fd); }
            break;
        }
    };
    bool out_open = true, err_open = true;
    const long long deadline = t0 + timeout_ms;
    int status = 0;
    while (out_open || err_open) {
        if (now_ms() >= deadline) {
            r.timed_out = true;
            kill(pid, SIGKILL);
            break;
        }
        pollfd fds[2];
        int nfds = 0;
        if (out_open) { fds[nfds].fd = out_pipe[0]; fds[nfds].events = POLLIN; ++nfds; }
        if (err_open) { fds[nfds].fd = err_pipe[0]; fds[nfds].events = POLLIN; ++nfds; }
        poll(fds, nfds, 50);
        if (out_open) drain(out_pipe[0], &r.stdout_text, out_open);
        if (err_open) drain(err_pipe[0], &r.stderr_text, err_open);
        const pid_t waited = waitpid(pid, &status, WNOHANG);
        if (waited == pid && !out_open && !err_open) break;
    }
    if (out_open) { drain(out_pipe[0], &r.stdout_text, out_open); if (out_open) close(out_pipe[0]); }
    if (err_open) { drain(err_pipe[0], &r.stderr_text, err_open); if (err_open) close(err_pipe[0]); }
    if (waitpid(pid, &status, 0) < 0 && !r.timed_out) {
        r.error = "等待进程结束失败";
    }
    if (WIFEXITED(status)) r.exit_code = WEXITSTATUS(status);
    else if (WIFSIGNALED(status)) r.exit_code = 128 + WTERMSIG(status);
    r.stdout_text = utf8_sanitize(r.stdout_text);
    r.stderr_text = utf8_sanitize(r.stderr_text);
    r.duration_ms = now_ms() - t0;
    if (r.timed_out) r.error = "进程执行超时（" + std::to_string(timeout_ms) + " ms）";
    return r;
#else
    std::wstring wexe = widen(exe);
    std::wstring cmdline = quote_arg(wexe);
    for (const auto& a : args) {
        cmdline += L' ';
        cmdline += quote_arg(widen(a));
    }
    std::wstring wdir = widen(workdir);

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    sa.lpSecurityDescriptor = nullptr;

    HANDLE out_r = nullptr, out_w = nullptr, err_r = nullptr, err_w = nullptr;
    if (!CreatePipe(&out_r, &out_w, &sa, 0)) {
        r.error = "创建 stdout 管道失败 (err=" + std::to_string(GetLastError()) + ")";
        return r;
    }
    if (!CreatePipe(&err_r, &err_w, &sa, 0)) {
        CloseHandle(out_r);
        CloseHandle(out_w);
        r.error = "创建 stderr 管道失败 (err=" + std::to_string(GetLastError()) + ")";
        return r;
    }
    SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(err_r, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.hStdOutput = out_w;
    si.hStdError = err_w;
    si.hStdInput = nullptr;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};

    // 子进程环境：显式注入可用的 TMP/TEMP。
    // 父进程继承来的临时目录可能已失效（例如被回收的沙箱 temp、被清理的临时路径），
    // 此时 gcc 会报 "Cannot create temporary file in ...: No such file or directory"，
    // 与源码无关却让整个构建失败。这里统一把临时目录指到构建目录（保证存在且可写）。
    std::wstring env_block;
    {
        std::wstring tmpdir = pick_ascii_temp_dir();
        if (tmpdir.empty()) {
            // 兜底：实在找不到可用的系统临时目录，就用构建目录（转成绝对路径）
            tmpdir = wdir;
            if (tmpdir.empty()) {
                wchar_t buf[MAX_PATH] = {0};
                const DWORD n = GetCurrentDirectoryW(MAX_PATH, buf);
                if (n > 0 && n < MAX_PATH) tmpdir.assign(buf, n);
            } else {
                std::wstring full(MAX_PATH * 2, L'\0');
                const DWORD n = GetFullPathNameW(tmpdir.c_str(), (DWORD)full.size(), &full[0], nullptr);
                if (n > 0 && n < full.size()) tmpdir.assign(full.c_str(), n);
            }
        }
        auto upper = [](wchar_t c) { return (c >= L'a' && c <= L'z') ? wchar_t(c - 32) : c; };
        auto is_override = [&](const std::wstring& e) {
            static const wchar_t* keys[] = {L"TMP=", L"TEMP=", L"TMPDIR="};
            for (const wchar_t* k : keys) {
                size_t n = 0;
                while (k[n]) ++n;
                if (e.size() < n) continue;
                bool same = true;
                for (size_t i = 0; i < n; ++i)
                    if (upper(e[i]) != upper(k[i])) { same = false; break; }
                if (same) return true;
            }
            return false;
        };
        if (wchar_t* cur = GetEnvironmentStringsW()) {
            for (const wchar_t* p = cur; *p;) {
                std::wstring entry(p);
                p += entry.size() + 1;
                if (is_override(entry)) continue;
                env_block += entry;
                env_block.push_back(L'\0');
            }
            FreeEnvironmentStringsW(cur);
        }
        if (!tmpdir.empty()) {
            env_block += L"TMP=" + tmpdir;  env_block.push_back(L'\0');
            env_block += L"TEMP=" + tmpdir; env_block.push_back(L'\0');
            env_block += L"TMPDIR=" + tmpdir; env_block.push_back(L'\0');
        }
        env_block.push_back(L'\0');   // 环境块以双 null 结尾
    }

    BOOL ok = CreateProcessW(wexe.c_str(),
                             cmdline.empty() ? nullptr : &cmdline[0],
                             nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                             env_block.empty() ? nullptr : &env_block[0],
                             wdir.empty() ? nullptr : &wdir[0],
                             &si, &pi);
    if (!ok) {
        DWORD e = GetLastError();
        CloseHandle(out_r); CloseHandle(out_w);
        CloseHandle(err_r); CloseHandle(err_w);
        r.error = "无法启动进程: " + exe + " (err=" + std::to_string(e) + ")";
        r.duration_ms = now_ms() - t0;
        return r;
    }
    r.started = true;

    // 超时/子进程树清理
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof(li));
        AssignProcessToJobObject(job, pi.hProcess);
    }

    // 父进程不再需要写端，关闭后子进程退出时读端才会 EOF
    CloseHandle(out_w);
    CloseHandle(err_w);

    std::atomic<bool> truncated{false};
    auto reader = [&](HANDLE h, std::string* sink) {
        char buf[8192];
        DWORD got = 0;
        for (;;) {
            BOOL rok = ReadFile(h, buf, (DWORD)sizeof(buf), &got, nullptr);
            if (!rok || got == 0) break;
            if (sink->size() < max_output_bytes) {
                size_t take = std::min((size_t)got, max_output_bytes - sink->size());
                sink->append(buf, take);
                if (take < (size_t)got) truncated = true;
            } else {
                truncated = true;
            }
        }
    };
    std::thread t_out(reader, out_r, &r.stdout_text);
    std::thread t_err(reader, err_r, &r.stderr_text);

    DWORD wait = WaitForSingleObject(pi.hProcess, (DWORD)timeout_ms);
    if (wait == WAIT_TIMEOUT) {
        r.timed_out = true;
        if (job) TerminateJobObject(job, 1);
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 5000);
    }
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    r.exit_code = (int)code;

    // 保证读线程退出
    if (job) { CloseHandle(job); job = nullptr; }
    t_out.join();
    t_err.join();

    CloseHandle(out_r);
    CloseHandle(err_r);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    r.truncated = truncated.load();
    r.stdout_text = utf8_sanitize(r.stdout_text);
    r.stderr_text = utf8_sanitize(r.stderr_text);
    r.duration_ms = now_ms() - t0;
    if (r.timed_out) r.error = "进程执行超时（" + std::to_string(timeout_ms) + " ms）";
    return r;
#endif
}

// ============================================================
// 工具链探测
// ============================================================
namespace {

std::string find_exe_in_dir(const std::string& dir, const std::string& name) {
    if (dir.empty()) return "";
    std::error_code ec;
    fs::path p = fs::path(dir) / name;
    if (fs::exists(p, ec) && !fs::is_directory(p, ec)) return p.generic_string();
    return "";
}

std::string find_on_path(const std::string& name) {
#ifdef _WIN32
    wchar_t buf[4096];
    std::wstring wname = widen(name + ".exe");
    DWORD n = SearchPathW(nullptr, wname.c_str(), nullptr, 4096, buf, nullptr);
    if (n > 0 && n < 4096) return narrow(std::wstring(buf, n));
    // 部分工具没有 .exe 后缀
    n = SearchPathW(nullptr, widen(name).c_str(), nullptr, 4096, buf, nullptr);
    if (n > 0 && n < 4096) return narrow(std::wstring(buf, n));
    return "";
#else
    const char* path = std::getenv("PATH");
    if (!path) return "";
    std::stringstream ss(path);
    std::string dir;
    while (std::getline(ss, dir, ':')) {
        if (dir.empty()) continue;
        fs::path cand = fs::path(dir) / name;
        std::error_code ec;
        if (fs::exists(cand, ec) && !fs::is_directory(cand, ec) && access(cand.c_str(), X_OK) == 0)
            return cand.generic_string();
    }
    return "";
#endif
}

std::string probe_version(const std::string& exe) {
    if (exe.empty()) return "";
    ProcResult pr = run_process(exe, {"--version"}, "", 8000, 8192);
    if (!pr.started) return "";
    std::istringstream iss(pr.stdout_text + pr.stderr_text);
    std::string line;
    if (std::getline(iss, line)) {
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n'))
            line.pop_back();
        return line;
    }
    return "";
}

std::vector<std::string> arm_dir_candidates() {
    std::vector<std::string> v;
    for (const char* env : {"MINIBUDDY_ARM_TOOLCHAIN", "ARM_GNU_TOOLCHAIN", "ARM_TOOLCHAIN_PATH"}) {
        if (const char* e = std::getenv(env))
            if (*e) v.push_back(e);
    }
    const std::vector<std::string> bases = {
        "C:/ST", "C:/Program Files/STMicroelectronics",
        "C:/Program Files (x86)/STMicroelectronics",
        "C:/Program Files (x86)/GNU Arm Embedded Toolchain",
        "C:/Program Files/GNU Arm Embedded Toolchain"
    };
    for (const auto& b : bases) {
        std::error_code ec;
        if (!fs::is_directory(b, ec)) continue;
        for (fs::directory_iterator it(b, ec), end; it != end && !ec; it.increment(ec)) {
            std::string name = it->path().filename().string();
            if (name.rfind("STM32CubeCLT", 0) == 0) {
                fs::path bin = it->path() / "GNU-tools-for-STM32" / "bin";
                if (fs::exists(bin / "arm-none-eabi-gcc.exe", ec))
                    v.push_back(bin.generic_string());
            } else if (name.rfind("GNU Arm Embedded Toolchain", 0) == 0 ||
                       name.rfind("arm-gnu-toolchain", 0) == 0) {
                fs::path bin = it->path() / "bin";
                if (fs::exists(bin / "arm-none-eabi-gcc.exe", ec))
                    v.push_back(bin.generic_string());
                else if (fs::exists(it->path() / "arm-none-eabi-gcc.exe", ec))
                    v.push_back(it->path().generic_string());
            }
        }
    }
    return v;
}

std::string find_side_exe(const std::string& gcc, const std::string& name) {
#ifdef _WIN32
    fs::path cand = fs::path(gcc).parent_path() / (name + ".exe");
#else
    fs::path cand = fs::path(gcc).parent_path() / name;
#endif
    std::error_code ec;
    if (fs::exists(cand, ec)) return cand.generic_string();
    return find_on_path(name);
}

} // namespace

json Toolchain::to_json() const {
    return json{
        {"dir", dir},
        {"arm_gcc", arm_gcc},
        {"arm_objcopy", arm_objcopy},
        {"arm_size", arm_size},
        {"arm_version", arm_version},
        {"arm_available", arm_ok()},
        {"host_cc", host_cc},
        {"host_available", host_ok()},
        {"cmake", cmake},
        {"make", make},
        {"ninja", ninja},
        {"pio", pio},
        {"arduino_cli", arduino_cli}
    };
}

Toolchain detect_toolchain(const std::string& override_dir) {
    Toolchain tc;
    std::vector<std::string> dirs;
    if (!override_dir.empty()) {
        dirs.push_back(override_dir);
    } else {
        dirs = arm_dir_candidates();
        dirs.push_back("");   // PATH 查找
    }
    for (const auto& d : dirs) {
        std::string gcc = d.empty() ? find_on_path("arm-none-eabi-gcc")
                                    : find_exe_in_dir(d,
#ifdef _WIN32
                                                      "arm-none-eabi-gcc.exe"
#else
                                                      "arm-none-eabi-gcc"
#endif
                                      );
        if (gcc.empty()) continue;
        tc.dir = d;
        tc.arm_gcc = gcc;
        tc.arm_objcopy = find_side_exe(gcc, "arm-none-eabi-objcopy");
        tc.arm_size = find_side_exe(gcc, "arm-none-eabi-size");
        tc.arm_nm = find_side_exe(gcc, "arm-none-eabi-nm");
        tc.arm_version = probe_version(gcc);
        break;
    }
    for (const char* name : {"g++", "gcc", "clang++", "clang"}) {
        std::string p = find_on_path(name);
        if (!p.empty()) { tc.host_cc = p; break; }
    }
    tc.cmake = find_on_path("cmake");
    tc.ninja = find_on_path("ninja");
    for (const char* name : {"mingw32-make", "make"}) {
        std::string p = find_on_path(name);
        if (!p.empty()) { tc.make = p; break; }
    }
    tc.pio = find_on_path("pio");
    tc.arduino_cli = find_on_path("arduino-cli");
    return tc;
}

// ============================================================
// STM32 固件包（CubeF1）探测
// ============================================================
namespace {

struct DeviceInfo {
    std::string define_name;   // STM32F103xB
    std::string startup_file;  // startup_stm32f103xb.s
    std::string linker_file;   // STM32F103XB_FLASH.ld
};

DeviceInfo device_info(const std::string& mcu) {
    std::string u = upper(mcu);
    char density = '8';
    // 形如 STM32F103C8T6 / STM32F103RBT6
    size_t p = u.find("F103");
    if (p != std::string::npos && u.size() > p + 6) {
        std::string tail = u.substr(p + 4);
        if (tail.size() >= 2) density = tail[1];
    } else if (u.find("F107") != std::string::npos) {
        density = 'B';
    }
    std::string tag;   // xB / xC / xE
    if (density == '6' || density == '8' || density == 'B') tag = "xB";
    else if (density == 'C' || density == 'D') tag = "xC";
    else if (density == 'E' || density == 'F' || density == 'G') tag = "xE";
    else tag = "xB";

    DeviceInfo di;
    std::string fam = (u.find("F107") != std::string::npos) ? "107" : "103";
    di.define_name = "STM32F" + fam + tag;
    std::string lowtag = lower(tag);   // xB -> xb
    di.startup_file = "startup_stm32f" + fam + lowtag + ".s";
    std::string up = "STM32F" + fam + tag;
    if (tag == "xB") up = "STM32F" + fam + "XB";
    if (tag == "xC") up = "STM32F" + fam + "XC";
    if (tag == "xE") up = "STM32F" + fam + "XE";
    di.linker_file = up + "_FLASH.ld";
    return di;
}

void inspect_package(const std::string& root, const DeviceInfo& di, FirmwarePackage& fw) {
    std::error_code ec;
    if (!fs::is_directory(root, ec)) return;
    fw.root = fs::absolute(root, ec).generic_string();
    if (ec) fw.root = root;

    fs::path hal = fs::path(root) / "Drivers" / "STM32F1xx_HAL_Driver";
    fs::path cmsis = fs::path(root) / "Drivers" / "CMSIS" / "Include";
    fs::path device = fs::path(root) / "Drivers" / "CMSIS" / "Device" / "ST" / "STM32F1xx";
    std::error_code e2;
    if (fs::is_directory(hal / "Inc", e2)) fw.hal_inc = (hal / "Inc").generic_string();
    if (fs::is_directory(hal / "Src", e2)) fw.hal_src = (hal / "Src").generic_string();
    if (fs::is_directory(cmsis, e2)) fw.cmsis_inc = cmsis.generic_string();
    if (fs::is_directory(device / "Include", e2)) fw.device_inc = (device / "Include").generic_string();

    fs::path tpl = device / "Source" / "Templates";
    fs::path startup = tpl / "gcc" / di.startup_file;
    if (fs::exists(startup, e2)) fw.startup = startup.generic_string();
    fs::path sys = tpl / "system_stm32f1xx.c";
    if (fs::exists(sys, e2)) fw.system_src = sys.generic_string();
    fs::path conf = hal / "Inc" / "stm32f1xx_hal_conf_template.h";
    if (fs::exists(conf, e2)) fw.hal_conf = conf.generic_string();

    // 链接脚本在 gcc/linker/ 下（不同版本位置略有差异，递归查找）
    if (fw.linker.empty()) {
        for (fs::recursive_directory_iterator it(tpl / "gcc", e2), end; it != end && !e2; it.increment(e2)) {
            if (it->path().filename().string() == di.linker_file &&
                !fs::is_directory(it->path(), e2)) {
                fw.linker = it->path().generic_string();
                break;
            }
        }
    }
    fw.device_define = di.define_name;

    fw.missing.clear();
    if (fw.hal_inc.empty()) fw.missing.push_back("HAL 驱动头文件目录 Drivers/STM32F1xx_HAL_Driver/Inc");
    if (fw.hal_src.empty()) fw.missing.push_back("HAL 驱动源码目录 Drivers/STM32F1xx_HAL_Driver/Src");
    if (fw.cmsis_inc.empty()) fw.missing.push_back("CMSIS 头文件目录 Drivers/CMSIS/Include");
    if (fw.device_inc.empty()) fw.missing.push_back("CMSIS 设备头文件目录 Drivers/CMSIS/Device/ST/STM32F1xx/Include");
    if (fw.startup.empty()) fw.missing.push_back("启动文件 " + di.startup_file);
    if (fw.linker.empty()) fw.missing.push_back("链接脚本 " + di.linker_file);
    if (fw.system_src.empty()) fw.missing.push_back("系统初始化文件 system_stm32f1xx.c");
    if (fw.hal_conf.empty()) fw.missing.push_back("HAL 配置文件模板 stm32f1xx_hal_conf_template.h");
}

std::vector<std::string> cubefw_roots(const std::string& override_path) {
    std::vector<std::string> roots;
    if (!override_path.empty()) { roots.push_back(override_path); return roots; }
    if (const char* e = std::getenv("MINIBUDDY_CUBE_FW_F1"))
        if (*e) roots.push_back(e);
    std::error_code ec;
    if (fs::is_directory("data/hal/f1", ec))
        roots.push_back(fs::absolute("data/hal/f1", ec).generic_string());

    std::vector<std::string> repos;
    if (const char* home = std::getenv("USERPROFILE")) {
        repos.push_back(std::string(home) + "/STM32Cube/Repository");
    }
    repos.push_back("C:/Users/Public/STM32Cube/Repository");
    for (const auto& repo : repos) {
        if (!fs::is_directory(repo, ec)) continue;
        std::vector<std::string> found;
        for (fs::directory_iterator it(repo, ec), end; it != end && !ec; it.increment(ec)) {
            std::string name = it->path().filename().string();
            if (name.rfind("STM32Cube_FW_F1_", 0) == 0 && fs::is_directory(it->path(), ec))
                found.push_back(it->path().generic_string());
        }
        std::sort(found.begin(), found.end(), std::greater<std::string>());
        for (auto& f : found) roots.push_back(f);
    }
    return roots;
}

} // namespace

json FirmwarePackage::to_json() const {
    return json{
        {"root", root},
        {"hal_inc", hal_inc},
        {"hal_src", hal_src},
        {"cmsis_inc", cmsis_inc},
        {"device_inc", device_inc},
        {"startup", startup},
        {"linker", linker},
        {"system_src", system_src},
        {"hal_conf", hal_conf},
        {"device_define", device_define},
        {"valid", valid()},
        {"missing", missing}
    };
}

FirmwarePackage find_cubef1(const std::string& mcu, const std::string& override_path) {
    FirmwarePackage fw;
    DeviceInfo di = device_info(mcu);
    std::vector<std::string> best_missing;
    for (const auto& root : cubefw_roots(override_path)) {
        inspect_package(root, di, fw);
        if (fw.valid()) return fw;
        if (best_missing.empty() && !fw.missing.empty()) best_missing = fw.missing;
        fw = FirmwarePackage();
    }
    fw.device_define = di.define_name;
    fw.missing = best_missing;
    if (fw.missing.empty())
        fw.missing.push_back("STM32CubeF1 固件包（需要 HAL 驱动、CMSIS、启动文件与链接脚本）");
    return fw;
}

// ============================================================
// 诊断解析
// ============================================================
json Diagnostic::to_json() const {
    return json{
        {"file", file}, {"line", line}, {"col", col},
        {"severity", severity}, {"message", message},
        {"context", context}, {"raw", utf8_prefix(raw, 500)}
    };
}

namespace {

std::string normalize_diag_file(std::string file, const std::string& src_dir) {
    std::replace(file.begin(), file.end(), '\\', '/');
    std::string base = src_dir;
    std::replace(base.begin(), base.end(), '\\', '/');
    if (!base.empty()) {
        if (!ends_with(base, "/")) base += "/";
        if (file.size() > base.size() &&
            lower(file.substr(0, base.size())) == lower(base)) {
            file = file.substr(base.size());
        }
    }
    while (file.rfind("./", 0) == 0) file = file.substr(2);
    return file;
}

std::string code_context(const std::string& src_dir, const std::string& file, int line, int col) {
    if (file.empty() || line <= 0) return "";
    std::vector<std::string> cands;
    if (!src_dir.empty()) cands.push_back((fs::path(src_dir) / file).string());
    cands.push_back(file);
    cands.push_back((fs::path(src_dir) / fs::path(file).filename()).string());
    std::string content;
    for (auto& c : cands) {
        content = read_file(c);
        if (!content.empty()) break;
    }
    if (content.empty()) return "";
    std::vector<std::string> lines;
    std::istringstream iss(content);
    std::string ln;
    while (std::getline(iss, ln)) {
        if (!ln.empty() && ln.back() == '\r') ln.pop_back();
        lines.push_back(ln);
    }
    if (lines.empty()) return "";
    int from = std::max(1, line - 3);
    int to = std::min((int)lines.size(), line + 2);
    std::ostringstream os;
    for (int i = from; i <= to; ++i) {
        os << (i == line ? "> " : "  ") << i << " | " << lines[(size_t)i - 1] << "\n";
        if (col > 0 && i == line && col < 400) {
            os << "    | " << std::string((size_t)(col - 1), ' ') << "^\n";
        }
    }
    std::string out = os.str();
    if (out.size() > 700) out = utf8_prefix(out, 700) + "\n...";
    return out;
}

} // namespace

std::vector<Diagnostic> parse_diagnostics(const std::string& log,
                                          const std::string& src_dir) {
    std::vector<Diagnostic> out;
    std::set<std::string> seen;
    // 形如：C:/x/src/main.c:12:5: error: 'x' undeclared
    static const std::regex re(
        R"(^(.+?):(\d+):(?:(\d+):)?\s*(fatal error|error|warning|note)\s*:\s*(.+)$)",
        std::regex::icase);
    // Linker diagnostics may identify an archive/section instead of a source
    // line, or put the severity on the next line. Preserve their severity.
    static const std::regex unlocated(
        R"(^\s*(?:(.+?):\s*)?(fatal error|error|warning|note)\s*:\s*(.+)$)",
        std::regex::icase);

    std::istringstream iss(log);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::smatch m;
        if (std::regex_match(line, m, re)) {
            Diagnostic d;
            d.file = normalize_diag_file(m[1].str(), src_dir);
            d.line = (int)to_number(m[2].str());
            d.col = m[3].matched ? (int)to_number(m[3].str()) : 0;
            std::string sev = lower(m[4].str());
            if (sev == "fatal error") d.severity = "fatal";
            else if (sev == "warning") d.severity = "warning";
            else if (sev == "note") d.severity = "note";
            else d.severity = "error";
            d.message = m[5].str();
            d.raw = line;
            std::string key = d.file + ":" + std::to_string(d.line) + ":" + d.severity + ":" + d.message;
            if (!seen.insert(key).second) continue;
            d.context = code_context(src_dir, d.file, d.line, d.col);
            out.push_back(std::move(d));
            continue;
        }
        if (std::regex_match(line, m, unlocated)) {
            Diagnostic d;
            const auto sev = lower(m[2].str());
            d.severity = sev == "fatal error" ? "fatal" : sev;
            d.message = m[3].str();
            d.raw = line;
            if (seen.insert("unlocated:" + line).second) out.push_back(std::move(d));
            continue;
        }
        std::string low = lower(line);
        bool linkish = !contains(low, "fatal error") &&
                       (contains(low, "undefined reference") ||
                        contains(low, "ld.exe:") || contains(low, "ld returned") ||
                        contains(low, "collect2") ||
                        (contains(low, "region") && contains(low, "overflowed")) ||
                        contains(low, "cannot find") ||
                        contains(low, "cannot open linker script") ||
                        contains(low, "cannot open map file") ||
                        contains(low, "no such file or directory") ||
                        contains(low, "multiple definition"));
        if (linkish && !line.empty()) {
            Diagnostic d;
            d.severity = "linker";
            d.message = line;
            d.raw = line;
            std::string key = "link:" + line;
            if (seen.insert(key).second) out.push_back(std::move(d));
        }
    }
    // 工程内文件的错误优先（编译器有时先报 HAL/CMSIS 头文件里的连带错误，
    // 修复时应优先看用户源码）
    std::stable_sort(out.begin(), out.end(), [](const Diagnostic& a, const Diagnostic& b) {
        auto rank = [](const Diagnostic& d) {
            if (d.file.empty()) return d.severity == "linker" ? 1 : 2;
            std::string f = d.file;
            std::replace(f.begin(), f.end(), '\\', '/');
            bool absolute = f.size() > 1 && f[1] == ':';
            return absolute ? 2 : 0;
        };
        return rank(a) < rank(b);
    });
    return out;
}

// ============================================================
// 验证等级
// ============================================================
const char* verify_level_key(VerifyLevel level) {
    switch (level) {
        case VerifyLevel::syntax: return "syntax";
        case VerifyLevel::compiled: return "compiled";
        case VerifyLevel::linked: return "linked";
        case VerifyLevel::artifacts: return "artifacts";
        default: return "none";
    }
}

const char* verify_level_label(VerifyLevel level) {
    switch (level) {
        case VerifyLevel::syntax: return "仅语法检查（未真实编译）";
        case VerifyLevel::compiled: return "目标平台编译通过（未链接）";
        case VerifyLevel::linked: return "真实构建 + 链接通过（未生成 Hex/Bin）";
        case VerifyLevel::artifacts: return "真实构建 + 链接 + 产物生成";
        default: return "未验证";
    }
}

// ============================================================
// 结果序列化
// ============================================================
json BuildAttempt::to_json() const {
    return json{
        {"index", index}, {"action", action}, {"ok", ok},
        {"exit_code", exit_code}, {"errors", errors}, {"warnings", warnings},
        {"duration_ms", duration_ms}, {"note", note}
    };
}

json BuildResult::to_json() const {
    json ladder = json::array();
    auto item = [](const char* key, const char* label, bool done, const char* note) {
        return json{{"key", key}, {"label", label}, {"done", done}, {"note", note}};
    };
    bool linked = level >= VerifyLevel::linked;
    bool arts = level >= VerifyLevel::artifacts;
    ladder.push_back(item("syntax", "语法检查", level >= VerifyLevel::syntax,
                          level >= VerifyLevel::syntax ? "" : "未通过"));
    ladder.push_back(item("compile", "目标平台编译",
                          real_build && level >= VerifyLevel::compiled,
                          real_build ? (level >= VerifyLevel::compiled ? "" : "真实编译未通过")
                                     : "未执行真实交叉编译"));
    ladder.push_back(item("link", "链接", linked,
                          linked ? "" : (real_build ? "未完成链接" : "未执行")));
    ladder.push_back(item("artifacts", "产物生成（ELF/HEX/BIN/MAP）", arts,
                          arts ? "" : "未生成"));
    ladder.push_back(item("flash", "烧录到芯片", false, "本工具不执行烧录"));
    ladder.push_back(item("hardware", "真机运行验证", false, "需要在真实硬件上验证"));

    json j;
    j["success"] = ok;
    j["real_build"] = real_build;
    j["degraded"] = degraded;
    j["level"] = verify_level_key(level);
    j["level_label"] = verify_level_label(level);
    std::string mode = ok && real_build ? "real"
                     : (level >= VerifyLevel::syntax ? "syntax" : "unavailable");
    j["mode"] = mode;
    j["strategy"] = strategy;
    j["compiler"] = compiler;
    j["target"] = target;
    j["attempts"] = attempts;
    j["fix_rounds"] = fix_rounds;
    j["errors"] = errors;
    j["warnings"] = warnings;
    j["verification"] = {{"level", verify_level_key(level)},
                         {"label", verify_level_label(level)},
                         {"ladder", ladder}};
    json ats = json::array();
    for (auto& a : attempt_log) ats.push_back(a.to_json());
    j["attempt_log"] = ats;
    json ds = json::array();
    for (auto& d : diagnostics) ds.push_back(d.to_json());
    j["diagnostics"] = ds;
    j["artifacts"] = artifacts;
    j["flash"] = flash;
    j["ram"] = ram;
    j["error"] = error;
    j["missing"] = missing;
    j["rolled_back"] = rolled_back;
    j["workdir"] = workdir;
    j["log_path"] = log_path;
    j["report_json"] = report_json;
    j["report_md"] = report_md;
    j["duration_ms"] = duration_ms;
    j["log_tail"] = utf8_prefix(log.size() > 4000 ? log.substr(log.size() - 4000) : log, 4000);
    return j;
}

static std::string fmt_pct(long long used, long long limit) {
    if (limit <= 0) return "-";
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1f%%", used * 100.0 / (double)limit);
    return buf;
}

std::string BuildResult::markdown() const {
    std::ostringstream md;
    md << "# 构建验证报告\n\n";
    md << "- 目标平台：" << target << "\n";
    md << "- 构建策略：" << (strategy.empty() ? "-" : strategy) << "\n";
    md << "- 编译器：" << (compiler.empty() ? "无" : compiler) << "\n";
    md << "- 构建尝试：" << attempts << " 次，其中 AI 修复 " << fix_rounds << " 轮\n";
    md << "- 结论：" << (ok ? "通过" : "未通过") << "（" << verify_level_label(level) << "）\n";
    if (!error.empty()) md << "- 失败原因：" << error << "\n";
    if (rolled_back) md << "- 说明：AI 修复未能通过验证，已回滚到编译前源码快照\n";
    md << "\n## 验证清单\n\n| 检查项 | 结果 | 说明 |\n|---|---|---|\n";
    md << "| 语法检查 | " << (level >= VerifyLevel::syntax ? "通过" : "未通过") << " | |\n";
    md << "| 目标平台编译 | " << (real_build && level >= VerifyLevel::compiled ? "通过" : "未执行/未通过") << " | 真实交叉编译 |\n";
    md << "| 链接 | " << (level >= VerifyLevel::linked ? "通过" : "未执行/未通过") << " | 使用启动文件与链接脚本 |\n";
    md << "| 产物生成 | " << (level >= VerifyLevel::artifacts ? "通过" : "未生成") << " | ELF/HEX/BIN/MAP |\n";
    md << "| 烧录 | 未执行 | 本工具不执行烧录，不声称已烧录 |\n";
    md << "| 真机验证 | 未执行 | 需在真实硬件上运行验证 |\n";

    if (!artifacts.empty()) {
        md << "\n## 构建产物\n\n| 文件 | 大小 |\n|---|---|\n";
        for (auto& a : artifacts)
            md << "| " << a.value("name", "") << " | " << a.value("size", 0LL) << " 字节 |\n";
    }
    if (!flash.is_null() && flash.contains("used")) {
        md << "\n## 资源占用\n\n| 区域 | 已用 | 容量 | 占比 |\n|---|---|---|---|\n";
        md << "| Flash | " << flash.value("used", 0LL) << " B | " << flash.value("limit", 0LL)
           << " B | " << fmt_pct(flash.value("used", 0LL), flash.value("limit", 0LL)) << " |\n";
        md << "| RAM | " << ram.value("used", 0LL) << " B | " << ram.value("limit", 0LL)
           << " B | " << fmt_pct(ram.value("used", 0LL), ram.value("limit", 0LL)) << " |\n";
        md << "\n> 资源占用取自 ELF 段大小，容量为该型号的参考值。\n";
    }
    if (!attempt_log.empty()) {
        md << "\n## 构建与修复过程\n\n| 轮次 | 动作 | 结果 | 错误 | 耗时(ms) | 说明 |\n|---|---|---|---|---|---|\n";
        for (auto& a : attempt_log)
            md << "| " << a.index << " | " << a.action << " | " << (a.ok ? "通过" : "失败")
               << " | " << a.errors << " | " << a.duration_ms << " | " << a.note << " |\n";
    }
    if (!diagnostics.empty()) {
        md << "\n## 诊断信息\n\n";
        int shown = 0;
        for (auto& d : diagnostics) {
            if (shown++ >= 25) { md << "\n（其余 " << (int)diagnostics.size() - 25 << " 条见构建日志）\n"; break; }
            md << "- [" << d.severity << "] ";
            if (!d.file.empty()) md << d.file << ":" << d.line << " ";
            md << d.message << "\n";
        }
    }
    if (!log.empty()) {
        std::string tail = log.size() > 6000 ? log.substr(log.size() - 6000) : log;
        md << "\n## 构建日志（尾部）\n\n```\n" << tail << "\n```\n";
    }
    return md.str();
}

// ============================================================
// 源码补丁
// ============================================================
namespace {

struct Patch {
    std::string file;
    std::string find;
    std::string replace;
    size_t pos = std::string::npos;
};

bool apply_patches(SourceFiles& files, const json& patches, std::string& summary, std::string& err) {
    if (!patches.is_array() || patches.empty() || patches.size()>32) { err = "补丁列表需为1至32项"; return false; }
    std::vector<Patch> ps;
    for (const auto& p : patches) {
        if (!p.is_object()) { err = "补丁格式错误（非对象）"; return false; }
        Patch q;
        if (!p.contains("file") || !p["file"].is_string() || !p.contains("find") ||
            !p["find"].is_string() || !p.contains("replace") || !p["replace"].is_string()) {
            err="补丁file/find/replace必须为字符串"; return false;
        }
        q.file = p["file"].get<std::string>();
        q.find = p["find"].get<std::string>();
        q.replace = p.contains("replace") && p["replace"].is_string()
                        ? p["replace"].get<std::string>() : "";
        if (!safe_rel_name(q.file) || q.find.empty()) { err = "补丁缺少有效file/find字段"; return false; }
        if (q.find==q.replace) continue;
        if (q.replace.size()>128*1024) {err="单个替换片段过大"; return false;}
        auto it = files.find(q.file);
        if (it == files.end()) { err = "补丁指向不存在的文件: " + q.file; return false; }
        q.pos = it->second.find(q.find);
        if (q.pos == std::string::npos) {
            err = "补丁片段在 " + q.file + " 中未找到（大模型复述的代码与实际不一致）";
            return false;
        }
        const bool all=p.contains("replace_all") && p["replace_all"].is_boolean() && p["replace_all"].get<bool>();
        if (!all && it->second.find(q.find, q.pos + 1) != std::string::npos) {
            err = "补丁片段在 " + q.file + " 中不唯一，拒绝应用";
            return false;
        }
        do {
            ps.push_back(q);
            if (ps.size()>128) {err="替换位置过多，请拆分修复"; return false;}
            if (!all) break;
            q.pos=it->second.find(q.find,q.pos+q.find.size());
        } while (q.pos!=std::string::npos);
    }
    if (ps.empty()) {err="补丁没有实际修改"; return false;}
    // All offsets refer to the same snapshot. Apply later offsets first so that
    // a length-changing edit cannot invalidate the positions of earlier edits.
    std::sort(ps.begin(),ps.end(),[](const Patch& a,const Patch& b) {
        return a.file==b.file ? a.pos>b.pos : a.file<b.file;
    });
    for (size_t i=1;i<ps.size();++i) {
        if (ps[i].file==ps[i-1].file && ps[i].pos+ps[i].find.size()>ps[i-1].pos) {
            err="同一文件补丁范围重叠，整批拒绝"; return false;
        }
    }
    auto candidate=files;
    std::ostringstream sum;
    for (auto& q : ps) {
        candidate[q.file].replace(q.pos, q.find.size(), q.replace);
        sum << q.file << "(-" << q.find.size() << "/+" << q.replace.size() << ") ";
    }
    files=std::move(candidate);
    summary = "应用补丁 " + std::to_string(ps.size()) + " 处：" + sum.str();
    return true;
}

bool source_like(const std::string& name) {
    return ends_with(name, ".c") || ends_with(name, ".h") ||
           ends_with(name, ".cpp") || ends_with(name, ".ino");
}

} // namespace

thread_local std::string g_repair_context;

bool llm_repair(SourceFiles& files, const std::vector<Diagnostic>& diags,
                int round, std::string& summary) {
    if (!LlmClient::enabled()) {
        summary = "大模型未启用，跳过自动修复";
        if (!g_repair_context.empty())
            summary += "；本次已召回相关排错经验，详见任务 recall_repair.json";
        return false;
    }
    if (diags.empty()) {
        summary = "没有可修复的诊断信息";
        return false;
    }

    // 1. 构造文件快照（控制体积，避免超长请求）
    json fj = json::object();
    size_t budget = 64000;
    std::vector<std::string> ordered;
    for (const auto& d : diags) if (files.count(d.file) &&
        std::find(ordered.begin(),ordered.end(),d.file)==ordered.end()) ordered.push_back(d.file);
    for (const auto& f : files) if (ends_with(f.first,".h") &&
        std::find(ordered.begin(),ordered.end(),f.first)==ordered.end()) ordered.push_back(f.first);
    for (const auto& f : files) if (std::find(ordered.begin(),ordered.end(),f.first)==ordered.end()) ordered.push_back(f.first);
    for (const auto& name : ordered) {
        const auto& content=files.at(name);
        if (!source_like(name)) continue;
        if (content.size()>budget) continue;
        fj[name] = content;
        budget -= content.size();
    }
    json dj = json::array();
    for (const auto& d : diags) dj.push_back(d.to_json());

    std::string info = "第 " + std::to_string(round) + " 轮自动修复（STM32 交叉编译失败）";
    if (!g_repair_context.empty())
        info += "\n相关历史排错经验：\n" + g_repair_context;
    auto resp = LlmClient::repair_build(fj, dj, info);
    std::string analysis;
    if (resp) {
        analysis = resp->contains("analysis") && (*resp)["analysis"].is_string()
            ? (*resp)["analysis"].get<std::string>() : "";
        if (resp->contains("patches")) {
            std::string err;
            if (apply_patches(files, (*resp)["patches"], summary, err)) {
                if (!analysis.empty()) summary = analysis + "；" + summary;
                return true;
            }
            summary = "补丁不可用：" + err;
        }
    }
    auto account_blocked=[]() {
        const auto error=LlmClient::last_error();
        const int status=error.value("http_status",0);
        return status==401 || status==402 || status==403 || error.value("kind","")=="disabled";
    };
    if(!resp && account_blocked()) {
        summary=LlmClient::last_error().value("message","模型账户不可用");
        return false;
    }

    // 2. 回退：整文件重写（沿用既有 fix_code 能力，保证鲁棒性）
    std::map<std::string, std::string> err_by_file;
    std::ostringstream all_err;
    for (const auto& d : diags) {
        std::string msg = d.severity + ": " + d.message;
        all_err << (d.file.empty() ? "(linker)" : d.file) << ":" << d.line << " " << msg << "\n";
        if (!d.file.empty()) err_by_file[d.file] += msg + "\n";
    }
    bool any = false;
    std::ostringstream done;
    json public_headers=json::object();
    size_t header_budget=24000;
    for(const auto& file:files) if((ends_with(file.first,".h") || ends_with(file.first,".hpp")) && file.second.size()<=header_budget) {
        public_headers[file.first]=file.second; header_budget-=file.second.size();
    }
    const auto interfaces="\n\n工程公共头文件（只读上下文，保持现有函数签名及SPL/HAL框架）：\n"+public_headers.dump(2);
    for (auto& [name, errs] : err_by_file) {
        auto it = files.find(name);
        if (it == files.end() || !source_like(name)) continue;
        auto fixed = LlmClient::fix_code(it->second, errs+interfaces);
        if(!fixed && account_blocked()) {summary=LlmClient::last_error().value("message","模型账户不可用");return false;}
        if (fixed && !fixed->empty() && *fixed != it->second) {
            it->second = *fixed;
            done << name << " ";
            any = true;
        }
    }
    if (!any) {
        // 再退一步：以 main 文件为对象整体重写
        for (auto& [name, content] : files) {
            if (!(ends_with(name, "main.c") || ends_with(name, "main.ino"))) continue;
            auto fixed = LlmClient::fix_code(content, all_err.str());
            if (fixed && !fixed->empty() && *fixed != content) {
                content = *fixed;
                done << name << " ";
                any = true;
            }
            break;
        }
    }
    if (any) {
        summary = (analysis.empty() ? "整体重写修复" : analysis + "；整体重写修复") + "：" + done.str();
        return true;
    }
    if (summary.empty()) summary = "大模型未给出可应用的修复";
    return false;
}

// ============================================================
// 构建引擎
// ============================================================
namespace {

struct OneBuild {
    bool ok = false;
    bool linked = false;
    int errors = 0;
    int warnings = 0;
    std::vector<Diagnostic> diags;
    std::vector<json> artifacts;
    json flash = json::object();
    json ram = json::object();
    long long duration_ms = 0;
};

void write_progress(const fs::path& wd, const std::string& status, const std::string& phase,
                    int attempt, int fix_round, int errors, int warnings,
                    const std::string& message, const std::string& strategy) {
    json j{
        {"status", status}, {"phase", phase}, {"attempt", attempt},
        {"fix_round", fix_round}, {"errors", errors}, {"warnings", warnings},
        {"message", utf8_prefix(message, 300)}, {"strategy", strategy},
        {"updated_ms", (long long)std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch()).count()}
    };
    write_file((wd / "progress.json").generic_string(), j.dump(2));
}

void mcu_memory(const std::string& mcu, long long& flash, long long& ram) {
    std::string u = upper(mcu);
    flash = 64 * 1024;
    ram = 20 * 1024;
    struct Row { const char* key; long long f; long long r; };
    static const Row rows[] = {
        {"STM32F103C8", 64 * 1024, 20 * 1024},
        {"STM32F103CB", 128 * 1024, 20 * 1024},
        {"STM32F103RB", 128 * 1024, 20 * 1024},
        {"STM32F103RC", 256 * 1024, 48 * 1024},
        {"STM32F103VC", 256 * 1024, 48 * 1024},
        {"STM32F103ZC", 256 * 1024, 48 * 1024},
        {"STM32F103RD", 384 * 1024, 64 * 1024},
        {"STM32F103RE", 512 * 1024, 64 * 1024},
        {"STM32F103VE", 512 * 1024, 64 * 1024},
        {"STM32F103ZE", 512 * 1024, 64 * 1024},
        {"STM32F103VF", 768 * 1024, 96 * 1024},
        {"STM32F103ZG", 1024 * 1024, 96 * 1024},
    };
    for (const auto& r : rows) {
        if (u.find(r.key) != std::string::npos) { flash = r.f; ram = r.r; return; }
    }
}

json make_region(long long used, long long limit, const char* label) {
    double pct = limit > 0 ? (used * 100.0 / (double)limit) : 0.0;
    return json{{"used", used}, {"limit", limit}, {"pct", pct}, {"label", label}};
}

bool parse_size_output(const std::string& text, long long& flash_used, long long& ram_used) {
    flash_used = 0;
    ram_used = 0;
    std::istringstream iss(text);
    std::string line;
    bool any = false;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        auto t = split_ws(line);
        if (t.size() != 3) continue;
        if (t[0].rfind(".", 0) != 0) continue;
        long long size = to_number(t[1]);
        if (size <= 0) continue;
        std::string name = t[0];
        auto is = [&](std::initializer_list<const char*> names) {
            for (auto n : names) if (name == n) return true;
            return false;
        };
        bool in_flash = is({".isr_vector", ".text", ".rodata", ".ARM.extab", ".ARM.exidx",
                            ".preinit_array", ".init_array", ".fini_array", ".data", ".ramfunc"});
        bool in_ram = is({".data", ".bss", "._user_heap_stack", ".noinit", ".ramfunc"});
        if (in_flash) { flash_used += size; any = true; }
        if (in_ram) { ram_used += size; any = true; }
    }
    return any;
}

std::string scaffold_template(const std::string& toolchain, const std::string& fw_root,
                              const std::string& mcu, const std::string& build_cmd,
                              const std::string& verify_label) {
    std::ostringstream os;
    os << "# 构建与验证说明\n\n";
    os << "本工程由 MiniEmbedBuddy 生成，并经过真实交叉编译验证。\n\n";
    os << "## 目标\n\n- MCU：" << mcu << "\n- 构建工具链：" << toolchain << "\n";
    os << "- STM32CubeF1 固件包：" << fw_root << "\n\n";
    os << "## 工程结构\n\n";
    os << "- `src/`：应用源码\n- `startup_stm32f103xb.s`：启动文件（来自 CubeF1）\n";
    os << "- `STM32F103XB_FLASH.ld`：链接脚本（来自 CubeF1）\n";
    os << "- `system_stm32f1xx.c`：系统时钟初始化\n- `stm32f1xx_hal_conf.h`：HAL 配置\n\n";
    os << "## 已执行的真实构建命令\n\n```\n" << build_cmd << "\n```\n\n";
    os << "## 验证等级\n\n" << verify_label << "\n\n";
    os << "## 未执行的验证\n\n";
    os << "- 烧录：未执行（需要 ST-Link/J-Link 等调试器，本工具不操作硬件）\n";
    os << "- 真机验证：未执行（需在真实板卡上运行确认）\n";
    return os.str();
}

std::vector<std::string> hal_modules_for(const SourceFiles& sources) {
    // 核心模块常驻；hal_conf 默认开启 DMA 模块，UART/TIM 的 HAL 内部会引用
    // HAL_DMA_xxx，因此 dma 也作为基础模块一起编译
    std::set<std::string> mods = {"hal", "hal_cortex", "hal_gpio", "hal_rcc", "hal_rcc_ex", "dma"};
    static const std::map<std::string, std::vector<std::string>> map = {
        {"TIM", {"tim", "tim_ex"}}, {"UART", {"uart"}}, {"USART", {"usart"}},
        {"I2C", {"i2c"}}, {"SPI", {"spi"}}, {"ADC", {"adc", "adc_ex"}},
        {"DMA", {"dma"}}, {"FLASH", {"flash", "flash_ex"}}, {"PWR", {"pwr"}},
        {"EXTI", {"exti"}}, {"IWDG", {"iwdg"}}, {"WWDG", {"wwdg"}},
        {"RTC", {"rtc", "rtc_ex"}}, {"CRC", {"crc"}}, {"DAC", {"dac", "dac_ex"}},
        {"CAN", {"can"}}, {"PCD", {"pcd", "pcd_ex"}}, {"ETH", {"eth"}},
        {"SD", {"sd"}}, {"I2S", {"i2s"}}, {"IRDA", {"irda"}},
        {"SMARTCARD", {"smartcard"}}, {"NAND", {"nand"}}, {"NOR", {"nor"}},
        {"SRAM", {"sram"}}, {"MMC", {"mmc"}}, {"PCCARD", {"pccard"}}, {"HCD", {"hcd"}}
    };
    for (const auto& [name, content] : sources) {
        if (!source_like(name)) continue;
        for (const auto& [token, list] : map) {
            if (contains(content, "HAL_" + token + "_") ||
                contains(content, "stm32f1xx_hal_" + lower(token) + ".h")) {
                for (const auto& m : list) mods.insert(m);
            }
        }
    }
    return std::vector<std::string>(mods.begin(), mods.end());
}

std::string pick_make_exe(const Toolchain& tc) { return tc.make; }

// ---- 主机语法检查用的 stub 头文件（无真实工具链时的降级路径） ----
std::string stm32_hal_stub() {
    return R"(#ifndef __STM32F1XX_HAL_STUB_H__
#define __STM32F1XX_HAL_STUB_H__
#include <stdint.h>
typedef int32_t HAL_StatusTypeDef;
#define HAL_OK ((HAL_StatusTypeDef)0)
typedef enum { GPIO_PIN_RESET = 0, GPIO_PIN_SET } GPIO_PinState;
#define GPIO_PIN_0  ((uint16_t)0x0001)
#define GPIO_PIN_1  ((uint16_t)0x0002)
#define GPIO_PIN_2  ((uint16_t)0x0004)
#define GPIO_PIN_3  ((uint16_t)0x0008)
#define GPIO_PIN_4  ((uint16_t)0x0010)
#define GPIO_PIN_5  ((uint16_t)0x0020)
#define GPIO_PIN_6  ((uint16_t)0x0040)
#define GPIO_PIN_7  ((uint16_t)0x0080)
#define GPIO_PIN_8  ((uint16_t)0x0100)
#define GPIO_PIN_9  ((uint16_t)0x0200)
#define GPIO_PIN_10 ((uint16_t)0x0400)
#define GPIO_PIN_11 ((uint16_t)0x0800)
#define GPIO_PIN_12 ((uint16_t)0x1000)
#define GPIO_PIN_13 ((uint16_t)0x2000)
#define GPIO_PIN_14 ((uint16_t)0x4000)
#define GPIO_PIN_15 ((uint16_t)0x8000)
#define GPIO_PIN_All ((uint16_t)0xFFFF)
#define GPIO_MODE_OUTPUT_PP  0x01U
#define GPIO_MODE_OUTPUT_OD  0x11U
#define GPIO_MODE_INPUT      0x00U
#define GPIO_NOPULL          0x00U
#define GPIO_PULLUP          0x01U
#define GPIO_PULLDOWN        0x02U
#define GPIO_SPEED_FREQ_LOW  0x02U
#define GPIO_SPEED_FREQ_HIGH 0x03U
typedef struct { uint32_t Pin; uint32_t Mode; uint32_t Pull; uint32_t Speed; } GPIO_InitTypeDef;
#define GPIOA ((void*)0x40010800)
#define GPIOB ((void*)0x40010C00)
#define GPIOC ((void*)0x40011000)
#define GPIOD ((void*)0x40011400)
#define GPIOE ((void*)0x40011800)
#define __HAL_RCC_GPIOA_CLK_ENABLE() ((void)0)
#define __HAL_RCC_GPIOB_CLK_ENABLE() ((void)0)
#define __HAL_RCC_GPIOC_CLK_ENABLE() ((void)0)
#define __HAL_RCC_GPIOD_CLK_ENABLE() ((void)0)
#define __HAL_RCC_GPIOE_CLK_ENABLE() ((void)0)
HAL_StatusTypeDef HAL_Init(void);
void HAL_Delay(uint32_t Delay);
void HAL_GPIO_Init(void* GPIOx, GPIO_InitTypeDef* GPIO_Init);
void HAL_GPIO_WritePin(void* GPIOx, uint16_t GPIO_Pin, GPIO_PinState PinState);
GPIO_PinState HAL_GPIO_ReadPin(void* GPIOx, uint16_t GPIO_Pin);
void HAL_GPIO_TogglePin(void* GPIOx, uint16_t GPIO_Pin);
typedef struct {
    uint32_t OscillatorType; uint32_t HSEState; uint32_t HSEPredivValue; uint32_t HSIState;
    struct { uint32_t PLLState; uint32_t PLLSource; uint32_t PLLMUL; } PLL;
} RCC_OscInitTypeDef;
typedef struct {
    uint32_t ClockType; uint32_t SYSCLKSource; uint32_t AHBCLKDivider;
    uint32_t APB1CLKDivider; uint32_t APB2CLKDivider;
} RCC_ClkInitTypeDef;
HAL_StatusTypeDef HAL_RCC_OscConfig(RCC_OscInitTypeDef* osc);
HAL_StatusTypeDef HAL_RCC_ClockConfig(RCC_ClkInitTypeDef* clk, uint32_t FLatency);
#define RCC_OSCILLATORTYPE_HSE 0x01U
#define RCC_HSE_ON 0x01U
#define RCC_HSE_PREDIV_DIV1 0x00U
#define RCC_HSI_ON 0x01U
#define RCC_PLL_ON 0x01U
#define RCC_PLLSOURCE_HSE 0x01U
#define RCC_PLL_MUL9 0x07U
#define RCC_CLOCKTYPE_HCLK 0x01U
#define RCC_CLOCKTYPE_SYSCLK 0x02U
#define RCC_CLOCKTYPE_PCLK1 0x04U
#define RCC_CLOCKTYPE_PCLK2 0x08U
#define RCC_SYSCLKSOURCE_PLLCLK 0x02U
#define RCC_SYSCLK_DIV1 0x00U
#define RCC_HCLK_DIV1 0x00U
#define RCC_HCLK_DIV2 0x04U
#define FLASH_LATENCY_2 0x02U
typedef struct { volatile uint32_t DEMCR; } CoreDebug_TypeDef;
typedef struct { volatile uint32_t CTRL; volatile uint32_t CYCCNT; } DWT_TypeDef;
#define CoreDebug ((CoreDebug_TypeDef*)0xE000EDF0UL)
#define CoreDebug_DEMCR_TRCENA_Msk (1UL << 24)
#define DWT ((DWT_TypeDef*)0xE0001000UL)
#define DWT_CTRL_CYCCNTENA_Msk (1UL << 0)
extern uint32_t SystemCoreClock;
#define __disable_irq() ((void)0)
#endif
)";
}

std::string arduino_stub(const std::string& mcu) {
    const json board = find_arduino_board(mcu);
    const int analog_base = board.is_null() ? 14 : board.value("analog_base", 14);
    const bool nano = !board.is_null() && board.value("id", "") == "arduino_nano";
    std::ostringstream o;
    o << R"(#ifndef ARDUINO_H
#define ARDUINO_H
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#define HIGH 0x1
#define LOW 0x0
#define INPUT 0x0
#define OUTPUT 0x1
#define INPUT_PULLUP 0x2
#define LED_BUILTIN 13
#define LSBFIRST 0
#define MSBFIRST 1
#define CHANGE 1
#define FALLING 2
#define RISING 3
)";
    for (int i = 0; i <= 15; ++i) {
        int value = analog_base + i;
        if (nano && i >= 6) value = 14 + i;
        o << "#define A" << i << " " << value << "\n";
    }
    o << R"(void pinMode(int pin, int mode);
void digitalWrite(int pin, int value);
int digitalRead(int pin);
int analogRead(int pin);
void analogWrite(int pin, int value);
void analogReference(int mode);
void delay(unsigned long ms);
void delayMicroseconds(unsigned int us);
unsigned long millis();
unsigned long micros();
unsigned long pulseIn(int pin, int value, unsigned long timeout = 1000000UL);
long map(long x, long in_min, long in_max, long out_min, long out_max);
long constrain(long x, long a, long b);
#ifndef min
#define min(a,b) ((a)<(b)?(a):(b))
#endif
#ifndef max
#define max(a,b) ((a)>(b)?(a):(b))
#endif
#ifndef abs
#define abs(x) ((x)>0?(x):-(x))
#endif
class String {
public:
    String(const char* s = "");
    String(int v);
    const char* c_str() const;
};
class HardwareSerial {
public:
    void begin(unsigned long baud);
    int available();
    int read();
    size_t write(unsigned char b);
    void print(const char* s);
    void print(int v);
    void print(long v);
    void print(float v);
    void println(const char* s);
    void println(int v);
    void println(long v);
    void println(float v);
    void println();
};
extern HardwareSerial Serial;
#endif
)";
    return o.str();
}

std::string dht_stub() {
    return R"(#ifndef DHT_H
#define DHT_H
#define DHT11 11
#define DHT22 22
class DHT {
public:
    DHT(int pin, int type);
    void begin();
    float readTemperature(bool S = false, bool force = false);
    float readHumidity(bool force = false);
};
#endif
)";
}

std::string wire_stub() {
    return R"(#ifndef WIRE_H
#define WIRE_H
#include <stdint.h>
#include <stddef.h>
class TwoWire {
public:
    void begin();
    void begin(int address);
    void beginTransmission(int address);
    size_t write(uint8_t data);
    size_t write(const uint8_t* data, size_t n);
    uint8_t endTransmission(bool stop = true);
    uint8_t requestFrom(int address, int quantity);
    int available();
    int read();
};
extern TwoWire Wire;
#endif
)";
}

std::string spi_stub() {
    return R"(#ifndef SPI_H
#define SPI_H
#include <stdint.h>
class SPISettings {
public:
    SPISettings(uint32_t clock = 1000000, int bitOrder = 1, int dataMode = 0);
};
class SPIClass {
public:
    void begin();
    void end();
    uint8_t transfer(uint8_t data);
    void beginTransaction(SPISettings settings);
    void endTransaction();
};
extern SPIClass SPI;
#endif
)";
}

std::string servo_stub() {
    return R"(#ifndef SERVO_H
#define SERVO_H
class Servo {
public:
    int attach(int pin);
    void detach();
    void write(int value);
    int read();
    bool attached();
};
#endif
)";
}

void write_host_stubs(const fs::path& wd, bool arduino_like, const std::string& mcu = "") {
    if (arduino_like) {
        write_file((wd / "Arduino.h").generic_string(), arduino_stub(mcu));
        write_file((wd / "DHT.h").generic_string(), dht_stub());
        write_file((wd / "Wire.h").generic_string(), wire_stub());
        write_file((wd / "SPI.h").generic_string(), spi_stub());
        write_file((wd / "Servo.h").generic_string(), servo_stub());
    } else {
        write_file((wd / "stm32f1xx_hal.h").generic_string(), stm32_hal_stub());
    }
}

} // namespace

static void finish_report(const fs::path& wd, const BuildResult& br);

// SPL and Cube HAL use different headers, startup files and macros. Never check
// a Keil/SPL export against the HAL stubs or silently rewrite it into HAL.
static bool uses_spl(const SourceFiles& sources) {
    for (const auto& kv : sources) {
        if (kv.first.find("stm32f10x_conf.h") != std::string::npos ||
            kv.second.find("#include \"stm32f10x.h\"") != std::string::npos)
            return true;
    }
    return false;
}

// Validate SPL applications with the real vendor implementation, including
// cross-file symbols. Cube supplies only the compatible F103 GNU startup/linker;
// all peripheral and system C sources below come from the SPL installation.
static OneBuild build_spl_firmware(const Toolchain& tc, const BuildOptions& opt,
    const fs::path& wd, const SourceFiles& sources, const fs::path& device,
    const fs::path& core, const fs::path& driver_inc, const FirmwarePackage& startup,
    std::string& log) {
    OneBuild result;
    const auto started=now_ms();
    const auto validation=wd/"_spl_validation";
    std::error_code ec;
    fs::create_directories(validation/"obj",ec);
    if (ec || !write_file((validation/"startup.s").generic_string(),read_file(startup.startup)) ||
        !write_file((validation/"firmware.ld").generic_string(),read_file(startup.linker))) {
        result.errors=1;
        result.diags.push_back({"",0,0,"error","SPL 启动/链接文件准备失败","",""});
        return result;
    }
    std::vector<std::string> common={"-mcpu=cortex-m3","-mthumb","-Os","-g3","-Wall",
        "-ffunction-sections","-fdata-sections","-Werror=implicit-function-declaration",
        "-Werror=incompatible-pointer-types","-Werror=return-type","-DSTM32F10X_MD",
        "-DUSE_STDPERIPH_DRIVER","-DHSE_VALUE=8000000","-I.",
        "-I"+fs::absolute(device).generic_string(),"-I"+fs::absolute(core).generic_string(),
        "-I"+fs::absolute(driver_inc).generic_string()};
    std::set<std::string> directories, drivers={"rcc","gpio","flash","exti","usart","tim"};
    std::vector<std::string> inputs;
    std::string all_source;
    for (const auto& file : sources) {
        if (ends_with(file.first,".h") || ends_with(file.first,".hpp"))
            directories.insert(fs::path(file.first).parent_path().generic_string());
        if (ends_with(file.first,".c") || ends_with(file.first,".cpp")) inputs.push_back(file.first);
        if (source_like(file.first)) all_source+="\n"+file.second;
    }
    for (const auto& dir : directories) common.push_back("-I"+dir);
    for (const auto* driver : {"adc","dma","i2c","spi","can","pwr","bkp","rtc","crc","iwdg","wwdg","dac","sdio","fsmc","dbgmcu"}) {
        std::string upper_driver=upper(driver);
        if (all_source.find("stm32f10x_"+std::string(driver)+".h")!=std::string::npos ||
            all_source.find(upper_driver+"_")!=std::string::npos) drivers.insert(driver);
    }
    const auto vendor=driver_inc.parent_path()/"src";
    for (const auto& driver : drivers) inputs.push_back(fs::absolute(vendor/("stm32f10x_"+driver+".c")).generic_string());
    inputs.push_back(fs::absolute(vendor/"misc.c").generic_string());
    fs::path system=device/"system_stm32f10x.c";
    if (!fs::exists(system,ec)) system=device.parent_path()/"Source/system_stm32f10x.c";
    inputs.push_back(fs::absolute(system).generic_string());
    inputs.push_back("_spl_validation/startup.s");
    std::vector<std::string> objects;
    std::string attempt_log;
    auto run=[&](const std::string& exe,const std::vector<std::string>& args) {
        log+="\n[cmd] "+format_cmd(exe,args)+"\n";
        const auto process=run_process(exe,args,wd.generic_string(),opt.per_cmd_timeout_ms,opt.max_output_bytes);
        log+=process.joined(); attempt_log+=process.joined();
        if (!process.started || process.exit_code!=0) {
            result.diags=parse_diagnostics(attempt_log,wd.generic_string());
            for (const auto& diagnostic : result.diags)
                if (diagnostic.severity=="warning") ++result.warnings;
                else if (diagnostic.severity=="error" || diagnostic.severity=="fatal" || diagnostic.severity=="linker") ++result.errors;
            if (!result.errors) {
                result.errors=1;
                result.diags.push_back({"",0,0,"error","SPL 编译/链接命令失败："+process.error,"",""});
            }
            return false;
        }
        return true;
    };
    for (size_t i=0;i<inputs.size();++i) {
        const auto object="_spl_validation/obj/"+std::to_string(i)+".o";
        auto args=common;
        if (ends_with(inputs[i],".c")) args.push_back("-std=c99");
        args.insert(args.end(),{"-c",inputs[i],"-o",object});
        if (!run(tc.arm_gcc,args)) return result;
        objects.push_back(object);
        if (now_ms()-started>opt.total_timeout_ms) {
            result.errors=1;
            result.diags.push_back({"",0,0,"error","SPL 编译超过时间预算","",""});
            return result;
        }
    }
    std::vector<std::string> link={"-mcpu=cortex-m3","-mthumb","-T","_spl_validation/firmware.ld",
        "-save-temps",
        "--specs=nano.specs","--specs=nosys.specs","-Wl,--gc-sections","-Wl,--print-memory-usage",
        "-Wl,-Map=fw.map","-o","fw.elf"};
    link.insert(link.end(),objects.begin(),objects.end());
    // nano.specs excludes floating formatting unless explicitly retained.
    if (std::regex_search(all_source,std::regex("%[-+ #0-9.*]*[lL]?[aAeEfFgG]"))) {
        if (all_source.find("printf")!=std::string::npos) link.insert(link.end(),{"-u","_printf_float"});
        if (all_source.find("scanf")!=std::string::npos) link.insert(link.end(),{"-u","_scanf_float"});
    }
    link.push_back("-lm");
    if (!run(tc.arm_gcc,link)) return result;
    result.linked=true;
    if (!run(tc.arm_objcopy,{"-O","ihex","fw.elf","fw.hex"}) ||
        !run(tc.arm_objcopy,{"-O","binary","fw.elf","fw.bin"})) return result;
    const auto size=run_process(tc.arm_size,{"-A","fw.elf"},wd.generic_string(),30000,65536);
    log+=size.joined();
    long long flash_used=0,ram_used=0,flash_limit=0,ram_limit=0;
    mcu_memory(opt.mcu,flash_limit,ram_limit);
    if (parse_size_output(size.joined(),flash_used,ram_used)) {
        result.flash=make_region(flash_used,flash_limit,"Flash");
        result.ram=make_region(ram_used,ram_limit,"RAM");
    }
    for (const auto* name : {"fw.elf","fw.hex","fw.bin","fw.map"}) {
        const auto file=wd/name;
        if (!fs::exists(file,ec) || fs::file_size(file,ec)==0) {
            result.errors=1; result.diags.push_back({"",0,0,"error",std::string("缺少SPL编译产物：")+name,"",""}); return result;
        }
        result.artifacts.push_back({{"name",name},{"desc","SPL 真实构建产物"},{"size",file_size(file.generic_string())}});
    }
    result.diags=parse_diagnostics(attempt_log,wd.generic_string());
    for (const auto& diagnostic : result.diags) if (diagnostic.severity=="warning") ++result.warnings;
    result.ok=true; result.duration_ms=now_ms()-started;
    return result;
}

static BuildResult check_spl_sources(const SourceFiles& sources, const BuildOptions& opt,
                                    const Toolchain& tc, const fs::path& wd, BuildResult br, const RepairFn& repair) {
    const auto start = now_ms();
    br.files = sources;
    br.strategy = "keil-spl";
    br.target = opt.mcu + " / STM32F1 Standard Peripheral Library / Keil";
    br.real_build = false;
    br.compiler = tc.arm_ok() ? tc.arm_gcc : "未检测到 Arm GCC";
    for (const auto& kv : sources) {
        if (!safe_rel_name(kv.first) || !write_file((wd / kv.first).generic_string(), kv.second)) {
            br.error = "SPL 工程源码写入失败: " + kv.first;
            finish_report(wd, br);
            return br;
        }
    }
    std::vector<fs::path> roots = {wd / "Libraries", fs::path("data/STM32F10x_StdPeriph_Lib/Libraries")};
    if (const char* env = std::getenv("MINIBUDDY_SPL_F1")) {
        if (*env) { roots.insert(roots.begin(), fs::path(env)); roots.insert(roots.begin(), fs::path(env) / "Libraries"); }
    }
    std::vector<fs::path> pack_locations;
    if (const char* local=std::getenv("LOCALAPPDATA"))
        pack_locations.push_back(fs::path(local)/"Arm/Packs/Keil/STM32F1xx_DFP");
#ifdef _WIN32
    char drives[512]={};
    DWORD drive_count=GetLogicalDriveStringsA(sizeof(drives)-1,drives);
    for (DWORD offset=0; offset<drive_count;) {
        const std::string drive(drives+offset);
        offset+=static_cast<DWORD>(drive.size())+1;
        if (GetDriveTypeA(drive.c_str())!=DRIVE_FIXED) continue;
        for (const auto* installation : {"Keil_v5/ARM/PACK","Keil5/ARM/PACK","Keil5s/pack","Keil5/pack"})
            pack_locations.push_back(fs::path(drive)/installation/"Keil/STM32F1xx_DFP");
    }
#endif
    for (const auto& location : pack_locations) {
        std::error_code ec;
        if (!fs::is_directory(location,ec)) continue;
        for (fs::directory_iterator it(location,ec),end; !ec && it!=end; it.increment(ec))
            if (it->is_directory(ec)) roots.push_back(it->path());
    }
    fs::path root, device, core, driver_inc;
    for (const auto& candidate : roots) {
        const auto d = candidate / "CMSIS/CM3/DeviceSupport/ST/STM32F10x";
        const auto c = candidate / "CMSIS/CM3/CoreSupport";
        std::error_code ec;
        if (fs::exists(d / "stm32f10x.h", ec) && fs::exists(c / "core_cm3.h", ec) &&
            fs::exists(candidate / "STM32F10x_StdPeriph_Driver/inc/stm32f10x_gpio.h", ec)) {
            root = candidate; device = d; core = c;
            driver_inc = candidate / "STM32F10x_StdPeriph_Driver/inc";
            break;
        }
        // Keil DFP contains the same SPL API in Device/StdPeriph_Driver.
        for (const auto& dev : {candidate / "Device", candidate}) {
            if (!fs::exists(dev / "Include/stm32f10x.h", ec) ||
                !fs::exists(dev / "StdPeriph_Driver/inc/stm32f10x_gpio.h", ec)) continue;
            std::vector<fs::path> core_candidates;
            if (const char* env = std::getenv("MINIBUDDY_CMSIS")) if (*env) {
                core_candidates.push_back(fs::path(env));
                core_candidates.push_back(fs::path(env) / "CMSIS/Core/Include");
            }
            // <pack>/Keil/STM32F1xx_DFP/<version>/Device -> <pack>/ARM/CMSIS
            fs::path packs = dev.parent_path().parent_path().parent_path().parent_path();
            fs::path versions = packs / "ARM/CMSIS";
            if (fs::is_directory(versions, ec)) {
                for (fs::directory_iterator it(versions, ec), end; it != end && !ec; it.increment(ec))
                    core_candidates.push_back(it->path() / "CMSIS/Core/Include");
            }
            for (const auto& cm : core_candidates) if (fs::exists(cm / "core_cm3.h", ec)) {
                root = dev; device = dev / "Include"; core = cm;
                driver_inc = dev / "StdPeriph_Driver/inc";
                break;
            }
            if (!root.empty()) break;
        }
        if (!root.empty()) break;
    }
    if (root.empty()) br.missing.push_back("STM32F10x SPL 官方库（MINIBUDDY_SPL_F1 指向解压目录或 Libraries）");
    if (!tc.arm_ok()) br.missing.push_back("Arm GNU Toolchain（可在 Keil 中编译导出工程）");
    br.log = "[keil-spl] 标准库源码交付；禁止使用 Cube HAL 驱动或主机桩头文件冒充验证。\n";
    const auto startup=find_cubef1(opt.mcu,opt.cubefw_dir);
    const bool full_check=tc.arm_ok() && !startup.startup.empty() && !startup.linker.empty() &&
                          upper(opt.mcu).find("STM32F103")==0;
    if (full_check) br.strategy="spl-arm-direct";
    if (br.missing.empty()) {
        std::vector<std::string> args = {"-mcpu=cortex-m3", "-mthumb", "-std=c99", "-fsyntax-only", "-Wall",
            "-Werror=implicit-function-declaration", "-Werror=incompatible-pointer-types", "-Werror=return-type",
            "-DSTM32F10X_MD", "-DUSE_STDPERIPH_DRIVER", "-DHSE_VALUE=8000000", "-I.",
            "-I" + fs::absolute(device).generic_string(), "-I" + fs::absolute(core).generic_string(),
            "-I" + fs::absolute(driver_inc).generic_string()};
        std::set<std::string> dirs;
        for (const auto& kv : sources) if (ends_with(kv.first, ".h")) dirs.insert(fs::path(kv.first).parent_path().generic_string());
        for (const auto& d : dirs) args.push_back("-I" + d);
        for (const auto& kv : sources) if (ends_with(kv.first, ".c")) args.push_back(kv.first);
        bool checked=false;
        for (int round=0; round<=opt.max_fix_rounds; ++round) {
            write_progress(wd, "running", "检查 SPL 源码", br.attempts+1, br.fix_rounds,
                           br.errors, br.warnings, "使用官方标准库和 Arm 编译器检查接口", br.strategy);
            br.log += "[cmd] " + format_cmd(tc.arm_gcc, args) + "\n";
            ProcResult pr = run_process(tc.arm_gcc, args, wd.generic_string(), opt.per_cmd_timeout_ms, opt.max_output_bytes);
            br.log += pr.joined();
            ++br.attempts;
            br.errors=0; br.warnings=0;
            br.diagnostics = parse_diagnostics(pr.joined(), wd.generic_string());
            for (const auto& d : br.diagnostics) {
                if (d.severity == "warning") ++br.warnings;
                else if (d.severity == "error" || d.severity == "fatal") ++br.errors;
            }
            checked = pr.started && pr.exit_code == 0;
            if (checked && full_check) {
                write_progress(wd,"running","编译并链接 SPL 工程",br.attempts,br.fix_rounds,
                    0,br.warnings,"检查跨文件接口和真实标准库依赖",br.strategy);
                auto linked=build_spl_firmware(tc,opt,wd,br.files,device,core,driver_inc,startup,br.log);
                checked=linked.ok;
                br.real_build=true;
                br.diagnostics=linked.diags; br.errors=linked.errors; br.warnings=linked.warnings;
                br.artifacts=linked.artifacts; br.flash=linked.flash; br.ram=linked.ram;
            }
            BuildAttempt attempt;
            attempt.index=br.attempts; attempt.action=full_check?"SPL compile/link":"SPL syntax";
            attempt.ok=checked; attempt.exit_code=checked?0:1; attempt.errors=br.errors; attempt.warnings=br.warnings;
            br.attempt_log.push_back(attempt);
            if (checked || !repair || round==opt.max_fix_rounds || br.diagnostics.empty() ||
                now_ms()-start>opt.total_timeout_ms) break;
            auto candidate=br.files;
            std::string summary;
            write_progress(wd, "running", "修复 SPL 编译错误", br.attempts, round+1,
                           br.errors, br.warnings, "按实际编译诊断修复源码", br.strategy);
            if (!repair(candidate,br.diagnostics,round+1,summary)) {
                br.log+="\n[SPL repair] "+summary+"\n"; break;
            }
            br.attempt_log.back().note=summary;
            bool saved=true;
            for (const auto& f : candidate) {
                if (!safe_rel_name(f.first) || !write_file((wd/f.first).generic_string(),f.second)) { saved=false; break; }
            }
            if (!saved) {
                for (const auto& f : br.files) write_file((wd/f.first).generic_string(),f.second);
                br.log+="\n[SPL repair] 修复写入失败，已尝试恢复本轮源码。\n";
                break;
            }
            br.files=std::move(candidate);
            ++br.fix_rounds;
            br.log+="\n[SPL repair] "+summary+"\n";
        }
        if (!checked && br.fix_rounds) {
            br.files=sources;
            for (const auto& f : sources) write_file((wd/f.first).generic_string(),f.second);
            br.log+="\n[SPL repair] 修复未通过，已恢复生成时源码。\n";
        }
        if (checked) br.level = full_check?VerifyLevel::artifacts:VerifyLevel::syntax;
        else if (br.errors == 0) br.errors = 1;
        br.ok=checked && full_check;
        br.error = br.ok ? "" : checked ? "SPL 已通过 Arm 语法检查；缺少完整启动/链接环境，尚未生成 HEX 或烧录"
                           : "SPL 编译或链接检查未通过，诊断及源码已保留";
    } else {
        br.error = "源码已准备，当前环境未完成 SPL 编译验证：";
        for (const auto& m : br.missing) br.error += m + "；";
    }
    br.degraded = br.level<VerifyLevel::compiled;
    br.log += "\n" + br.error + "\n";
    br.duration_ms = now_ms() - start;
    finish_report(wd, br);
    write_progress(wd, br.ok || br.level == VerifyLevel::syntax ? "done" : "failed", br.ok?"SPL 编译链接完成":"待 IDE 编译验证",
                   br.attempts, br.fix_rounds, br.errors, br.warnings, br.error, br.strategy);
    return br;
}

// ------------------------------------------------------------
// 真实编译（arm-direct）
// ------------------------------------------------------------
namespace {

// 返回：0=成功 1=编译失败 2=链接失败 3=产物失败
OneBuild build_arm_direct(const Toolchain& tc, const FirmwarePackage& fw,
                          const BuildOptions& opt, const fs::path& wd,
                          const SourceFiles& sources, std::string& log,
                          const std::function<void(const std::string&, int, int)>& progress,
                          const std::string& project_ld,
                          const std::string& project_startup,
                          const std::string& project_system) {
    OneBuild b;
    auto t0 = now_ms();
    long long flash_limit = 0, ram_limit = 0;
    mcu_memory(opt.mcu, flash_limit, ram_limit);

    const std::string gcc = tc.arm_gcc;
    std::vector<std::string> common = {
        "-mcpu=cortex-m3", "-mthumb", "-std=c11", "-Os", "-g3", "-Wall",
        "-ffunction-sections", "-fdata-sections",
        "-D" + fw.device_define, "-DUSE_HAL_DRIVER",
        "-I.", "-I" + fw.hal_inc, "-I" + fw.device_inc, "-I" + fw.cmsis_inc
    };
    // 工程头文件目录
    std::set<std::string> inc_dirs;
    for (const auto& kv : sources) {
        fs::path p(kv.first);
        if (p.has_parent_path()) inc_dirs.insert(p.parent_path().generic_string());
    }
    for (const auto& d : inc_dirs) common.push_back("-I" + d);

    // 1) 编译工程源码
    std::vector<std::string> objs;
    std::vector<std::string> src_names;
    for (const auto& kv : sources)
        if (ends_with(kv.first, ".c")) src_names.push_back(kv.first);

    int idx = 0;
    for (const auto& src : src_names) {
        ++idx;
        std::string obj = "obj/" + std::to_string(idx) + "_" +
                          fs::path(src).stem().string() + ".o";
        progress("编译 " + src, idx, (int)src_names.size());
        std::vector<std::string> args = common;
        args.push_back("-c");
        args.push_back(src);
        args.push_back("-o");
        args.push_back(obj);
        log += "\n[compile] " + src + "\n[cmd] " + format_cmd(gcc, args) + "\n";
        ProcResult pr = run_process(gcc, args, wd.generic_string(),
                                    opt.per_cmd_timeout_ms, opt.max_output_bytes);
        log += pr.joined();
        if (!pr.started || pr.exit_code != 0) {
            log += "\n[exit] " + std::to_string(pr.exit_code) +
                   " (" + std::to_string(pr.duration_ms) + " ms)\n";
            if (!pr.started) log += "[error] " + pr.error + "\n";
            b.diags = parse_diagnostics(log, wd.generic_string());
            for (auto& d : b.diags) {
                if (d.severity == "error" || d.severity == "fatal" || d.severity == "linker") b.errors++;
                else if (d.severity == "warning") b.warnings++;
            }
            if (b.errors == 0) b.errors = 1;
            b.duration_ms = now_ms() - t0;
            return b;
        }
        objs.push_back(obj);
    }

    // 2) 系统初始化 + 启动文件（优先使用工程自带的文件）
    {
        std::string obj = "obj/90_system.o";
        std::string src_name = project_system.empty() ? "system_stm32f1xx.c" : project_system;
        std::vector<std::string> args = common;
        args.push_back("-c");
        args.push_back(src_name);
        args.push_back("-o");
        args.push_back(obj);
        log += "\n[compile] " + src_name + "\n[cmd] " + format_cmd(gcc, args) + "\n";
        ProcResult pr = run_process(gcc, args, wd.generic_string(),
                                    opt.per_cmd_timeout_ms, opt.max_output_bytes);
        log += pr.joined();
        if (!pr.started || pr.exit_code != 0) {
            b.diags = parse_diagnostics(log, wd.generic_string());
            b.errors = 1;
            b.duration_ms = now_ms() - t0;
            return b;
        }
        objs.push_back(obj);
    }
    {
        std::string obj = "obj/91_startup.o";
        std::string src_name = project_startup.empty() ? "startup_stm32f103xb.s" : project_startup;
        std::vector<std::string> args = common;
        args.push_back("-c");
        args.push_back(src_name);
        args.push_back("-o");
        args.push_back(obj);
        log += "\n[compile] " + src_name + "\n[cmd] " + format_cmd(gcc, args) + "\n";
        ProcResult pr = run_process(gcc, args, wd.generic_string(),
                                    opt.per_cmd_timeout_ms, opt.max_output_bytes);
        log += pr.joined();
        if (!pr.started || pr.exit_code != 0) {
            b.diags = parse_diagnostics(log, wd.generic_string());
            b.errors = 1;
            b.duration_ms = now_ms() - t0;
            return b;
        }
        objs.push_back(obj);
    }

    // 3) HAL 驱动模块
    auto modules = hal_modules_for(sources);
    {
        std::string list;
        for (const auto& m : modules) { list += " "; list += m; }
        log += "\n[hal] modules:" + list + "\n";
    }
    for (const auto& m : modules) {
        // 模块名：hal / hal_cortex / hal_gpio ... 或 uart / tim / adc_ex ...
        std::string file = (m.rfind("hal", 0) == 0)
                               ? ("stm32f1xx_" + m + ".c")
                               : ("stm32f1xx_hal_" + m + ".c");
        fs::path src = fs::path(fw.hal_src) / file;
        std::error_code ec;
        if (!fs::exists(src, ec)) continue;
        std::string obj = "obj/hal_" + m + ".o";
        std::vector<std::string> args = common;
        args.push_back("-c");
        args.push_back(src.generic_string());
        args.push_back("-o");
        args.push_back(obj);
        log += "\n[hal] " + m + "\n[cmd] " + format_cmd(gcc, args) + "\n";
        ProcResult pr = run_process(gcc, args, wd.generic_string(),
                                    opt.per_cmd_timeout_ms, opt.max_output_bytes);
        log += pr.joined();
        if (!pr.started || pr.exit_code != 0) {
            b.diags = parse_diagnostics(log, wd.generic_string());
            for (auto& d : b.diags)
                if (d.severity == "error" || d.severity == "fatal") b.errors++;
            if (b.errors == 0) b.errors = 1;
            log += "\n[error] HAL 模块编译失败: " + m + "\n";
            b.duration_ms = now_ms() - t0;
            return b;
        }
        objs.push_back(obj);
    }

    // 4) 链接
    {
        std::string ld_name = project_ld.empty() ? "STM32F103XB_FLASH.ld" : project_ld;
        std::vector<std::string> args = {
            "-mcpu=cortex-m3", "-mthumb",
            "-save-temps",
            "-T", ld_name,
            "--specs=nano.specs", "--specs=nosys.specs",
            "-Wl,--gc-sections", "-Wl,--print-memory-usage",
            "-Wl,-Map=fw.map",
            "-o", "fw.elf"
        };
        for (const auto& o : objs) args.push_back(o);
        log += "\n[link] fw.elf\n[cmd] " + format_cmd(gcc, args) + "\n";
        ProcResult pr = run_process(gcc, args, wd.generic_string(),
                                    opt.per_cmd_timeout_ms, opt.max_output_bytes);
        log += pr.joined();
        if (!pr.started || pr.exit_code != 0) {
            log += "\n[exit] " + std::to_string(pr.exit_code) + "\n";
            b.diags = parse_diagnostics(log, wd.generic_string());
            for (auto& d : b.diags) {
                if (d.severity == "error" || d.severity == "fatal" || d.severity == "linker") b.errors++;
                else if (d.severity == "warning") b.warnings++;
            }
            if (b.errors == 0) {
                Diagnostic d;
                d.severity = "linker";
                d.message = "链接失败（exit code " + std::to_string(pr.exit_code) +
                            "），详见构建日志";
                b.diags.push_back(d);
                b.errors = 1;
            }
            b.duration_ms = now_ms() - t0;
            return b;
        }
        b.linked = true;
    }

    // 5) 产物：hex / bin
    progress("生成 HEX/BIN/MAP 产物", 0, 0);
    {
        ProcResult pr1 = run_process(tc.arm_objcopy, {"-O", "ihex", "fw.elf", "fw.hex"},
                                     wd.generic_string(), 30000, 65536);
        log += "\n[objcopy] fw.hex\n" + pr1.joined();
        ProcResult pr2 = run_process(tc.arm_objcopy, {"-O", "binary", "fw.elf", "fw.bin"},
                                     wd.generic_string(), 30000, 65536);
        log += "\n[objcopy] fw.bin\n" + pr2.joined();
        if (!pr1.started || pr1.exit_code != 0 || !pr2.started || pr2.exit_code != 0) {
            b.diags.push_back(Diagnostic{"", 0, 0, "artifact",
                                         "ELF 已生成，但 HEX/BIN 转换失败", "", ""});
            b.errors = 1;
            b.duration_ms = now_ms() - t0;
            return b;
        }
    }

    // 6) 尺寸分析
    {
        ProcResult pr = run_process(tc.arm_size, {"-A", "fw.elf"}, wd.generic_string(),
                                    30000, 65536);
        log += "\n[size] fw.elf\n" + pr.joined();
        long long flash_used = 0, ram_used = 0;
        if (parse_size_output(pr.stdout_text + pr.stderr_text, flash_used, ram_used)) {
            b.flash = make_region(flash_used, flash_limit, "Flash");
            b.ram = make_region(ram_used, ram_limit, "RAM");
        }
    }

    // 7) 产物清单
    struct Art { const char* name; const char* desc; };
    const Art arts[] = {{"fw.elf", "ELF 可执行"}, {"fw.hex", "Intel HEX"},
                        {"fw.bin", "原始二进制"}, {"fw.map", "链接 MAP"}};
    for (const auto& a : arts) {
        std::string p = (wd / a.name).generic_string();
        std::error_code ec;
        if (!fs::exists(p, ec)) continue;
        b.artifacts.push_back({{"name", a.name}, {"desc", a.desc},
                               {"size", file_size(p)}});
    }

    b.ok = true;
    b.duration_ms = now_ms() - t0;
    return b;
}

// 主机语法检查（无真实工具链时的降级路径）
OneBuild build_host_syntax(const Toolchain& tc, const BuildOptions& opt,
                           const fs::path& wd, const SourceFiles& sources,
                           std::string& log) {
    OneBuild b;
    auto t0 = now_ms();
    bool is_arduino = (opt.platform == "arduino" || opt.platform == "esp32");
    std::vector<std::string> args;
    if (is_arduino) {
        // .ino 由 Arduino IDE 自动补 Arduino.h，这里用 -include 等价处理，
        // 避免把「缺少头文件」误判成用户代码错误并触发无意义的 AI 改写。
        // 只编译 src/ 下的草图与辅助源文件，避免与 Arduino/ 目录中的副本重复定义。
        args = {"-fsyntax-only", "-I.", "-Isrc", "-include", "Arduino.h", "-x", "c++"};
        bool any = false;
        for (const auto& kv : sources) {
            const std::string low = lower(kv.first);
            if (low.rfind("arduino/", 0) == 0) continue;
            if (ends_with(low, ".ino") || ends_with(low, ".cpp") || ends_with(low, ".c")) {
                args.push_back(kv.first);
                any = true;
            }
        }
        if (!any) args.push_back("src/main.ino");
    } else {
        args = {"-fsyntax-only", "-I.", "-Isrc", "-x", "c"};
        for (const auto& kv : sources)
            if (ends_with(kv.first, ".c")) args.push_back(kv.first);
    }
    log += "\n[syntax] " + format_cmd(tc.host_cc, args) + "\n";
    ProcResult pr = run_process(tc.host_cc, args, wd.generic_string(),
                                opt.per_cmd_timeout_ms, opt.max_output_bytes);
    log += pr.joined();
    b.diags = parse_diagnostics(log, wd.generic_string());
    for (const auto& d : b.diags) {
        if (d.severity == "error" || d.severity == "fatal" || d.severity == "linker") b.errors++;
        else if (d.severity == "warning") b.warnings++;
    }
    b.ok = pr.started && pr.exit_code == 0;
    if (!b.ok && b.errors == 0) b.errors = 1;
    b.duration_ms = now_ms() - t0;
    return b;
}

// CMake / Make / PlatformIO 等外部构建方式
OneBuild build_external(const std::string& strategy, const Toolchain& tc,
                        const BuildOptions& opt, const fs::path& wd,
                        const SourceFiles& sources, std::string& log) {
    (void)sources;
    OneBuild b;
    auto t0 = now_ms();
    std::vector<std::string> args;
    std::string exe;
    if (strategy == "cmake") {
        exe = tc.cmake;
        fs::path tcfile = wd / "cmake" / "arm-none-eabi.cmake";
        std::ostringstream tf;
        tf << "set(CMAKE_SYSTEM_NAME Generic)\n"
           << "set(CMAKE_SYSTEM_PROCESSOR arm)\n"
           << "set(CMAKE_C_COMPILER \"" << replace_all(tc.arm_gcc, "\\", "/") << "\")\n"
           << "set(CMAKE_ASM_COMPILER \"" << replace_all(tc.arm_gcc, "\\", "/") << "\")\n"
           << "set(CMAKE_C_FLAGS_INIT \"-mcpu=cortex-m3 -mthumb\")\n"
           // 裸机工程没有默认启动文件，编译器可用性检测改为「编译静态库」，
           // 避免 CMake 试链接出可执行文件而失败。
           << "set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)\n";
        write_file(tcfile.generic_string(), tf.str());
        args = {"-S", ".", "-B", "cmake-build", "-G", "Ninja",
                "-DCMAKE_TOOLCHAIN_FILE=cmake/arm-none-eabi.cmake",
                "-DCMAKE_BUILD_TYPE=Debug"};
        log += "\n[cmake] " + format_cmd(exe, args) + "\n";
        ProcResult pr = run_process(exe, args, wd.generic_string(), 120000, opt.max_output_bytes);
        log += pr.joined();
        if (!pr.started || pr.exit_code != 0) { b.errors = 1; b.diags = parse_diagnostics(log, wd.generic_string()); b.duration_ms = now_ms() - t0; return b; }
        args = {"--build", "cmake-build"};
        log += "\n[cmake] " + format_cmd(exe, args) + "\n";
        pr = run_process(exe, args, wd.generic_string(), 180000, opt.max_output_bytes);
        log += pr.joined();
        b.ok = pr.started && pr.exit_code == 0;
    } else if (strategy == "make") {
        exe = pick_make_exe(tc);
        args = {"CC=" + tc.arm_gcc, "CXX=" + tc.arm_gcc,
                "AR=" + (tc.dir.empty() ? std::string("arm-none-eabi-ar") :
                         (fs::path(tc.dir) /
#ifdef _WIN32
                          "arm-none-eabi-ar.exe"
#else
                          "arm-none-eabi-ar"
#endif
                          ).generic_string()),
                "-j4"};
        log += "\n[make] " + format_cmd(exe, args) + "\n";
        ProcResult pr = run_process(exe, args, wd.generic_string(), 180000, opt.max_output_bytes);
        log += pr.joined();
        b.ok = pr.started && pr.exit_code == 0;
    } else if (strategy == "platformio") {
        exe = tc.pio;
        args = {"run"};
        log += "\n[pio] " + format_cmd(exe, args) + "\n";
        ProcResult pr = run_process(exe, args, wd.generic_string(), 300000, opt.max_output_bytes);
        log += pr.joined();
        b.ok = pr.started && pr.exit_code == 0;
    } else if (strategy == "arduino-cli") {
        exe = tc.arduino_cli;
        // Arduino requires the primary .ino name to match its parent folder.
        const std::string sketch = "Arduino/MiniEmbedBuddy";
        auto main = sources.find("src/main.ino");
        if (main != sources.end())
            write_file((wd / sketch / "MiniEmbedBuddy.ino").generic_string(), main->second);
        for (const auto& kv : sources) {
            const std::string low = lower(kv.first);
            if (low.rfind("src/", 0) != 0) continue;
            if (!(ends_with(low, ".h") || ends_with(low, ".hpp") || ends_with(low, ".cpp") ||
                  ends_with(low, ".c") || ends_with(low, ".ino")))
                continue;
            const std::string base = fs::path(kv.first).filename().string();
            if (base == "main.ino") continue;
            write_file((wd / sketch / base).generic_string(), kv.second);
        }
        const std::string fqbn = opt.platform == "esp32" ? "esp32:esp32:esp32" : arduino_fqbn(opt.mcu);
        args = {"compile", "--fqbn", fqbn, sketch};
        log += "\n[arduino-cli] " + format_cmd(exe, args) + "\n";
        ProcResult pr = run_process(exe, args, wd.generic_string(), 300000, opt.max_output_bytes);
        log += pr.joined();
        b.ok = pr.started && pr.exit_code == 0;
    }

    b.diags = parse_diagnostics(log, wd.generic_string());
    for (const auto& d : b.diags) {
        if (d.severity == "error" || d.severity == "fatal" || d.severity == "linker") b.errors++;
        else if (d.severity == "warning") b.warnings++;
    }
    if (!b.ok && b.errors == 0) b.errors = 1;

    // 收集产物（忽略 CMake 自身的探测/中间产物）
    std::error_code ec;
    for (fs::recursive_directory_iterator it(wd, ec), end; it != end && !ec; it.increment(ec)) {
        if (fs::is_directory(it->path(), ec)) continue;
        std::string name = it->path().filename().string();
        std::string low = lower(name);
        std::string full = it->path().generic_string();
        if (full.find("CMakeFiles") != std::string::npos) continue;
        if (low.rfind("cmakedetermine", 0) == 0) continue;
        if (ends_with(low, ".elf") || ends_with(low, ".hex") || ends_with(low, ".bin") ||
            ends_with(low, ".map")) {
            b.artifacts.push_back({{"name", name},
                                   {"desc", "构建产物"},
                                   {"size", file_size(it->path().generic_string())},
                                   {"path", it->path().generic_string()}});
        }
    }
    if (b.ok && !b.artifacts.empty()) b.linked = true;
    b.duration_ms = now_ms() - t0;
    return b;
}

std::string choose_strategy(const BuildOptions& opt, const Toolchain& tc,
                            const FirmwarePackage& fw, const SourceFiles& sources) {
    (void)fw;
    if (!opt.strategy_override.empty()) return opt.strategy_override;
    bool arduino_like = (opt.platform == "arduino" || opt.platform == "esp32");
    if (arduino_like) {
        if (opt.platform == "arduino" && !tc.arduino_cli.empty()) return "arduino-cli";
        if (!tc.pio.empty()) return "platformio";
        if (!tc.arduino_cli.empty()) return "arduino-cli";
        if (tc.host_ok() && opt.allow_syntax_fallback) return "host-syntax";
        return "none";
    }
    if (sources.count("CMakeLists.txt") && !tc.cmake.empty()) return "cmake";
    if (sources.count("Makefile") && !tc.make.empty()) return "make";
    if (tc.arm_ok()) return "arm-direct";   // 固件包缺失时会在执行阶段明确报错
    if (tc.host_ok() && opt.allow_syntax_fallback) return "host-syntax";
    return "none";
}

void write_scaffold(const fs::path& wd, const FirmwarePackage& fw, SourceFiles& scaffold,
                    const std::set<std::string>& provided) {
    struct Item { std::string src; std::string dst; };
    const Item items[] = {
        {fw.startup, "startup_stm32f103xb.s"},
        {fw.linker, "STM32F103XB_FLASH.ld"},
        {fw.system_src, "system_stm32f1xx.c"},
        {fw.hal_conf, "stm32f1xx_hal_conf.h"}
    };
    for (const auto& it : items) {
        if (it.src.empty()) continue;
        if (provided.count(it.dst)) continue;   // 工程自带同名文件 → 不覆盖
        std::string content = read_file(it.src);
        if (content.empty()) continue;
        write_file((wd / it.dst).generic_string(), content);
        scaffold[it.dst] = content;
    }
}

void write_sources(const fs::path& wd, const SourceFiles& files, std::string& log) {
    for (const auto& [name, content] : files) {
        if (!safe_rel_name(name)) {
            log += "\n[warn] 跳过非法文件名: " + name + "\n";
            continue;
        }
        write_file((wd / name).generic_string(), content);
    }
}

} // namespace

// ============================================================
// BuildEngine::run
// ============================================================
BuildEngine::BuildEngine() {
    repair_ = llm_repair;
    // 验收测试钩子：验证“编译失败且 AI 修复不可用”时任务必须失败
    if (const char* e = std::getenv("MINIBUDDY_NO_AI_REPAIR")) {
        if (e[0] == '1') repair_ = nullptr;
    }
}

BuildResult BuildEngine::run(const SourceFiles& sources, const BuildOptions& opt) {
    g_repair_context = opt.repair_context;
    BuildResult br;
    auto t0 = now_ms();
    br.target = (opt.platform == "arduino" || opt.platform == "esp32")
                    ? (opt.mcu + " / Arduino")
                    : (opt.mcu + " / Cortex-M3");
    if (!opt.repair_context.empty())
        br.log += "[memory] 已召回相关排错经验，供编译修复参考\n";
    if (!safe_task_id(opt.task_id)) {
        br.error = "非法任务 ID（只允许字母、数字和下划线）";
        return br;
    }

    // 构建目录必须是 output/ 下的相对路径（避免中文绝对路径在窄字符 IO 中失效，
    // 同时防止误删其他文件）
    std::string rel = opt.workdir.empty()
                          ? ("output/" + opt.task_id + "/build")
                          : opt.workdir;
    std::replace(rel.begin(), rel.end(), '\\', '/');
    if (rel.rfind("output/", 0) != 0 || rel.find("..") != std::string::npos ||
        rel.find(':') != std::string::npos) {
        br.error = "构建目录必须是 output/ 下的相对路径: " + rel;
        return br;
    }
    fs::path wd(rel);
    std::error_code ec;
    fs::remove_all(wd, ec);
    fs::create_directories(wd, ec);
    if (ec) {
        br.error = "无法创建构建目录: " + ec.message();
        return br;
    }
    br.workdir = rel;
    br.progress_path = (wd / "progress.json").generic_string();
    br.log_path = (wd / "build_log.txt").generic_string();
    br.report_json = (wd / "build_report.json").generic_string();
    br.report_md = (wd / "build_report.md").generic_string();

    // 1) 工具链与固件包
    Toolchain tc = detect_toolchain(opt.toolchain_dir);
    if (opt.platform == "stm32" && uses_spl(sources))
        return check_spl_sources(sources, opt, tc, wd, br, repair_);
    FirmwarePackage fw = find_cubef1(opt.mcu, opt.cubefw_dir);
    br.compiler = tc.arm_ok() ? ("arm-none-eabi-gcc " + tc.arm_version)
                              : (tc.host_ok() ? ("host " + fs::path(tc.host_cc).filename().string())
                                              : "无");

    // 2) 策略
    br.strategy = choose_strategy(opt, tc, fw, sources);
    write_progress(wd, "running", "选择构建策略", 0, 0, 0, 0,
                   "策略: " + br.strategy, br.strategy);

    // 3) 无法构建
    if (br.strategy == "none") {
        br.missing = fw.missing;
        if (!tc.arm_ok()) br.missing.push_back("Arm GNU Toolchain（arm-none-eabi-gcc）");
        if (!tc.host_ok()) br.missing.push_back("主机编译器（g++/gcc，用于语法检查）");
        br.error = "没有可用编译工具链，且未找到可用的构建方式";
        br.level = VerifyLevel::none;
        br.log = "[build] 工具链探测结果\n" + tc.to_json().dump(2) +
                 "\n[build] 固件包探测结果\n" + fw.to_json().dump(2) + "\n";
        br.diagnostics.push_back(Diagnostic{"", 0, 0, "toolchain", br.error, "", ""});
        br.attempts = 0;
        br.duration_ms = now_ms() - t0;
        finish_report(wd, br);
        write_progress(wd, "failed", "失败", 0, 0, 0, 0, br.error, br.strategy);
        return br;
    }

    SourceFiles current = sources;
    SourceFiles original = sources;
    // 去掉可能混入的脚手架文件，避免重复编译
    for (const char* n : {"startup_stm32f103xb.s", "STM32F103XB_FLASH.ld",
                          "stm32f1xx_hal_conf.h", "system_stm32f1xx.c", "BUILD.md"})
        current.erase(n);

    // 工程自带的底层文件（启动文件/链接脚本/系统时钟/HAL 配置）优先使用，
    // 导入的已有工程不应被 CubeF1 脚手架覆盖
    std::string project_ld, project_startup, project_system, project_halconf;
    std::set<std::string> provided_basenames;
    for (const auto& kv : current) {
        const std::string& n = kv.first;
        std::string low = lower(n);
        std::string base = fs::path(n).filename().string();
        provided_basenames.insert(base);
        if (ends_with(low, ".ld")) project_ld = n;
        if (ends_with(low, ".s") && low.find("startup") != std::string::npos) project_startup = n;
        if (ends_with(low, "system_stm32f1xx.c")) project_system = n;
        if (ends_with(low, "stm32f1xx_hal_conf.h")) project_halconf = n;
    }

    std::string log;
    log += "[build] 策略: " + br.strategy + "\n";
    log += "[build] 工具链: " + br.compiler + "\n";
    if (tc.arm_ok()) log += "[build] arm bin: " + tc.dir + "\n";
    log += "[build] 固件包: " + (fw.root.empty() ? std::string("未找到") : fw.root) + "\n";
    if (!project_ld.empty()) log += "[build] 工程链接脚本: " + project_ld + "\n";
    if (!project_startup.empty()) log += "[build] 工程启动文件: " + project_startup + "\n";
    if (!project_system.empty()) log += "[build] 工程系统时钟: " + project_system + "\n";
    if (!project_halconf.empty()) log += "[build] 工程 HAL 配置: " + project_halconf + "\n";

    // 4) 构建循环
    bool success = false;
    bool real_strategy = (br.strategy == "arm-direct" || br.strategy == "cmake" ||
                          br.strategy == "make" || br.strategy == "platformio" ||
                          br.strategy == "arduino-cli");
    br.real_build = real_strategy;

    for (int round = 0;; ++round) {
        if (now_ms() - t0 > opt.total_timeout_ms) {
            br.error = "构建总时长超过限制（" + std::to_string(opt.total_timeout_ms) + " ms）";
            break;
        }
        br.attempts++;
        BuildAttempt att;
        att.index = br.attempts;
        att.action = (round == 0) ? "build" : "rebuild";

        write_progress(wd, "running", "准备源码", br.attempts, br.fix_rounds,
                       0, 0, "写入源码与脚手架", br.strategy);
        std::error_code e2;
        fs::create_directories(wd / "obj", e2);
        write_sources(wd, current, log);

        SourceFiles scaffold;
        if (br.strategy == "arm-direct") {
            if (!fw.valid()) {
                br.missing = fw.missing;
                std::string miss = "STM32 工程缺少必要文件：";
                for (size_t i = 0; i < fw.missing.size(); ++i) {
                    if (i) miss += "；";
                    miss += fw.missing[i];
                }
                br.error = miss;
                br.diagnostics.push_back(Diagnostic{"", 0, 0, "scaffold", miss, "", ""});
                att.ok = false;
                att.errors = 1;
                att.note = "缺少启动文件/链接脚本/HAL 包";
                br.attempt_log.push_back(att);
                break;
            }
            write_scaffold(wd, fw, scaffold, provided_basenames);
            // 覆盖生成 BUILD.md
            std::string build_md = scaffold_template(br.compiler,
                                                     fw.root.empty() ? "未找到" : fw.root,
                                                     opt.mcu, "", "");
            write_file((wd / "BUILD.md").generic_string(), build_md);
            scaffold["BUILD.md"] = build_md;
        }

        OneBuild one;
        if (br.strategy == "arm-direct") {
            auto cb = [&](const std::string& msg, int i, int n) {
                write_progress(wd, "running", "编译", br.attempts, br.fix_rounds,
                               0, 0, n > 0 ? (msg + " (" + std::to_string(i) + "/" + std::to_string(n) + ")") : msg,
                               br.strategy);
            };
            one = build_arm_direct(tc, fw, opt, wd, current, log, cb,
                                   project_ld, project_startup, project_system);
        } else if (br.strategy == "host-syntax") {
            write_host_stubs(wd, opt.platform == "arduino" || opt.platform == "esp32", opt.mcu);
            one = build_host_syntax(tc, opt, wd, current, log);
        } else {
            one = build_external(br.strategy, tc, opt, wd, current, log);
        }

        att.ok = one.ok;
        att.exit_code = one.ok ? 0 : 1;
        att.errors = one.errors;
        att.warnings = one.warnings;
        att.duration_ms = one.duration_ms;
        br.attempt_log.push_back(att);
        br.diagnostics = one.diags;
        br.errors = one.errors;
        br.warnings = one.warnings;
        br.artifacts = one.artifacts;
        br.flash = one.flash;
        br.ram = one.ram;

        if (one.ok) {
            success = true;
            if (br.strategy == "arm-direct") {
                if (!one.artifacts.empty()) br.level = VerifyLevel::artifacts;
                else if (one.linked) br.level = VerifyLevel::linked;
                else br.level = VerifyLevel::compiled;
            } else if (br.strategy == "host-syntax") {
                br.level = VerifyLevel::syntax;
            } else {
                br.level = one.artifacts.empty() ? VerifyLevel::compiled : VerifyLevel::linked;
            }
            break;
        }

        // 失败：判断是否还能继续修复
        write_progress(wd, "running", "分析错误", br.attempts, br.fix_rounds,
                       br.errors, br.warnings, "编译失败，解析诊断", br.strategy);
        if (round >= opt.max_fix_rounds) {
            br.error = "在 " + std::to_string(br.attempts) + " 次构建（含 " +
                       std::to_string(br.fix_rounds) + " 轮 AI 修复）后仍未通过编译";
            break;
        }
        if (!repair_) {
            br.error = "编译失败，且未配置自动修复能力";
            break;
        }
        write_progress(wd, "running", "AI 修复", br.attempts, br.fix_rounds + 1,
                       br.errors, br.warnings, "调用大模型生成修复补丁", br.strategy);
        std::string summary;
        bool fixed = repair_(current, br.diagnostics, br.fix_rounds + 1, summary);
        br.attempt_log.back().note = summary;
        if (!fixed) {
            br.error = "AI 未能给出可应用的修复方案：" + summary;
            break;
        }
        br.fix_rounds++;
        log += "\n[repair] 第 " + std::to_string(br.fix_rounds) + " 轮：" + summary + "\n";
    }

    // 5) 判定（严格区分真实验证等级）
    bool is_stm32 = (opt.platform == "stm32");
    if (success) {
        if (br.strategy == "host-syntax") {
            br.degraded = true;
            br.ok = is_stm32 ? !opt.require_real_build : true;
            if (is_stm32 && !br.ok) {
                br.error = "仅完成主机语法检查，未进行 STM32 真实交叉编译"
                           "（缺少 Arm GNU Toolchain 或 STM32CubeF1 固件包）";
                if (tc.arm_ok()) br.error += "；已检测到 arm-none-eabi-gcc，但固件包不完整";
                else br.error += "；未检测到 arm-none-eabi-gcc";
            }
        } else {
            br.ok = true;
        }
    } else {
        br.ok = false;
        if (br.error.empty()) br.error = "构建失败";
    }

    // 6) 失败回滚
    if (!success && br.fix_rounds > 0) {
        std::error_code e3;
        fs::remove_all(wd / "src", e3);
        write_sources(wd, original, log);
        br.rolled_back = true;
        br.files = original;
        log += "\n[rollback] AI 修复未通过验证，已恢复编译前源码快照\n";
    } else {
        br.files = success ? current : original;
    }
    br.scaffold.clear();
    if (br.strategy == "arm-direct" && fw.valid()) {
        for (const char* n : {"startup_stm32f103xb.s", "STM32F103XB_FLASH.ld",
                              "stm32f1xx_hal_conf.h", "system_stm32f1xx.c", "BUILD.md"}) {
            std::string p = (wd / n).generic_string();
            std::string c = read_file(p);
            if (!c.empty()) br.scaffold[n] = c;
        }
        // 补充真实构建命令到 BUILD.md（便于复现）
        if (br.scaffold.count("BUILD.md")) {
            std::ostringstream os;
            os << br.scaffold["BUILD.md"];
            os << "\n## 真实构建命令（本次实际执行）\n\n```\n";
            os << "arm-none-eabi-gcc " << (fw.device_define.empty() ? "STM32F103xB" : fw.device_define)
               << " -mcpu=cortex-m3 -mthumb -Os -c src/*.c -I. -I"
               << fw.hal_inc << " -I" << fw.device_inc << " -I" << fw.cmsis_inc << "\n";
            os << "arm-none-eabi-gcc -mcpu=cortex-m3 -mthumb -T STM32F103XB_FLASH.ld "
               << "--specs=nano.specs --specs=nosys.specs -Wl,--gc-sections -o fw.elf obj/*.o\n";
            os << "arm-none-eabi-objcopy -O ihex fw.elf fw.hex\n";
            os << "arm-none-eabi-objcopy -O binary fw.elf fw.bin\n";
            os << "```\n";
            br.scaffold["BUILD.md"] = os.str();
        }
    }

    br.duration_ms = now_ms() - t0;
    br.log = log + "\n" + br.markdown();
    finish_report(wd, br);
    write_progress(wd, success ? "done" : "failed", success ? "完成" : "失败",
                   br.attempts, br.fix_rounds, br.errors, br.warnings,
                   success ? verify_level_label(br.level) : br.error, br.strategy);
    return br;
}

// ============================================================
// 报告落盘（在 run 末尾调用）
// ============================================================
static void finish_report(const fs::path& wd, const BuildResult& br) {
    write_file((wd / "build_report.json").generic_string(), br.to_json().dump(2));
    write_file((wd / "build_report.md").generic_string(), br.markdown());
    write_file((wd / "build_log.txt").generic_string(), br.log);
}

// ============================================================
// 探测接口
// ============================================================
json BuildEngine::probe_toolchain(const std::string& dir) {
    Toolchain tc = detect_toolchain(dir);
    return tc.to_json();
}

json BuildEngine::probe_firmware(const std::string& mcu, const std::string& dir) {
    FirmwarePackage fw = find_cubef1(mcu, dir);
    return fw.to_json();
}

} // namespace mwb
