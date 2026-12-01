# MiniEmbedBuddy 可靠性与安全修复报告

> 本轮：**缺陷修复 + 自动化测试扩充 + 真实 STM32 构建验证**  
> 仓库：https://gitee.com/zhuyuchen922124/qianrushigongchengfuzhuagen  
> 环境：Windows 11 / MinGW g++ 15.2.0 / Arm GNU Toolchain 13.3.1 / STM32CubeF1 V1.8.7 / DeepSeek `deepseek-chat`

---

## 1. 结论

- 修复了 3 类关键缺陷：**任务假成功**、**补丁非原子/互相覆盖**、**工程导入安全边界不足**。
- 回归过程中额外发现并修复：**多实例/跨进程任务 ID 冲突** 与 **ZIP 本地头路径伪造**。
- 最终回归：**13 套测试 / 601 项断言全部通过（0 失败）**。
- 真实 STM32F103C8T6 构建产出 **ELF / HEX / BIN / MAP**，Flash **4352 B** / RAM **1584 B**。
- 未执行项：真机烧录与硬件验证（无 ST-Link 环境，工具本身也不执行烧录）。

---

## 2. 缺陷与修复

### 2.1 任务成功判定（假成功）

**问题**：`execute()` 在超过最大步骤/执行停滞时调用 `mark_remaining_skipped()`，但 `summarize()` 只检查 `failed`，`skipped` 被忽略，任务仍可能被标记 `done`。

**修复**：
- 新增 `src/task_eval.cpp` 纯函数 `evaluate_task_success()`，严格定义成功：
  - 所有步骤必须 `done`；出现 `skipped / pending / running / failed` 均失败；
  - 关键步骤必须存在且完成（生成：`firmware_codegen/project_assemble/file_writer`；STM32 还需 `compile_invoker`；改工程：`require_parse/project_scan/project_plan/project_apply/compile_invoker/project_export`）；
  - STM32 必须 `success=true` 且 `level=artifacts`；
  - STM32 必须声明完整的 `fw.elf / fw.hex / fw.bin / fw.map`，且 Flash/RAM 占用为正、未超上限；
  - 逐个验证 `artifacts` 声明的文件真实存在且非空；
  - `project.zip` 必须真实存在且非空；
  - 改工程任务额外验证 `diff.patch / CHANGES.md / MODIFY_REPORT.md` 与 `apply_result.changed_files` 对应的工作副本文件存在。
- `summarize()` 失败时输出明确原因（如“任务未完成：步骤「…」被跳过；工程 ZIP 不存在或为空”），并写入 `task_fail` 事件。
- 新增测试钩子 `MINIBUDDY_MAX_STEPS`（仅用于验证超限路径）；`MINIBUDDY_MAX_REPLANS` 同步可配。

### 2.2 补丁原子性与冲突

**问题**：`validate_edit_plan()` 只对原始文件逐条校验唯一性；`apply_edit_plan()` 直接在原 `files` 上顺序替换。两个补丁在原始文件上互不重叠，但前一个补丁的替换文本可能使后一个补丁失配/不唯一，造成半应用。

**修复**：
- 校验阶段增加：
  - `find` 非空、唯一、存在；
  - 同文件补丁区间重叠检测（按位置排序后检查 `prev.end > next.start`）；
  - 新增文件路径重复检测。
- 应用阶段改为**staging 原子提交**：
  - 复制 `files` 到 `staged`，逐条应用；
  - 每应用一条，重新校验所有剩余补丁仍唯一存在，提前发现“互相覆盖/干扰”；
  - 任一失败直接返回，原 `files` 不变；
  - 全部成功后才 `files = std::move(staged)`。
- 新增文件路径统一 `safe_rel_path` 规范化后再写入。

### 2.3 工程导入安全

**问题**：目录条目被误判；路径校验未覆盖 Windows 保留名/ADS/尾随点；ZIP 符号链接与压缩炸弹未在解压前拦截；`tar` 兜底使用本地头文件名，存在“中央目录安全、本地头穿越”的绕过风险；目录导入未拒绝符号链接。

