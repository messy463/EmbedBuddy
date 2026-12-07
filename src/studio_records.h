#pragma once
#include "common.h"
#include "httplib.h"
#include "llm.h"
#include <filesystem>
#include <fstream>
#include <mutex>
#include <chrono>

namespace mwb {
inline void register_studio_records(httplib::Server& server) {
    namespace fs = std::filesystem;
    static std::mutex mutex;
    auto respond = [](httplib::Response& res, const json& data, int code = 200) {
        res.status = code;
        res.set_content(data.dump(), "application/json; charset=utf-8");
    };
    auto latest = [](const fs::path& dir) {
        int version = 0;
        if (fs::exists(dir)) for (const auto& e : fs::directory_iterator(dir)) {
            if (e.path().extension() != ".json") continue;
            try { version = std::max(version, std::stoi(e.path().stem().string())); } catch (...) {}
        }
        return version;
    };
    auto read = [](const fs::path& dir, int revision) {
        std::ifstream file(dir / (std::to_string(revision) + ".json"), std::ios::binary);
        return json::parse(file);
    };
    server.Get("/api/sessions", [=](const httplib::Request&, httplib::Response& res) {
        std::lock_guard<std::mutex> lock(mutex);
        json rows = json::array();
        fs::path root("output/studio/sessions");
        if (fs::exists(root)) for (const auto& e : fs::directory_iterator(root)) {
            if (!e.is_directory()) continue;
            try {
                auto item = read(e.path(), latest(e.path()));
                item.erase("messages"); item.erase("summary"); rows.push_back(item);
            } catch (...) {}
        }
        respond(res, rows);
    });
    server.Post("/api/sessions", [=](const httplib::Request& req, httplib::Response& res) {
        std::lock_guard<std::mutex> lock(mutex);
        try {
            auto body = json::parse(req.body);
            if (!body.is_object()) throw std::runtime_error("invalid");
            auto stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            std::string id = "session_" + std::to_string(stamp);
            fs::path dir = fs::path("output/studio/sessions") / id;
            for (int n = 1; fs::exists(dir); ++n) {
                id = "session_" + std::to_string(stamp) + "_" + std::to_string(n);
                dir = fs::path("output/studio/sessions") / id;
            }
            fs::create_directories(dir);
            json item{{"id", id}, {"title", body.value("title", "新会话")}, {"messages", json::array()},
                {"summary", ""}, {"revision", 1}, {"updated_at", stamp}};
            std::ofstream out(dir / "1.json", std::ios::binary);
            out << item.dump(2); out.close();
            if (!out) throw std::runtime_error("write");
            respond(res, item, 201);
        } catch (...) { respond(res, {{"error", "无法创建会话"}}, 400); }
    });
    server.Get(R"(/api/sessions/(session_[0-9_]+))", [=](const httplib::Request& req, httplib::Response& res) {
        std::lock_guard<std::mutex> lock(mutex);
        try {
            fs::path dir = fs::path("output/studio/sessions") / req.matches[1].str();
            int revision = latest(dir);
            if (req.has_param("revision")) revision = std::stoi(req.get_param_value("revision"));
            respond(res, read(dir, revision));
        } catch (...) { respond(res, {{"error", "找不到会话版本"}}, 404); }
    });
    server.Put(R"(/api/sessions/(session_[0-9_]+))", [=](const httplib::Request& req, httplib::Response& res) {
        std::lock_guard<std::mutex> lock(mutex);
        try {
            if (req.body.size() > 8 * 1024 * 1024) { respond(res, {{"error", "会话超过8MB"}}, 413); return; }
            auto patch = json::parse(req.body);
            fs::path dir = fs::path("output/studio/sessions") / req.matches[1].str();
            int version = latest(dir);
            if (!version) { respond(res, {{"error", "会话不存在"}}, 404); return; }
            if (patch.at("revision") != version) { respond(res, {{"error", "会话已更新，请重新打开最新版"}}, 409); return; }
            auto item = read(dir, version);
            for (auto key : {"title", "summary"}) if (patch.contains(key)) {
                if (!patch[key].is_string()) throw std::runtime_error("type");
                item[key] = patch[key];
            }
            if (patch.contains("messages")) {
                if (!patch["messages"].is_array()) throw std::runtime_error("messages");
                for (const auto& m : patch["messages"]) {
                    if (!m.is_object() || !m.at("text").is_string() || !m.at("role").is_string())
                        throw std::runtime_error("message");
                }
                item["messages"] = patch["messages"];
            }
            item["revision"] = version + 1;
            item["updated_at"] = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            auto tmp = dir / "pending.tmp";
            std::ofstream out(tmp, std::ios::binary);
            out << item.dump(2); out.close();
            if (!out) throw std::runtime_error("write");
            fs::rename(tmp, dir / (std::to_string(version + 1) + ".json"));
            respond(res, item);
        } catch (...) { respond(res, {{"error", "保存失败，请检查会话字段和磁盘权限"}}, 400); }
    });
    server.Post("/api/studio/summary", [=](const httplib::Request& req, httplib::Response& res) {
        try {
            auto body = json::parse(req.body);
            auto content = body.at("content").get<std::string>();
            if (content.empty() || content.size() > 120000) {
                respond(res, {{"error", "总结内容需要在1至120000字节之间"}}, 400); return;
            }
            if (!LlmClient::enabled()) { respond(res, {{"error", "请先在顶部 API 配置中连接模型，再生成总结"}}, 503); return; }
            auto summary = LlmClient::summarize_text(content);
            if (!summary) { respond(res, {{"error", "总结生成失败，请检查模型连接后重试"}}, 502); return; }
            respond(res, {{"summary", *summary}});
        } catch (...) { respond(res, {{"error", "总结请求格式不正确"}}, 400); }
    });
}
}
