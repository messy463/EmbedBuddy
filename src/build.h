#pragma once
// ============================================================
// MiniEmbedBuddy 构建引擎：真实交叉编译 / 错误诊断 / AI 修复闭环
//
// 设计要点：
//  1. 受控进程调用（CreateProcess + 参数数组，无 shell），限时/限输出/限目录
//  2. 真实验证等级：语法检查 < 目标平台编译 < 链接 < 产物；
//     烧录与真机验证不由本引擎执行，永远如实标记为「未执行」
//  3. STM32F103 优先：CubeF1 固件包（HAL/CMSIS/启动文件/链接脚本）真实编译链接
//  4. 编译失败 → 诊断解析 → 大模型补丁 → 应用 → 重新编译（最多 N 轮），
//     全程保留源码快照，最终失败回滚
// ============================================================
#include "common.h"
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace mwb {

// ------------------------------------------------------------
// 受控子进程执行
// ------------------------------------------------------------
struct ProcResult {
    bool started = false;                  // 进程是否成功启动
    bool timed_out = false;                // 是否超时被终止
    bool truncated = false;                // 输出是否被截断
    int exit_code = -1;
    std::string stdout_text;
    std::string stderr_text;
    std::string error;                     // 启动失败原因
    long long duration_ms = 0;
    std::string joined() const;            // stderr + stdout（编译器诊断主要在 stderr）
};

// 以参数数组方式运行程序（不经过 cmd.exe，杜绝命令注入）。
ProcResult run_process(const std::string& exe,
                       const std::vector<std::string>& args,
                       const std::string& workdir,
                       int timeout_ms = 60000,
                       size_t max_output_bytes = 512 * 1024);

// 清理非法 UTF-8 字节，保证日志可以安全序列化为 JSON / 返回前端。
std::string utf8_sanitize(const std::string& in);

// ------------------------------------------------------------
// 工具链与固件包探测
// ------------------------------------------------------------
struct Toolchain {
    std::string dir;            // Arm GNU Toolchain bin 目录
    std::string arm_gcc;
    std::string arm_objcopy;
    std::string arm_size;
    std::string arm_nm;
    std::string host_cc;        // 主机 g++ / gcc（语法检查兜底）
    std::string cmake;
    std::string make;
    std::string ninja;
    std::string pio;            // PlatformIO（ESP32/Arduino 扩展点）
    std::string arduino_cli;    // arduino-cli（扩展点）
    std::string arm_version;
    bool arm_ok() const { return !arm_gcc.empty() && !arm_objcopy.empty(); }
    bool host_ok() const { return !host_cc.empty(); }
    json to_json() const;
};

// override_dir 非空时只在指定目录查找（测试「工具链不存在」场景）。
Toolchain detect_toolchain(const std::string& override_dir = "");

struct FirmwarePackage {
    std::string root;
    std::string hal_inc;
    std::string hal_src;
    std::string cmsis_inc;
    std::string device_inc;
    std::string startup;        // startup_stm32f103xb.s
    std::string linker;         // STM32F103XB_FLASH.ld
    std::string system_src;     // system_stm32f1xx.c
    std::string hal_conf;       // stm32f1xx_hal_conf_template.h
    std::string device_define;  // STM32F103xB
    std::vector<std::string> missing;   // 缺失项（人可读）
    bool valid() const { return missing.empty(); }
    json to_json() const;
};

FirmwarePackage find_cubef1(const std::string& mcu, const std::string& override_path = "");

// ------------------------------------------------------------
// 诊断
// ------------------------------------------------------------
struct Diagnostic {
    std::string file;       // 工程相对路径（正斜杠）
    int line = 0;
    int col = 0;
    std::string severity;   // error / warning / note / linker
    std::string message;
    std::string context;    // 关联代码上下文
    std::string raw;
    json to_json() const;
};

std::vector<Diagnostic> parse_diagnostics(const std::string& log,
                                          const std::string& src_dir = "");

// ------------------------------------------------------------
// 验证等级
// ------------------------------------------------------------
enum class VerifyLevel { none = 0, syntax = 1, compiled = 2, linked = 3, artifacts = 4 };

const char* verify_level_key(VerifyLevel level);
const char* verify_level_label(VerifyLevel level);

// ------------------------------------------------------------
// 构建配置 / 结果
// ------------------------------------------------------------
struct BuildOptions {
    std::string task_id;
    std::string platform = "stm32";
    std::string mcu = "STM32F103C8T6";
    std::string workdir;                    // 默认 output/<task>/build
    int max_fix_rounds = 3;                 // AI 修复轮数上限
    int per_cmd_timeout_ms = 60000;
    int total_timeout_ms = 300000;
    size_t max_output_bytes = 1024 * 1024;
    std::string toolchain_dir;              // 覆盖工具链目录（测试/自定义）
    std::string cubefw_dir;                 // 覆盖 CubeF1 目录（测试/自定义）
    bool allow_syntax_fallback = true;      // 无真实工具链时是否还做主机语法检查
    bool require_real_build = true;         // STM32 必须有真实交叉编译结果
    std::string strategy_override;          // 测试用：强制指定策略
    std::string repair_context;             // 召回的排错经验，供自动修复提示使用
};

using SourceFiles = std::map<std::string, std::string>;

struct BuildAttempt {
    int index = 0;
    std::string action;         // prepare / compile / link / artifacts / repair
    bool ok = false;
    int exit_code = 0;
    int errors = 0;
    int warnings = 0;
    long long duration_ms = 0;
    std::string note;
    json to_json() const;
};

struct BuildResult {
    bool ok = false;
    bool real_build = false;
    bool degraded = false;          // 只做了语法检查
    VerifyLevel level = VerifyLevel::none;
    std::string strategy;           // arm-direct / cmake / make / platformio / arduino-cli / host-syntax / none
    std::string compiler;
    std::string target;
    int attempts = 0;
    int fix_rounds = 0;
    int errors = 0;
    int warnings = 0;
    std::vector<BuildAttempt> attempt_log;
    std::vector<Diagnostic> diagnostics;
    std::vector<json> artifacts;    // {name, path, size}
    json flash = json::object();    // {used, limit, pct, label}
    json ram = json::object();
    std::string log;                // 完整构建日志（含命令行与输出）
    std::string error;              // 失败原因（人可读）
    std::string workdir;
    std::string log_path;
    std::string report_json;
    std::string report_md;
    std::string progress_path;
    std::vector<std::string> missing;
    bool rolled_back = false;
    SourceFiles files;              // 最终（修复后）源码
    SourceFiles scaffold;           // 工程脚手架：启动文件/链接脚本/HAL 配置/说明
    long long duration_ms = 0;

    json to_json() const;
    std::string markdown() const;   // 验证报告
};

// 修复回调：返回是否真正修改了源码
using RepairFn = std::function<bool(SourceFiles& files,
                                   const std::vector<Diagnostic>& diags,
                                   int round,
                                   std::string& summary)>;

// 默认修复实现：调用大模型生成补丁（失败时回退为整文件重写）
bool llm_repair(SourceFiles& files, const std::vector<Diagnostic>& diags,
                int round, std::string& summary);

class BuildEngine {
public:
    BuildEngine();
    void set_repair(RepairFn fn) { repair_ = std::move(fn); }
    BuildResult run(const SourceFiles& sources, const BuildOptions& opt);

    // 供 /api/toolchain 与测试使用
    static json probe_toolchain(const std::string& dir = "");
    static json probe_firmware(const std::string& mcu, const std::string& dir = "");

private:
    RepairFn repair_;
};

} // namespace mwb
