#include "task_eval.h"
#include "requirements.h"

#include <algorithm>
#include <filesystem>
#include <set>
#include <system_error>
#include <vector>

namespace mwb {

namespace fs = std::filesystem;

namespace {

bool file_nonempty(const std::string& path) {
    std::error_code ec;
    return fs::is_regular_file(path, ec) && fs::file_size(path, ec) > 0 && !ec;
}

const Step* find_step(const Task& task, const std::string& tool) {
    for (const auto& s : task.steps)
        if (s.tool == tool) return &s;
    return nullptr;
}

std::string step_status_text(const std::string& status) {
    if (status == "skipped") return "被跳过";
    if (status == "pending") return "未执行";
    if (status == "running") return "仍在执行";
    if (status == "failed") return "失败";
    return status;
}

void add(std::vector<std::string>& out, const std::string& s) {
    if (std::find(out.begin(), out.end(), s) == out.end()) out.push_back(s);
}

} // namespace

TaskVerdict evaluate_task_success(const Task& task, const std::string& output_dir) {
    TaskVerdict v;
    std::vector<std::string> reasons;
    const bool source_delivery = !task.project_mode && task.spec.is_object() &&
                                 task.spec.value("delivery", "") == "source_export";
    if (source_delivery && (task.spec.value("mode","")=="tb6612" || task.spec.value("mode","")=="custom")) {
        const auto* assembly = find_step(task,"project_assemble");
        if (assembly) {
            std::map<std::string,std::string> delivered;
            for (const auto& file : assembly->files) delivered[file.first]=file.second;
            const auto problem = check_requested_code(task.spec,delivered,task.platform=="stm32");
            if (!problem.empty()) add(reasons,"交付内容未满足原始需求："+problem);
        }
    }

    // 1) 所有步骤必须有明确的成功状态；skipped 视为未完成
    for (const auto& s : task.steps) {
        if (s.status == "done") continue;
        std::string title = s.title.empty() ? s.tool : s.title;
        add(reasons, "步骤「" + title + "」" + step_status_text(s.status));
    }

    // 2) 关键步骤必须存在
    std::vector<std::string> required;
    if (task.project_mode) {
        required = {"require_parse", "project_scan", "project_plan",
                    "project_apply", "compile_invoker", "project_export"};
    } else {
        required = {"firmware_codegen", "project_assemble", "file_writer"};
        if (task.platform == "stm32") required.push_back("compile_invoker");
    }
    for (const auto& tool : required) {
        const Step* s = find_step(task, tool);
        if (!s) { add(reasons, "缺少关键步骤 " + tool); continue; }
        if (s->status != "done") add(reasons, "关键步骤 " + tool + " 未完成");
    }

    // 3) 编译结果必须真实成功；STM32 必须达到 artifacts
    const Step* compile = find_step(task, "compile_invoker");
    if (source_delivery && compile && compile->data.is_object() && compile->data.value("errors",0)>0)
        add(reasons,"源码编译或链接检查仍有错误，已保留源码与诊断，请修复后再交付");
    if (compile && compile->status == "done" && !source_delivery) {
        const json& d = compile->data;
        if (!d.is_object() || !d.value("success", false)) {
            std::string err = d.is_object() ? d.value("error", "") : "";
            add(reasons, "编译未通过" + (err.empty() ? "" : "：" + err));
        } else if (task.platform == "stm32") {
            std::string level = d.value("level", "");
            if (level != "artifacts")
                add(reasons, "未达到产物等级（当前 " + (level.empty() ? "unknown" : level) + "）");
        }
        // STM32 必须提供完整的 ELF/HEX/BIN/MAP，并给出合理的 Flash/RAM 占用
        if (task.platform == "stm32" && d.value("level", "") == "artifacts") {
            std::set<std::string> names;
            if (d.contains("artifacts") && d["artifacts"].is_array()) {
                for (const auto& a : d["artifacts"])
                    if (a.is_object() && a.contains("name") && a["name"].is_string())
                        names.insert(a["name"].get<std::string>());
            }
            for (const char* need : {"fw.elf", "fw.hex", "fw.bin", "fw.map"})
                if (!names.count(need)) add(reasons, std::string("缺少产物声明：") + need);
            auto usage_ok = [&](const char* key, const char* label) {
                if (!d.contains(key) || !d[key].is_object()) {
                    add(reasons, std::string("缺少 ") + label + " 占用数据");
                    return;
                }
                long long used = d[key].value("used", -1LL);
                long long limit = d[key].value("limit", 0LL);
                if (used <= 0) add(reasons, std::string(label) + " 占用为 0，构建结果可疑");
                if (limit <= 0 || used > limit)
                    add(reasons, std::string(label) + " 占用超出上限");
            };
            usage_ok("flash", "Flash");
            usage_ok("ram", "RAM");
        }
        // artifacts 列表中的每个文件必须真实存在
        if (d.is_object() && d.contains("artifacts") && d["artifacts"].is_array()) {
            for (const auto& a : d["artifacts"]) {
                std::string name = a.is_object() ? a.value("name", "") : "";
                if (name.empty()) continue;
                if (name.find("..") != std::string::npos || name.find('/') != std::string::npos ||
                    name.find('\\') != std::string::npos) {
                    add(reasons, "构建产物名非法：" + name);
                    continue;
                }
                if (!file_nonempty(output_dir + "/build/" + name))
                    add(reasons, "构建产物缺失：" + name);
            }
        } else if (task.platform == "stm32") {
            add(reasons, "构建未报告产物文件");
        }
    }

    // 4) 交付文件必须真实存在
    if (!file_nonempty(output_dir + "/project.zip"))
        add(reasons, "工程 ZIP 不存在或为空");

    if (source_delivery) {
        const Step* assembled = find_step(task, "project_assemble");
        bool has_source = false, has_guide = false;
        if (assembled) for (const auto& f : assembled->files) {
            const auto& name = f.first;
            auto suffix = [&](const std::string& s) {
                return name.size() >= s.size() && name.compare(name.size() - s.size(), s.size(), s) == 0;
            };
            if (suffix(".c") || suffix(".ino")) has_source |= file_nonempty(output_dir + "/project/" + name);
            if (suffix("README.md")) has_guide |= file_nonempty(output_dir + "/project/" + name);
        }
        if (!has_source) add(reasons, "源码文件未导出");
        if (!has_guide) add(reasons, "README.md 使用说明未导出");
        if(task.spec.contains("assigns") && task.spec["assigns"].is_array() && !task.spec["assigns"].empty()) {
            for(const auto* name:{"wiring.svg","circuit.svg","wiring.md","hardware_connections.json"})
                if(!file_nonempty(output_dir+"/project/"+name))add(reasons,std::string("已确定引脚但缺少图纸交付文件：")+name);
        }
    }

    if (task.project_mode) {
        if (!file_nonempty(output_dir + "/diff.patch")) add(reasons, "修改 Diff 不存在");
        if (!file_nonempty(output_dir + "/CHANGES.md")) add(reasons, "变更清单不存在");
        if (!file_nonempty(output_dir + "/MODIFY_REPORT.md")) add(reasons, "修改报告不存在");

        json changed = json::array();
        if (task.spec.is_object() && task.spec.contains("apply_result") &&
            task.spec["apply_result"].is_object() &&
            task.spec["apply_result"].contains("changed_files")) {
            changed = task.spec["apply_result"]["changed_files"];
        }
        if (!changed.is_array() || changed.empty()) {
            add(reasons, "没有实际修改的文件");
        } else {
            for (const auto& f : changed) {
                std::string rel = f.is_string() ? f.get<std::string>() : "";
                if (rel.empty() || !file_nonempty(output_dir + "/work/" + rel))
                    add(reasons, "修改后的文件不存在：" + (rel.empty() ? "?" : rel));
            }
        }
    }

    if (!reasons.empty()) {
        std::string joined;
        for (size_t i = 0; i < reasons.size() && i < 6; ++i) {
            if (i) joined += "；";
            joined += reasons[i];
        }
        if (reasons.size() > 6) joined += "；…";
        v.ok = false;
        v.reason = joined;
        return v;
    }
    v.ok = true;
    return v;
}

} // namespace mwb