**修复**：
- `safe_rel_path()` 增加：Windows 保留名（`CON/PRN/AUX/NUL/COM1..9/LPT1..9`，含带扩展名）、`:`（NTFS ADS）、`<>:"|?*`、尾随 `.`/空格、空路径段。
- ZIP 中央目录阶段：
  - 拒绝 ZIP64；
  - 条目数 ≤3000；
  - 解压后总大小 ≤200MB（压缩炸弹预检）+ 导入后 ≤100MB；
  - 拒绝 Unix 符号链接条目（外部属性 mode `0xA000`）；
  - 拒绝重复条目名；
- **本地头二次校验**：逐条读取 local header 文件名，必须通过同样路径校验且与中央目录一致，防止 tar 兜底被伪造本地头绕过。
- 解压后再次扫描符号链接并拒绝；目录导入 `copy_tree()` 拒绝符号链接（文件与根目录）。
- 只允许普通文件/目录：拒绝 FIFO、设备文件等 Unix 特殊模式。
- 解压后逐文件核对实际大小与中央目录声明，发现“声明很小、实际很大”的压缩炸弹即删除并拒绝。
- 明确边界：**导入工程不会执行 CMake/Make/Keil 脚本**；STM32 构建固定走受控 `arm-direct`，只把源码交给 `arm-none-eabi-gcc`。

### 2.4 回归中额外发现

| 问题 | 修复 |
|------|------|
| 多个服务实例共享 `output/`，各自启动时只扫描一次序号，可能生成相同 `task_N`（后启动实例覆盖先前任务目录，造成“工作副本莫名存在”） | ID 分配改为 `create_directory` **原子占位**（跨进程也不会拿到同一 ID），冲突则递增 |
| ZIP 中央目录合法但本地头为 `../evil.c` 时，tar 可能按本地头解压 | 本地头文件名二次校验并与中央目录比对 |
| 成功判定只校验“有产物”，未校验 ELF/HEX/BIN/MAP 完整性与 Flash/RAM 合理性 | 要求四件套齐全、占用为正且不超上限 |
| `final_integration` 在等待 `waiting_confirm` 时按终态轮询，白等 300s | 增加 `wait_confirm` 选项，确认前立即返回，回归耗时显著下降 |

---

## 3. 变更文件

| 文件 | 变更 |
|------|------|
| `src/task_eval.h/.cpp` | 新增严格成功判定纯函数 |
| `src/agent.cpp/.h` | `summarize` 接入判定；max steps env；任务/工程 ID 冲突安全分配 |
| `src/project.cpp` | 补丁重叠检测、staging 原子应用、路径安全强化、ZIP 符号链接/炸弹/本地头校验、目录符号链接拒绝 |
| `src/build.cpp` | `MINIBUDDY_NO_AI_REPAIR` 测试钩子（验证修复不可用必须失败） |
| `src/tools.cpp` | `MINIBUDDY_FAIL_EXPORT` 测试钩子（验证导出失败不得 done） |
| `build.sh` | 加入 `src/task_eval.cpp` |
| `tests/test_task_eval.cpp` | 新增 18 项成功判定单测 |
| `tests/test_project.cpp` | 新增路径安全、补丁重叠/干扰/回滚、重复新文件等 22 项 |
| `tests/robustness_regression.py` | 新增 41 项缺陷/安全回归 |

---

## 4. 测试矩阵（13 套 / 601 项）

| # | 测试 | 用例 | 结果 |
|---|------|------|------|
| 1 | `tests/test_core.cpp` | 14 | PASS |
| 2 | `tests/test_build.cpp --llm` | 53 | PASS |
| 3 | `tests/test_periph.cpp` | 80 | PASS |
| 4 | `tests/test_project.cpp` | 58 | PASS |
| 5 | `tests/test_task_eval.cpp` | 18 | PASS |
| 6 | `tests/integration_test.py` | 15 | PASS |
| 7 | `tests/build_acceptance.py` | 35 | PASS |
| 8 | `tests/periph_acceptance.py` | 92 | PASS |
| 9 | `tests/project_acceptance.py` | 48 | PASS |
| 10 | `tests/agent_build_fix_test.py` | 11 | PASS |
| 11 | `tests/final_integration.py` | 90 | PASS |
| 12 | `tests/robustness_regression.py` | 41 | PASS |
| 13 | `tests/studio_e2e.mjs` | 46 | PASS |
| | **合计** | **601** | **0 失败** |

