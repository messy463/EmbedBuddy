#pragma once

#include "common.h"
#include <filesystem>

namespace mwb {

// Each task owns its source snapshot and its editable memory in the task directory.
// Existing exports can supply a read-only source until the first edit is saved.
class SessionMemory {
public:
    explicit SessionMemory(std::filesystem::path root = "output") : root_(std::move(root)) {}
    json list() const;
    json context() const;
    json detail(const std::string& id, int& status) const;
    json update(const std::string& id, const json& body, int& status);
    bool remember(const Task& task);

private:
    std::filesystem::path root_;
};

} // namespace mwb
