// ContextManager 预算控制 / 滚动压缩 / 实体保留 / 版本回滚
// Linux: g++ -std=c++17 -O1 -pthread -Isrc -Iinclude tests/test_context.cpp src/memory.cpp src/context_manager.cpp src/long_term_memory.cpp src/llm.cpp src/tools.cpp src/diagram.cpp src/build.cpp src/periph.cpp src/project.cpp -o tests/test_context
#include "context_manager.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <cstdlib>

using namespace mwb;
namespace fs = std::filesystem;

static int passed = 0, failed = 0;
static void check(bool cond, const std::string& name) {
    if (cond) { ++passed; std::cout << "  [PASS] " << name << "\n"; }
    else      { ++failed; std::cout << "  [FAIL] " << name << "\n"; }
}

static json make_memory(const std::string& id, const std::string& input, const std::string& mcu,
                        const std::string& platform, const json& features, const std::string& summary) {
    json source = {{"input", input}, {"platform", platform}, {"mcu", mcu},
                   {"features", features}, {"summary", summary}, {"project_mode", false}};
    return {{"id", id}, {"source", source}, {"input", input}, {"platform", platform}, {"mcu", mcu},
            {"features", features}, {"summary", summary}, {"enabled", true},
            {"created_at", 1}, {"updated_at", 1}, {"revision", 1}, {"archived", false}};
}

static void write_memory(const fs::path& root, const json& record) {
    auto dir = root / record.at("id").get<std::string>();
    fs::create_directories(dir);
    std::ofstream f(dir / "memory.json", std::ios::binary);
    f << record.dump(2);
}