### 新增覆盖点

**`test_task_eval`**：正常生成、skipped、pending、STM32 缺编译、编译失败、等级不足、产物缺失、缺 ZIP、缺 ELF/HEX/BIN/MAP 声明、Flash/RAM 异常、Arduino 语法降级、工程修改成功/缺报告/修改文件缺失、导出失败。

**`test_project` 新增**：`CON`/`aux.c`/`COM1.txt`、ADS、尾随点/空格、UNC、非法字符；补丁区间重叠；顺序应用互相干扰；失败后原文件逐字节不变；重复新增文件。

**`robustness_regression`**：
- ZIP：目录条目正常导入、`../`、保留名、ADS、尾随点/空格、重复条目、符号链接、FIFO 特殊文件、实际大小伪造、本地头穿越、本地头与中央目录不一致、声明 300MB 压缩炸弹；
- 超最大步骤 → `failed` + `limit_reached` + 无 ZIP；
- 修改成功但导出失败 → `failed` + 无 ZIP + 工作副本仍在；
- 编译失败且 AI 修复不可用 → `failed`、`success=false`、无产物、无 ZIP。

---

## 5. 异常场景实测

| 场景 | 实测结果 | 证据 |
|------|----------|------|
| 任务超出最大执行步骤 | `failed`；摘要「任务未完成：步骤…被跳过…」；事件含 `limit_reached`；无 ZIP | `robustness_regression` B，服务 8111 |
| DAG 无法继续（skipped/pending/依赖失败） | 判定函数与执行摘要均为失败，不会 done | `test_task_eval` + `mark_remaining_skipped` + `final_integration` 取消/失败用例 |
| 多个补丁冲突 | 重叠补丁校验失败；顺序干扰在 staging 阶段失败；原文件零修改 | `test_project` T5c |
| 编译工具链不存在 | 任务 `failed`；编译步骤失败；等级不伪造；无产物 | `agent_build_fix_test` B（8091） |
| DeepSeek API Key 缺失 | 生成任务仍可规则引擎完成；改工程明确失败且工程未动 | `final_integration` E（8097） |
| 编译失败且 AI 修复失败 | `failed`；`compile.success=false`；`level=none`；无工件、无 ZIP | `robustness_regression` D（8113，task_219） |
| ZIP 不安全路径/符号链接/炸弹 | 全部 422 拒绝，未落盘 | `robustness_regression` A；`test_project` |
| 修改成功但最终导出失败 | `failed`；摘要说明导出失败；无 ZIP；工作副本保留 | `robustness_regression` C（8112，task_218） |
| 用户主动取消 | `cancelled`；无 ZIP；前端/事件状态一致 | `final_integration` D |

---

## 6. 真实 STM32 构建产物（task_257）

输入：`使用 STM32F103C8T6 读取 DHT11 温湿度，大于 35℃ 开启蜂鸣器报警，输出完整 HAL 工程，给出引脚接线说明`
验证等级：`artifacts`；构建尝试 1 次；AI 修复 0 轮。

| 产物 | 大小 |
|------|------|
| `fw.elf` | 804,024 B |
| `fw.hex` | 12,330 B |
| `fw.bin` | 4,352 B |
| `fw.map` | 139,274 B |

`arm-none-eabi-size fw.elf`：

```
   text    data     bss     dec     hex filename
   4332      20    1572    5924    1724 fw.elf
```

