#pragma once
// 本地文件夹读写 API（Studio 真 IDE 的底层）
// 安全模型：浏览/读取只读放开；任何写操作（写文件/建目录/重命名/删除）必须显式给出
// root（工作区根目录），且目标路径规范化后必须落在 root 之内，系统目录一律拒绝。

#include "httplib.h"

namespace mwb {
namespace fsapi {

void register_routes(httplib::Server& svr);

} // namespace fsapi
} // namespace mwb
