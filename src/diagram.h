#pragma once
#include "common.h"
#include <string>
#include <utility>

namespace mwb {

// 根据已分配引脚 assigns（以及 board/spec 中的已知约束）生成纯 SVG。
// 不解析需求、不走原理图助手路径。assigns 为空时两个字符串均为空，调用方应跳过写文件。
std::pair<std::string, std::string> generate_diagrams(const json& assigns,
                                                      const json& board,
                                                      const json& spec = json::object());

std::string generate_wiring_svg(const json& assigns, const json& board,
                                const json& spec = json::object());
std::string generate_circuit_svg(const json& assigns, const json& board,
                                 const json& spec = json::object());

} // namespace mwb