- Flash 占用：**4352 B / 65536 B（6.6%）**
- RAM 占用：**1584 B / 20480 B（7.7%）**
- 构建报告：`output/task_257/build/build_report.md`
- 构建日志：`output/task_257/build/build_log.txt`
- 工程 ZIP：`output/task_257/project.zip`

> 说明：工具不执行烧录；报告明确标注「未烧录 / 未真机验证」。

### 6.1 干净克隆交付验证

为确认“仓库本身”可交付，而不是依赖当前工作区的未跟踪文件，执行了独立克隆验证：

```bash
git clone . output/_delivery_check
cd output/_delivery_check
bash build.sh                         # 退出码 0
PORT=8120 MINIBUDDY_NO_LLM=1 ./minibuddy.exe
```

实测结果：

| 检查 | 结果 |
|------|------|
| 克隆文件数（不含 .git） | 66，`include/`、`frontend/`、`data/sample_project/`、`tests/fixtures/`、文档齐全 |
| 编译 | `build.sh` 退出码 0，生成 `minibuddy.exe` |
| Studio 首页 | HTTP 200，9,982 字节，含 `MiniEmbedBuddy Studio` |
| 静态资源 | `/static/js/app.js` HTTP 200 |
| 无 Key 降级 | `/api/config` 返回 `enabled=false, has_key=false` |
| 生成任务 | `done`，`artifacts`，Flash 2796 B / RAM 1584 B，四个产物与 ZIP 均存在 |
| 样例工程导入 | `ok=true`，识别 STM32F103C8T6 / cmake / 7 个文件 |

> 该验证覆盖“干净克隆 → 构建 → 启动 → 生成 → 导入”；不包含本机 `config.json`、`output/` 和测试产物。

---

## 7. 实际通过 / 失败 / 未执行

### 实际通过

- 上述 13 套测试、601 项断言全部通过（退出码 0）。
- 真实工具链构建、AI 修复、ZIP 交付、回滚、Studio 浏览器 E2E 均通过。

### 本次运行中的失败记录（已定位/已解决，非隐藏）

| 现象 | 原因 | 处理 |
|------|------|------|
| `test_build --llm` 首次 50/53：3 项“AI 修复后构建成功”失败 | DeepSeek 当次返回了不可应用的补丁（LLM 非确定性），非代码缺陷 | 立即重跑，53/53 通过；未修改断言 |
| `project_acceptance` 首次 47/48：“不合理需求未创建工作副本” | 多实例共享 `output/` 导致 `task_N` 冲突，复用了其它任务遗留的 `work/` | 修复 ID 分配（冲突检测）后重跑 48/48 |
| `robustness_regression` 首次 36/37：“本地头与中央目录不一致”未按预期文案拒绝 | 实际先命中“本地头不安全路径”拒绝（更严格），测试文案过窄 | 拆分两个用例（本地头穿越 / 安全名不一致），断言真实错误类别，重跑 37/37 |

### 因环境缺失未执行

- 无。本机已具备：Arm GNU Toolchain、STM32CubeF1、Python 3.14、pypdf 7.0.1、Edge、DeepSeek Key。

### 需要真机才能验证

- HEX 烧录后的实际 LED 闪烁、串口输出、启动信息。
- 复位/掉电/时钟抖动等硬件时序。
- ST-Link/OpenOCD 下载与调试。

---

## 8. 剩余风险

1. **tar 兜底解压**：中央目录 + 本地头双重校验、解压后符号链接扫描，但仍依赖系统 `bsdtar` 的 ZIP 实现；对极端畸形 ZIP 的解析差异仍可能存在。
2. **ZIP64 不支持**：大文件/超多条目 ZIP 会被明确拒绝，而不是静默失败。
3. **符号链接一律拒绝**：安全优先，可能影响包含符号链接的正常仓库导入。
4. **LLM 非确定性**：修复/规划可能偶发不可应用补丁；已有重试与失败原因，但无法保证一次成功。
5. **测试钩子**：`MINIBUDDY_MAX_STEPS / NO_AI_REPAIR / FAIL_EXPORT` 仅为验收注入，正常使用不应设置；建议后续用编译期开关隔离。
6. **未做恶意源码静态扫描**：导入工程不会执行其构建脚本，但源码仍会交给编译器；资源上限与路径隔离已做，未集成杀毒/沙箱。
7. **仅 Windows**：WinHTTP/CreateProcessW 依赖。
8. **不烧录、不真机验证**：与产品定位一致，报告如实标注。