int main() {
    std::cout << "=== ContextManager 单元测试 ===\n";
#ifdef _WIN32
    _putenv_s("MINIBUDDY_NO_LLM", "1");
    _putenv_s("MINIBUDDY_CONTEXT_FORCE_RULE", "1");
    _putenv_s("MINIBUDDY_CONTEXT_ROUNDS", "3");
    _putenv_s("MINIBUDDY_CONTEXT_KEEP", "2");
    _putenv_s("MINIBUDDY_CONTEXT_BYTES", "400");
    _putenv_s("MINIBUDDY_CONTEXT_TOKENS", "120");
#else
    setenv("MINIBUDDY_NO_LLM", "1", 1);
    setenv("MINIBUDDY_CONTEXT_FORCE_RULE", "1", 1);
    setenv("MINIBUDDY_CONTEXT_ROUNDS", "3", 1);
    setenv("MINIBUDDY_CONTEXT_KEEP", "2", 1);
    setenv("MINIBUDDY_CONTEXT_BYTES", "400", 1);
    setenv("MINIBUDDY_CONTEXT_TOKENS", "120", 1);
#endif

    const auto root = fs::temp_directory_path() / "mwb-context-test";
    fs::remove_all(root);
    fs::create_directories(root);

    write_memory(root, make_memory("task_1", "STM32F103C8T6 板载 LED 接 PC13 闪烁", "STM32F103C8T6", "stm32",
                                   json::array({"led"}), "源码已交付"));
    write_memory(root, make_memory("task_2", "按键接 PB5 控制 LED，USART 使用 PA9，失败原因：引脚冲突 error: pin busy", "STM32F103C8T6", "stm32",
                                   json::array({"led", "key"}), "任务失败：引脚冲突"));
    write_memory(root, make_memory("task_3", "Arduino Uno LED 接 D13，串口相关 A0 采样", "ATmega328P", "arduino",
                                   json::array({"led"}), "源码已交付"));
    write_memory(root, make_memory("task_4", "USART1 使用 PA9 PA10 打印日志", "STM32F103C8T6", "stm32",
                                   json::array({"usart"}), "源码已交付"));
    write_memory(root, make_memory("task_5", "ESP32 GPIO2 闪灯", "ESP32", "esp32",
                                   json::array({"led"}), "源码已交付"));

    ContextManager ctx(root);
    auto assembled = ctx.assemble_for_understand();
    check(assembled.is_array() && !assembled.empty(), "超限后能组装上下文");
    check(assembled.front().value("kind", "") == "rolling_summary", "组装结果以滚动摘要开头");
    check(assembled.back().value("mcu", "") == "ESP32", "最近未压缩记忆仍保留在上下文末尾");

    auto status = ctx.status();
    auto status_again = ctx.status();
    check(status["summary"].value("revision", 0) == status_again["summary"].value("revision", -1),
          "覆盖范围未变时不会重复生成新版本");
    check(status["budget"].value("enabled_count", 0) == 5, "预算统计已启用记忆条数");
    check(status["budget"].value("compressed_count", 0) >= 1, "超限后出现已压缩条数");
    check(status["budget"].value("uncompressed_count", 0) >= 1, "仍保留未压缩原文条数");
    check(status["summary"].is_object(), "滚动摘要已生成");
    const auto summary_text = status["summary"].value("summary", "");
    check(summary_text.find("STM32F103C8T6") != std::string::npos, "规则摘要保留 STM32F103C8T6");
    check(summary_text.find("ATmega328P") != std::string::npos ||
          status["summary"]["entities"]["mcus"].dump().find("ATmega328P") != std::string::npos,
          "规则摘要保留 ATmega328P");
    check(summary_text.find("PC13") != std::string::npos, "规则摘要保留引脚 PC13");
    check(summary_text.find("PB5") != std::string::npos, "规则摘要保留引脚 PB5");
    check(summary_text.find("PA9") != std::string::npos, "规则摘要保留引脚 PA9");
    check(summary_text.find("D13") != std::string::npos, "规则摘要保留引脚 D13");
    check(summary_text.find("引脚冲突") != std::string::npos ||
          summary_text.find("error") != std::string::npos, "规则摘要保留失败原因");
    check(status["summary"].value("mode", "") == "rule", "无 Key 时走规则压缩降级");

    check(fs::exists(root / "task_1" / "memory.json") && fs::exists(root / "task_2" / "memory.json"),
          "压缩后原始 memory.json 仍在磁盘");
    std::ifstream original(root / "task_1" / "memory.json");
    json kept; original >> kept;
    check(kept.value("input", "").find("PC13") != std::string::npos, "原始记忆正文未被改写");
    check(fs::exists(root / "rolling_summary.json"), "滚动摘要已原子落盘");
    check(!fs::exists(root / "rolling_summary.json.tmp"), "临时摘要文件已清理");

    const auto rev = status["summary"].value("revision", 0);
    int http = 200;
    auto conflict = ctx.update_summary({{"revision", rev - 1}, {"summary", "过期写入"}}, http);
    check(http == 409, "revision 冲突返回 409");

    http = 200;
    auto edited = ctx.update_summary({{"revision", rev}, {"summary", "人工修订：保留 STM32F103C8T6 与 PC13、PB5、PA9、D13，失败原因引脚冲突"}}, http);
    check(http == 200 && edited.value("summary", "").find("人工修订") != std::string::npos, "人工编辑滚动摘要成功");
    check(edited["entities"]["pins"].dump().find("PC13") != std::string::npos, "人工编辑后仍保留引脚实体");

    http = 200;
    auto rolled = ctx.rollback_summary({{"revision", edited.value("revision", 0)}, {"target_revision", rev}}, http);
    check(http == 200 && rolled.value("summary", "") == summary_text, "可回滚到历史摘要版本");

    // LLM 结果若丢掉引脚，保底校验会把关键实体补回摘要。
    ContextManager llm_ctx(root);
    llm_ctx.set_compressor_for_test([](const std::string&) -> std::optional<std::string> {
        return std::string("模型摘要故意省略引脚和芯片");
    });
#ifdef _WIN32
    _putenv_s("MINIBUDDY_CONTEXT_FORCE_RULE", "0");
#else
    setenv("MINIBUDDY_CONTEXT_FORCE_RULE", "0", 1);
#endif
    fs::remove(root / "rolling_summary.json");
    auto llm_status = llm_ctx.status();
    const auto llm_summary = llm_status["summary"].value("summary", "");
    check(llm_summary.find("PC13") != std::string::npos && llm_summary.find("STM32F103C8T6") != std::string::npos,
          "LLM 压缩后关键实体保底写回");

    auto extracted = ContextEntities::extract(json::array({
        json{{"input", "【滚动摘要】已压缩 23 条较早会话记忆，原文仍完整保存在各任务目录。\n关键报错：error: pin conflict"},
             {"summary", "【滚动摘要】已压缩 23 条较早会话记忆，原文仍完整保存在各任务目录。"}}
    }));
    bool header_as_error = false;
    for (const auto& err : extracted.errors)
        if (err.is_string() && err.get<std::string>().find("【滚动摘要】") != std::string::npos) header_as_error = true;
    check(!header_as_error, "报错标签不再误提取滚动摘要标题");
    check(extracted.errors.dump().find("pin conflict") != std::string::npos, "真正的错误码仍会被保留");

#ifdef _WIN32
    _putenv_s("MINIBUDDY_LONGTERM_INTERVAL", "2");
    _putenv_s("MINIBUDDY_CONTEXT_FORCE_RULE", "1");
#else
    setenv("MINIBUDDY_LONGTERM_INTERVAL", "2", 1);
    setenv("MINIBUDDY_CONTEXT_FORCE_RULE", "1", 1);
#endif
#ifdef _WIN32
    _putenv_s("MINIBUDDY_CONTEXT_BYTES", "12000");
    _putenv_s("MINIBUDDY_CONTEXT_TOKENS", "3000");
#else
    setenv("MINIBUDDY_CONTEXT_BYTES", "12000", 1);
    setenv("MINIBUDDY_CONTEXT_TOKENS", "3000", 1);
#endif
    ContextManager lt(root);
    check(!lt.maybe_compact() || true, "自动维护入口可调用");
    auto before = lt.long_term().status();
    check(before["merge"].value("interval", 0) == 2, "长期记忆归并周期可配置");
    int http_lt = 200;
    auto merged = lt.consolidate(json::object(), http_lt);
    check(http_lt == 200 && merged.value("ok", false), "手动一键整理成功");
    check(fs::exists(root / "memory" / "long_term.json"), "长期记忆已持久化");
    check(fs::exists(root / "task_1" / "memory.json"), "归并后原始任务记忆仍保留");
    auto lt_status = lt.long_term().status();
    check(lt_status["preferences"].is_array() && !lt_status["preferences"].empty(), "规则归并生成硬件偏好");
    check(lt_status["experiences"].is_array() && !lt_status["experiences"].empty(), "规则归并生成排错经验");
    check(lt_status["merge"].value("mode", "") == "rule", "无 Key 时长期记忆走规则归并");
    const auto pref_dump = lt_status["preferences"].dump();
    check(pref_dump.find("STM32F103C8T6") != std::string::npos, "偏好中保留常用芯片");

    http_lt = 200;
    auto stale = lt.long_term().update({{"revision", lt_status.value("revision", 0) - 1},
                                        {"preferences", lt_status["preferences"]},
                                        {"experiences", lt_status["experiences"]}}, http_lt);
    check(http_lt == 409, "长期记忆 revision 冲突返回 409");
    http_lt = 200;
    auto saved = lt.long_term().update({{"revision", lt_status.value("revision", 0)},
                                        {"action", "update"}, {"kind", "preference"},
                                        {"id", lt_status["preferences"][0].value("id", "")},
                                        {"title", "常用芯片"}, {"content", "人工修订：继续使用 STM32F103C8T6 与 PC13"}}, http_lt);
    check(http_lt == 200 && saved["preferences"].dump().find("人工修订") != std::string::npos, "可人工编辑长期记忆条目");
    http_lt = 200;
    auto rolled_lt = lt.long_term().rollback({{"revision", saved.value("revision", 0)},
                                              {"target_revision", lt_status.value("revision", 0)}}, http_lt);
    check(http_lt == 200 && rolled_lt["preferences"].dump().find("人工修订") == std::string::npos, "可回滚长期记忆历史版本");

    auto assembled_lt = lt.assemble_for_understand();
    bool saw_long_term = false;
    for (const auto& item : assembled_lt)
        if (item.value("kind", "") == "preference" || item.value("kind", "") == "experience" ||
            item.value("kind", "") == "long_term") saw_long_term = true;
    check(saw_long_term, "已启用长期记忆会纳入上下文组装");
    check(assembled_lt.dump().size() > 0, "纳入长期记忆后上下文仍可组装");

    auto codegen = ctx.assemble_for_codegen();
    auto repair = ctx.assemble_for_repair();
    check(codegen.is_array() && repair.is_array(), "预留代码生成/修复上下文接口可用");

    write_memory(root, make_memory("task_6", "ESP32 GPIO2 闪灯，这是最近任务", "ESP32", "esp32",
                                   json::array({"led"}), "源码已交付"));
    write_memory(root, make_memory("task_7", "ESP32 串口打印日志，最近无关任务", "ESP32", "esp32",
                                   json::array({"usart"}), "源码已交付"));
    int pause_status = 200;
    SessionMemory mem(root);
    auto paused = mem.detail("task_7", pause_status);
    paused["enabled"] = false;
    mem.update("task_7", {{"revision", paused["revision"]}, {"enabled", false}, {"input", paused["input"]},
                          {"mcu", paused["mcu"]}, {"features", paused["features"]}}, pause_status);

    ContextManager ranked(root);
    json query = {{"input", "STM32F103C8T6 LED 接 PC13"}, {"platform", "stm32"},
                  {"mcu", "STM32F103C8T6"}, {"features", json::array({"led"})}, {"purpose", "codegen"}};
    auto recalled = ranked.recall(query);
    bool saw_stm32 = false, saw_recent_esp = false, saw_disabled = false, saw_pc13 = false;
    for (const auto& item : recalled["tasks"]) {
        const auto id = item.value("id", "");
        if (id == "task_1" || item.value("mcu", "") == "STM32F103C8T6") saw_stm32 = true;
        if (id == "task_6") saw_recent_esp = true;
        if (id == "task_7") saw_disabled = true;
        if (item.value("input", "").find("PC13") != std::string::npos) saw_pc13 = true;
    }
    check(saw_stm32, "相关性召回能找回较早的 STM32 任务");
    check(!saw_disabled, "停用记忆不会被召回");
    check(saw_pc13, "召回结果保留关键引脚 PC13");
    check(recalled["budget"].value("assembled_tokens", 0) <= recalled["budget"].value("token_limit", 0),
          "召回组装结果遵守上下文预算");
    auto recent_only = ranked.assemble_for_understand();
    (void)saw_recent_esp;
    (void)recent_only;

    int cons = 200;
    ranked.consolidate(json::object(), cons);
    auto lt_fixed = ranked.long_term().status();
    bool serial_has_a0 = false;
    for (const auto& pref : lt_fixed["preferences"]) {
        if (pref.value("title", "").find("串口") == std::string::npos) continue;
        if (pref.dump().find("A0") != std::string::npos) serial_has_a0 = true;
    }
    check(!serial_has_a0, "串口引脚偏好不再包含 A0");
    int conflict_exps = 0;
    for (const auto& exp : lt_fixed["experiences"])
        if (exp.value("content", "").find("引脚冲突") != std::string::npos) ++conflict_exps;
    check(conflict_exps <= 1, "相同原因的排错经验已合并");
    auto repair_recall = ranked.recall({{"input", "STM32 编译失败 pin conflict"}, {"mcu", "STM32F103C8T6"},
                                        {"purpose", "repair"}});
    check(repair_recall["experiences"].is_array(), "编译修复召回能返回排错经验列表");
    auto codegen_recall = ranked.assemble_for_codegen(query);
    check(codegen_recall.dump().find("STM32F103C8T6") != std::string::npos, "代码生成上下文包含当前芯片相关记忆");

    fs::remove_all(root);
    std::cout << "通过 " << passed << "，失败 " << failed << "\n";
    return failed ? 1 : 0;
}