---

## 9. 复现命令与退出码

```bash
# 0) 构建（确保服务已关闭）
taskkill /IM minibuddy.exe /F
bash build.sh                      # 退出码 0

# 1) C++ 单测/集成
g++ -std=c++17 -O1 -static -Isrc -Iinclude tests/test_core.cpp -o tests/test_core.exe && ./tests/test_core.exe                              # 14/14, 0
g++ -std=c++17 -O1 -static -Isrc -Iinclude tests/test_build.cpp src/build.cpp src/llm.cpp src/tools.cpp src/diagram.cpp src/periph.cpp src/project.cpp -o tests/test_build.exe -lws2_32 -lwinhttp && ./tests/test_build.exe --llm   # 53/53, 0
g++ -std=c++17 -O1 -static -Isrc -Iinclude tests/test_periph.cpp src/periph.cpp src/build.cpp src/llm.cpp -o tests/test_periph.exe -lws2_32 -lwinhttp && ./tests/test_periph.exe                      # 80/80, 0
g++ -std=c++17 -O1 -static -Isrc -Iinclude tests/test_project.cpp src/project.cpp src/build.cpp src/llm.cpp -o tests/test_project.exe -lws2_32 -lwinhttp && ./tests/test_project.exe                # 58/58, 0
g++ -std=c++17 -O1 -static -Isrc -Iinclude tests/test_task_eval.cpp src/task_eval.cpp -o tests/test_task_eval.exe && ./tests/test_task_eval.exe                                                     # 18/18, 0

# 2) 启动服务
./minibuddy.exe

# 3) Python 验收 / 浏览器 E2E
python tests/integration_test.py        # 15/15, 0
python tests/build_acceptance.py        # 35/35, 0
python tests/periph_acceptance.py       # 92/92, 0
python tests/project_acceptance.py      # 48/48, 0
python tests/agent_build_fix_test.py    # 11/11, 0
python tests/final_integration.py       # 90/90, 0
python tests/robustness_regression.py   # 41/41, 0
node tests/studio_e2e.mjs               # 46/46, 0
```

**可复现缺陷验证**：

- 超步数：`set MINIBUDDY_MAX_STEPS=2` 启动独立服务 → 任意生成任务 → 状态必须 `failed`，无 ZIP。
- 导出失败：`set MINIBUDDY_FAIL_EXPORT=1` → 改工程确认 → 状态必须 `failed`，无 ZIP。
- 修复不可用：`set MINIBUDDY_INJECT_FAULT=1` + `set MINIBUDDY_NO_AI_REPAIR=1` → 生成任务必须 `failed`、无产物。
- 补丁冲突：`tests/test_project.exe` T5c 段。

---

## 10. 提交记录

本轮变更提交见 `git log --oneline`（提交信息：`可靠性修复：严格任务成功判定、补丁原子性、导入安全与回归测试`）。

```bash
git log --oneline -5
git diff <上一提交>..HEAD --stat
```

---

## 11. 结论与建议

关键缺陷已修复，成功状态现在以**真实步骤状态 + 真实产物文件 + 真实编译结果**为准，不再出现“超限/停滞/导出失败却标记成功”。导入侧对路径、符号链接、压缩炸弹与本地头伪造做了多层校验。

建议后续迭代（非本轮范围）：
1. 用 libarchive 静态链接替代系统 `bsdtar`，消除外部解压差异；
2. 将测试钩子改为编译期开关；
3. 引入源码静态扫描（如 clang-tidy）与 SBOM，进一步降低导入风险；
4. 在真实 STM32F103 板卡上完成烧录/串口验证，补齐“真机”测试列。
