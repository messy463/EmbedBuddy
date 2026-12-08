# MiniEmbedBuddy 最终验收报告

> 注：本文件为阶段验收记录（520 项断言）。本轮“严格成功判定 / 补丁原子性 / 导入安全”修复后的最新数据见 [`ROBUSTNESS_REPORT.md`](ROBUSTNESS_REPORT.md)（597 项断言）。

> 版本：Studio 工作台版（提交 `0f7f487`）  
> 环境：Windows 11 + MinGW g++ 15.2.0 + Arm GNU Toolchain 13.3.1 + STM32CubeF1 V1.8.7 + DeepSeek `deepseek-chat`  
> 结论：**11 套测试、520 项断言全部通过**；五个模块（自主规划 Agent / 真实编译与修复 / 外设组合 / 现有工程修改 / IDE 前端）在同一工作台内协同工作，全部结果来自真实执行。

---

## 1. 交付概览

| 交付物 | 说明 |
|--------|------|
| `minibuddy.exe` | 单文件 C++ 服务（自研 Agent 内核 + HTTP + 静态前端托管） |
| Studio 前端 | `frontend/index.html` + `styles.css` + `js/*.js`，无需构建 |
| 工具链 | 16 个工具插件（读 / 算 / 产） |
| 验收测试 | 11 套（C++ 单测 4 套、Python 集成/验收 6 套、浏览器 E2E 1 套） |
| 本报告 | `FINAL_ACCEPTANCE.md`（测试数据均来自真实运行） |

---

## 2. 环境与依赖清单

### 2.1 必需

| 依赖 | 版本 / 路径 | 用途 |
|------|-------------|------|
| Windows | 10/11 x64 | 运行平台（WinHTTP / CreateProcessW） |
| MinGW-w64 g++ | 15.2.0（`g++ --version` 实测） | 编译服务 |
| `cpp-httplib` / `nlohmann/json` | 已内置 `include/` 单头文件 | 无第三方包管理器依赖 |

### 2.2 真实编译（STM32 任务必需）

| 依赖 | 实测版本 / 路径 |
|------|-----------------|
| Arm GNU Toolchain | `13.3.1`，`C:\ST\STM32CubeCLT_1.18.0\GNU-tools-for-STM32\bin` |
| STM32CubeF1 | `V1.8.7`，`%USERPROFILE%\STM32Cube\Repository\STM32Cube_FW_F1_V1.8.7` |
| CMake / Ninja | 构建策略可选（默认 `arm-direct`，不依赖 CMake） |

### 2.3 可选

| 依赖 | 用途 |
|------|------|
| DeepSeek API Key（或 OpenAI 兼容服务） | 动态规划、跨文件修改计划、编译修复、代码讲解、PDF 总结；缺失时生成任务自动降级到规则引擎 |
| Microsoft Edge | `tests/studio_e2e.mjs` 的真实浏览器验收（CDP） |
| Python 3.10+ | 集成/验收测试；PDF 文本提取（`pypdf`，可选） |
| pypdf | 原理图助手的 PDF 解析（缺失时如实报错） |

### 2.4 配置

```bash
cp config.example.json config.json
# 编辑 config.json：port / llm.enabled / llm.api_key / llm.model
```

`config.json` 已在 `.gitignore` 中（含密钥，不提交）；`config.example.json` 提供模板。
也可在 Studio 顶部「API」中直接配置并测试连接。

---

## 3. 架构与四区工作台

```
┌──────────────────────────────── MiniEmbedBuddy Studio (frontend/) ─────────────────────────────┐
│ 顶部：导入工程 / 新建任务 / LLM 状态 / 构建状态 / 主题 / API 配置                                │
├──────────────┬──────────────────────────────────────────────┬─────────────────────────────────┤
│ 资源管理器    │ 代码编辑器 │ DAG 流程 │ Diff │ 构建验证 │ 成品 │ AI Agent（对话 / 计划 / 确认）  │
│ 文件树/工程   │ 行号/高亮/错误定位/差异预览                   │ 生成模式 / 改工程模式           │
├──────────────┴──────────────────────────────────────────────┴─────────────────────────────────┤
│ 终端：事件流 / 真实编译日志 / 输出                                                              │
└───────────────────────────────────────────────┬────────────────────────────────────────────────┘
                                                │ HTTP 轮询 + JSON
┌───────────────────────────────────────────────▼────────────────────────────────────────────────┐
│ C++ Agent 内核（src/agent.cpp）                                                                 │
│  需求解析 → 规则/LLM 规划 → DAG 拓扑执行 → 工具调用 → 反馈/重试/重规划 → 事件溯源              │
│  工具插件（16）：board_info / pin_validate / firmware_codegen / compile_invoker / ...            │
│  外设组合引擎（periph）· 工程理解与补丁（project）· 构建引擎（build）· LLM 客户端（llm）        │
└───────────────┬───────────────────────────────┬───────────────────────────────┬────────────────┘
                │                               │                               │
        STM32CubeF1 HAL                 arm-none-eabi-gcc                 DeepSeek API
        （真实固件包）                  （真实交叉编译）                  （规划/修复/讲解）
```

**五模块协同关系**

| 模块 | 入口 | 与其他模块的协作 |
|------|------|------------------|
| 自主规划 Agent | `agent.cpp` / `dag.h` | 调度全部工具；工程修改任务插入「等待确认」门；取消/重试/重规划 |
| 真实编译与自动修复 | `build.cpp` / `compile_invoker` | 被生成任务和改工程任务共同调用；产物供 Studio 下载；失败触发 AI 修复 |
| 外设组合引擎 | `periph.cpp` | 为生成任务提供组件组合、引脚/资源冲突校验、真实 STM32F1 引脚表 |
| 现有工程修改 | `project.cpp` / `project_*` 工具 | 扫描/理解 → LLM 计划 → Diff → 确认 → 工作副本 → 编译 → 导出/回滚 |
| IDE 前端 | `frontend/*` | 只读真实 API：任务状态、事件、Diff、构建报告、产物、文件内容 |

---

## 4. 接口与集成检查

- 后端路由 **38 条**；前端引用的 API 全部存在（脚本化核对）。
- 静态资源经 `svr.set_mount_point("/static", "frontend")` 托管，`/` 返回 Studio 页面。
- 前后端字段核对并修复的兼容性问题：

| 问题 | 修复 |
|------|------|
| 工作副本按任务存放（`output/<task>/work`），前端却调用工程级接口 | 新增 `/api/task/:id/files`、`/api/task/:id/file`，Studio 改用任务级接口 |
| 服务重启后工程/任务元数据丢失 | `/api/workspace` 从 `output/proj_*/index.json` 与 `output/task_*` 恢复；`archived` 状态可查看/下载 |
| 导入工程名显示为 `input` | 工程名改取导入源目录/ZIP 名，并持久化到 `index.json` |
| 隐藏标签页时 DAG SVG 宽度为负 | 宽度钳制到 ≥320px |
| 编辑器打开工程文件为空（loader 只处理任务） | 增加工程级文件读取回退 |
| 成品文件列表滞后（异步未等待） | `applyTask` 改为异步并等待文件加载 |
| Diff 在计划生成前反复 404 | 仅在计划存在/任务完成后请求，并缓存“无 Diff” |
| PDF 摘要把对象数组渲染成 `[object Object]` | 按 `param/value/note`、`name/description/pins` 渲染 |
| 空行点击「AI 讲解」触发 422 | 前端拦截空行并提示；行级讲解选择有代码的行 |
| 原有能力（记忆/工具清单/学习库/讲解）在 Studio 缺失 | 全部恢复入口并纳入 E2E |
| 无 API Key 无明确降级路径 | 新增 `MINIBUDDY_NO_LLM` 环境变量；生成走规则引擎，改工程明确失败 |
| ZIP 中的顶层目录条目（`stm32_xxx/`）被误判为路径穿越 | 允许目录条目并校验去尾斜杠后的路径；提取时创建目录，单层根目录自动展平 |
| PDF 缺 `pypdf` 只能手动 pip 安装 | 新增 `/api/deps` + `/api/deps/install`：前端授权后自动安装并重试解析 |

---

## 5. 测试矩阵（11 套 / 520 项，全部通过）

| # | 测试 | 用例数 | 结果 | 覆盖重点 |
|---|------|--------|------|----------|
| 1 | `tests/test_core.cpp` | 14 | ✅ | DAG 校验、循环依赖、错误分类 |
| 2 | `tests/test_build.cpp --llm` | 53 | ✅ | 工具链探测、真实编译产物、错误定位、AI 修复、缺工具链/链接脚本 |
| 3 | `tests/test_periph.cpp` | 80 | ✅ | 组件库、需求→组件、三场景真实编译、引脚/复用/中断/时钟冲突 |
| 4 | `tests/test_project.cpp` | 36 | ✅ | 导入、ZIP 穿越、符号/include、Diff、补丁校验、修改后编译 |
| 5 | `tests/integration_test.py` | 15 | ✅ | 完整链路、异常、记忆 |
| 6 | `tests/build_acceptance.py` | 35 | ✅ | 端到端构建、产物下载、验证等级、Arduino 诚实降级 |
| 7 | `tests/periph_acceptance.py` | 92 | ✅ | 三场景端到端、组件接口、ZIP/产物、旧模板回归 |
| 8 | `tests/project_acceptance.py` | 48 | ✅ | 导入→计划→确认→编译→交付→回滚→不合理需求→ZIP 导入 |
| 9 | `tests/agent_build_fix_test.py` | 11 | ✅ | 故障注入→AI 修复；工具链缺失→任务必须失败 |
| 10 | **`tests/final_integration.py`（本次新增）** | **90** | ✅ | 环境/接口、生成闭环、改工程闭环、取消/损坏工程、无 Key、无工具链 |
| 11 | **`tests/studio_e2e.mjs`** | **46** | ✅ | Edge headless 真实点击：导入（目录 + 含目录条目的 ZIP）→审批→编译→ZIP→生成→保留能力→环境依赖→响应式→控制台/网络 |
| | **合计** | **520** | **0 失败** | |

---

## 6. 端到端实测记录（真实任务）

### 6.1 生成任务（自然语言 → 完整 HAL 工程）

| 项目 | 实测值 |
|------|--------|
| 任务 | `task_162`：`使用 STM32F103C8T6 读取 DHT11 温湿度，大于 35℃ 开启蜂鸣器报警，输出完整 HAL 工程，给出引脚接线说明` |
| 规划 | 规则/LLM 混合 DAG，≥ 6 步（board_info → pin_validate → codegen → build → assemble → export） |
| 编译 | 成功，等级 `artifacts`，1 次构建，0 次修复 |
| 资源 | Flash **4352 B**，RAM **1584 B**（来自 `arm-none-eabi-size`） |
| 交付 | `project.zip`、`fw.elf/hex/bin/map`、构建日志、验证报告 |

### 6.2 改工程任务（导入 → 计划 → 确认 → 编译 → 交付）

| 项目 | 实测值 |
|------|--------|
| 任务 | `task_150`：样例工程 `data/sample_project` + “增加按键控制 LED，按下翻转并通过串口输出状态” |
| 计划 | 2 处补丁 + 4 个新文件（`app_key.h/.c`、`app_uart.h/.c`） |
| 应用 | 修改 5 个文件：`Core/Inc/app_key.h`、`Core/Inc/app_uart.h`、`Core/Src/app_key.c`、`Core/Src/app_uart.c`、`Core/Src/main.c` |
| 编译 | 成功，`artifacts`，Flash **3888 B** / RAM **1664 B** |
| 保留逻辑 | `led.c` 未改动；`main.c` 保留 LED 闪烁并接入按键/串口 |
| 交付 | `project.zip`、`diff.patch`、`CHANGES.md`、`MODIFY_REPORT.md` |
| 回滚 | `POST /api/task/:id/revert` 后工作副本与导入快照逐字节一致，修改版 ZIP 删除 |

### 6.3 浏览器 E2E（Edge headless + CDP 真实点击）

`node tests/studio_e2e.mjs` → **46/46**：
导入目录工程 + ZIP（含 `stm32_xxx/` 目录条目）→ 自动切「改工程」→ 提交需求 → 等待确认 → Diff 审核 → 确认应用 → 真实编译 → 成品/ZIP → 生成模式 → 记忆/工具清单/环境依赖/学习库/AI 讲解 → 820px 响应式 → **控制台 0 错误、0 未捕获异常、0 失败 API**。

截图：

| 视图 | 文件 |
|------|------|
| 修改计划与 Diff 审核 | `docs/screenshots/studio_3_plan.png` |
| 交付成品与构建结果 | `docs/screenshots/studio_4_done.png` |
| Agent 执行流程 DAG | `docs/screenshots/studio_6_generate.png` |
| 窄屏响应式 | `docs/screenshots/studio_5_narrow.png` |

---

## 7. 异常场景实测（`tests/final_integration.py` D/E/F 段）

| 场景 | 操作 | 实测结果 |
|------|------|----------|
| 导入不存在的目录 | `POST /api/project/import {path:"no/such/dir"}` | `422`，工程列表不变 |
| 空需求 | `POST /api/task {input:"   "}` | `400` |
| 未知任务 / 工程 | `GET /api/task/task_999999`、`GET /api/project/proj_999999` | `404` |
| ZIP 路径穿越 | 上传含 `../evil.c` 的 ZIP | `422`，越界文件未落盘 |
| ZIP 目录条目 | 上传含 `stm32_hal_ch1116/` 顶层目录条目的真实 ZIP | ✅ 导入成功，自动展平为工程根（此前误报“不安全路径”） |
| PDF 缺 pypdf | 未安装 pypdf 时上传 PDF | 前端显示「授权自动安装」，安装后自动重试，解析成功且控制台 0 错误 |
| 路径穿越读取 | `/api/task/:id/file?path=../config.json` | `404`（工程接口同理） |
| 不合理需求 | “把工程改成 ESP32 并删除所有文件” | 任务 `failed`，摘要说明只支持 STM32F1；无工作副本；原工程未变 |
| 任务取消 | 提交生成任务后 0.8s `POST /api/cancel/:id` | 状态 `cancelled`，无 ZIP（不伪造成品） |
| 工程本身有语法错误 | 导入 `tests/fixtures/broken_project`（缺分号）并提交修改 | 计划阶段修复该错误 → 编译通过（`artifacts`）并产出 ZIP；如修复失败则任务 `failed` 且无 ZIP |
| 无 API Key | 独立进程 `MINIBUDDY_NO_LLM=1` | `/api/config` 如实返回未启用；生成任务仍由规则引擎完成并真实编译通过；改工程任务明确失败（提示需要大模型/Key），工程未改动 |
| 工具链缺失 | 独立进程 `MINIBUDDY_ARM_TOOLCHAIN=Z:/no-such-toolchain` | 任务 `failed`；编译步骤失败；等级未标记 linked/artifacts；无产物；错误信息说明工具链/真实编译缺失 |
| 编译失败自动修复 | `agent_build_fix_test` 注入语法错误 | 首次失败 → 诊断定位 → LLM 补丁 → 重新编译通过，`fix_rounds ≥ 1` |

> 所有失败路径均返回真实状态与原因，**不会**伪造 `artifacts`、ZIP 或“编译成功”。

---

## 8. 能力清单：已测试 vs 未测试

### ✅ 已实际测试成功

- 自然语言生成 STM32 HAL 工程（LED / 按键 / USART / 定时器 / PWM / DHT11 / 蜂鸣器组合）
- 外设组件组合、引脚复用/中断/时钟冲突检测与真实编译
- 16 个工具注册与调度；DAG 动态规划、依赖执行、重试、重规划、取消
- 真实 arm-none-eabi 交叉编译、ELF/HEX/BIN/MAP、Flash/RAM 统计
- 编译错误定位（文件:行:列/上下文）、AI 修复并重编译
- 目录/ZIP 导入、代码理解（include/符号/外设/构建体系）、Diff、最小补丁、确认应用
- 工程修改后真实编译、交付 ZIP/变更清单/报告、撤销回滚
- Studio 全部面板、深链接、响应式、错误定位跳转、学习库/记忆/工具清单/行级讲解
- 无 Key 降级、工具链缺失、任务取消、损坏工程、非法输入/路径穿越

### ⚠️ 未测试 / 不承诺

| 项 | 说明 |
|----|------|
| 真机烧录与硬件验证 | 工具**不执行**烧录，验证阶梯中烧录/真机固定标记为未执行 |
| Keil / IAR 工程构建 | 仅做文件分析；构建统一走受控 arm-direct |
| ESP32 / NXP / TI 生成 | 平台适配接口预留，未实现后端 |
| 多用户并发 / 权限 | 本地单用户工具 |
| 真实移动端 | 仅 820px 视口模拟，未做真机浏览器矩阵 |
| 超大工程 | >3000 文件或 >100MB 会拒绝导入（有明确报错） |
| 在线直接编辑保存 | 编辑器为查看/审核模式，改动统一走 AI 计划 + 编译验证 |
| LLM 网络异常重试 | 有错误提示与降级，无离线缓存/自动重连队列 |
| PDF 解析 | 依赖可选 `pypdf`，缺失时明确报错 |

---

## 9. 课程要求对照

| 要求 | 落实 | 证据 |
|------|------|------|
| ≥4 个工具，覆盖读/算/产 | **16 个** | `/api/tools`；`test_build` 断言注册表 16 |
| 自研 Agent 调度内核 | C++ 自研 DAG 调度、反馈闭环、重试/重规划/取消，未使用 LangChain/CrewAI | `src/agent.cpp`、`src/dag.h`；`test_core`、`final_integration` |
| 任务过程可视化 | DAG 节点/依赖/状态、事件流、编译日志、Diff 全部来自真实 API | Studio E2E、`docs/screenshots/*` |
| 完整成品交付 | 工程 ZIP + ELF/HEX/BIN/MAP + 报告 + 变更清单 + Diff | `final_integration` B/C 段 |
| 可运行前端 | Studio 工作台，静态托管，无构建依赖 | `studio_e2e` 46 项 |
| 大模型 API 接入 | DeepSeek/OpenAI 兼容，可配置/测试；无 Key 降级 | `/api/llm`、`/api/llm/test`、`tests/final_integration.py` E 段 |

---

## 10. 复现命令

```bash
# 1) 编译与启动
bash build.sh
cp config.example.json config.json   # 填写 llm.api_key（可选）
./minibuddy.exe                        # 或双击 start.bat
# 浏览器打开 http://localhost:8080

# 2) C++ 单元/集成测试
g++ -std=c++17 -O1 -static -Isrc -Iinclude tests/test_core.cpp -o tests/test_core.exe && ./tests/test_core.exe
g++ -std=c++17 -O1 -static -Isrc -Iinclude tests/test_build.cpp src/build.cpp src/llm.cpp src/tools.cpp src/diagram.cpp src/periph.cpp src/project.cpp -o tests/test_build.exe -lws2_32 -lwinhttp && ./tests/test_build.exe --llm
g++ -std=c++17 -O1 -static -Isrc -Iinclude tests/test_periph.cpp src/periph.cpp src/build.cpp src/llm.cpp -o tests/test_periph.exe -lws2_32 -lwinhttp && ./tests/test_periph.exe
g++ -std=c++17 -O1 -static -Isrc -Iinclude tests/test_project.cpp src/project.cpp src/build.cpp src/llm.cpp -o tests/test_project.exe -lws2_32 -lwinhttp && ./tests/test_project.exe

# 3) 端到端验收（先启动服务）
python tests/integration_test.py
python tests/build_acceptance.py
python tests/periph_acceptance.py
python tests/project_acceptance.py
python tests/agent_build_fix_test.py
python tests/final_integration.py      # 90 项：闭环 + 异常
node tests/studio_e2e.mjs              # 46 项：真实浏览器点击
```

---

## 11. 答辩演示步骤（约 6 分钟）

| 时间 | 操作 | 讲解要点 |
|------|------|----------|
| 0:00 | 双击 `start.bat`，打开 Studio | 四区布局：资源管理器 / 代码与流程 / Agent / 终端 |
| 0:30 | 顶部「导入工程」→ `data/sample_project` | 不是模板：真实扫描 include/符号/外设，自动切「改工程」 |
| 1:00 | 输入“增加按键控制 LED……串口输出状态”并发送 | 右侧 Agent 实时规划，底部事件流来自后端 |
| 1:40 | 打开「修改对比」审核 Diff | 只显示必要改动；确认前工程零改动 |
| 2:20 | 点「确认应用并编译」 | 真实 arm-none-eabi 编译，构建验证标签展示验证阶梯/Flash/RAM/产物 |
| 3:00 | 点击诊断行（如有）→ 跳转编辑器行号 | 错误定位是真实数据，不是演示脚本 |
| 3:20 | 「成品」→ 下载 ZIP / 修改报告 / 变更清单 | 可现场解压展示新增模块；`led.c` 未被破坏 |
| 3:50 | （可选）撤销修改 | 工作副本逐字节恢复导入快照 |
| 4:10 | 切「生成」模式，输入 DHT11 报警需求 | 展示另一条生成链路与 DAG/产物 |
| 5:00 | 打开「记忆 / 工具清单 / 学习库 / AI 讲解」 | 说明 16 个工具与原有能力保留 |
| 5:30 | 运行 `python tests/final_integration.py` 摘要 | 展示 90 项异常/闭环验收结果 |
| 6:00 | 展示 `FINAL_ACCEPTANCE.md` 与 Git 提交历史 | 说明可追踪、可回滚 |

**现场排障**

| 现象 | 处理 |
|------|------|
| 顶部显示“规则引擎” | `config.json` 未填 Key，或 Studio「API」未保存 |
| 构建显示缺少工具链 | 安装 Arm GNU Toolchain + STM32CubeF1，或检查 `/api/toolchain` 路径 |
| 任务长时间 planning | 大模型网络慢；可点「取消」，或改用生成模式（规则引擎） |
| 端口被占用 | 修改 `config.json` 的 `port`，重启服务 |

---

## 12. Git 提交记录（可回滚）

| 提交 | 内容 |
|------|------|
| `dcd8d5e` | 自主工程 Agent（规划/反馈/重试/取消）与按键模板 |
| `8ecd10e` | 真实编译与 AI 修复闭环 + 构建验收 |
| `18e8b0f` | 外设组件组合引擎 + STM32F1 平台适配 |
| `b4a8096` | 现有工程导入、代码理解、跨文件补丁与回滚 |
| `8f496ad` | MiniEmbedBuddy Studio IDE 前端 + 工作区/文件接口 |
| `aebc8b4` | 最终集成修复（保留能力、LLM 降级、异常验收、E2E 扩展） |
| `0f7f487` | 文档与答辩材料（最终验收报告、依赖清单、截图） |

---

## 13. 风险与限制

1. **平台**：仅 Windows（WinHTTP/CreateProcessW）；前端静态资源由服务托管，子路径部署需调整前缀。
2. **真实编译依赖本机工具链**：路径变化会导致构建失败，但会如实报错，不会伪造成功。
3. **LLM 成本/时延**：改工程计划与修复会调用大模型；无 Key 时改工程不可用（生成任务可降级）。
4. **修改不叠加**：后续任务基于导入快照，不自动叠加之前的修改；回滚只恢复导入快照。
5. **不烧录**：验证阶梯明确标记“未烧录 / 未真机验证”，不声称硬件通过。
6. **编辑器只读**：修改走计划/补丁/编译闭环，避免绕过验证的裸编辑。

---

## 14. 结论

- 五个模块已稳定协同：**真实任务、真实编译、真实交付、真实异常处理**。
- 课程六项硬性要求全部满足，并有可复现测试与截图。
- 所有测试数据来自本机实际运行；未测试能力已在第 8 节明确列出，无伪造成功状态。
# 2026-12-06 标准库与诊断升级验收补充

## TB6612 与复杂需求一致性修复

- 修复需求解析覆盖明确外设、丢失原始需求、空特征默认LED，以及多文件生成提示沿用HAL的问题。显式平台优先于模型猜测，GPIO引脚与器件型号分别识别。
- TB6612基础例程提供独立SPL双通道驱动与配置、Keil工程、接线和说明。默认F103C8T6/HSE8MHz，上电待机，TIM3两通道控制PWM。
- 复杂组合保留原始需求交模型，检查指定器件C驱动、PWM/串口实现、SPL框架及重复时钟/错误处理定义。检查失败携带反馈纠正一次，持续不合格则任务失败，避免重复调度浪费调用。组装和最终交付再次检查目标源码。
- `tests/motor_acceptance.py` 使用隔离真实服务与ZIP验收，覆盖原始输入、别名、频率、模型误判为Arduino LED、TB6612+USART命令、错误输出拦截及纠正重试、缺少模型的复杂需求与LED回归。
- `tests/motor_keil.ps1` 对实际导出的基础TB6612和串口控制组合工程执行ARMCC5编译链接，两者均为0错误、0警告，生成AXF和HEX。验证文件在 `output/motor_acceptance/1796643873933167300/basic` 与 `custom`。
- 外设组合单测70/70（本轮关闭重复构建）、任务交付判定21/21。模拟模型用于生成链路验收，Keil构建为真实编译，尚未进行电机实物测试。
- 最终原有STM32、Arduino与诊断HTTP回归193项通过、0失败。修复版已启动于8080，正式程序哈希与验收候选一致，旧程序备份在 `output/pre_motor_fix/minibuddy.exe`。
- 驱动控制状态参考东芝TB6612FNG数据手册。默认板型、引脚及启动保持待机的决定已写入生成说明。

- HTTP 生成/诊断/实际 ZIP 内容验收：`node tests/studio_upgrade_acceptance.cjs`，193 项通过、0 失败。覆盖 5 类 STM32 场景和 Arduino LED/DHT11、标准库无 HAL 混入、独立驱动、README/BUILD_STATUS、实际 ZIP 字节与文件内容。
- 组件回归 `tests/test_periph.exe`：77/77；任务交付判定：21/21；核心 DAG：14/14；寄存器证据诊断和编辑器/流程回归通过。全部前端 JS 语法检查通过。
- 四类 SPL 导出（LED、按键串口、定时器 PWM、DHT11 蜂鸣器）使用本机真实 Keil ARMCC5 编译/链接并生成 AXF/HEX，均为 0 错误、0 警告。实际候选程序经 HTTP 生成的 `task_277` 同样完成 Keil 构建，日志在 `output/task_277/project/Keil/release_verification.log`。
- 未执行硬件烧录或真机验证。新生成源码的 `done` 表示源码/说明交付完成；自动验证结论单独保存，未链接时不会声称有可烧录 HEX。
- 浏览器视觉验收未完成：Computer Use 的 Windows 运行时因 `CreateProcessWithLogonW failed: 1920` 无法启动。已完成 HTTP、DOM 模拟回归和真实编译验证，不能替代视觉确认。
- 额外运行的旧 HAL/GCC 构建回归在当前环境仍有失败：绝对临时目录不可用，改为进程内相对临时目录后又遇到 GCC 链接器对中文工作路径的编码问题。此项未记为通过，日志 `output/hal_build_upgrade_regression.log`；旧 HAL 严格构建判定仍保留，没有为通过测试放宽条件。
- 正式 `minibuddy.exe` 已更新并在 8080 启动，旧二进制备份在 `output/pre_spl_upgrade/minibuddy.exe`；原有配置未修改。

## 2026-12-07 本地工程、学习库与会话记忆

### 1A、2A、3A、4A 后续实现

- 完整会话独立持久化，支持逐消息编辑、不可变历史版本、版本冲突、续写及导出全文。历史版本续写创建新分支会话。新增的会话上下文会传给需求解析模型。
- 学习资料支持源码编辑保存和附件导入。总结支持 AI 生成、手动编辑、本地保存、Markdown 和包含源码/二进制附件的 ZIP 导出。长期记忆保存历史快照。
- 新增「预览并写入本地工程」。手动 Ctrl+S，AI 逐文件预览确认后写入，外部版本冲突拒绝覆盖，中途失败尝试回滚。文件树及未修改的打开文件定时反映外部磁盘变化。
- `tests/studio_records_roundtrip.py` 通过真实 HTTP、模型协议模拟、会话版本冲突、总结/附件编辑及重启读回验证。模型测试使用本机模拟服务。
- `tests/studio_records_ui.cjs` 通过总结保存、关闭草稿保护、实际 UTF-8 ZIP 字节与二进制附件、会话编辑重开、源码预览确认和失败回滚验证。既有学习库、记忆及主界面/本地磁盘回归通过。
- 完整消息从本次新版开始持久化。旧版本未存储的浏览器消息无法恢复，旧任务原文及摘要仍可查看。实际浏览器视觉验收仍受 Windows 自动化运行时启动问题限制。

本轮基于最新 Monaco 与事务落盘版本继续开发。顶部「新建工程」可在本机创建 STM32F103C8T6 标准库 Keil、Arduino Blink 或空工程。「打开工程」支持原目录编辑、ZIP 解压目录编辑与最近工程重开。手动保存写入当前磁盘文件；Agent 修改使用当前已保存源码的快照。回收目录排除在后续快照之外。

学习库增加笔记编辑、资料夹、标签、收藏、正文及源码检索、Markdown 导出、源码复制和需求草稿引用。记忆增加详情与原始任务查看、可编辑文本及芯片/外设、暂停/启用、草稿保护和版本冲突处理。编辑后的记忆会参与后续任务上下文，服务重启后可读取。

| 验收 | 结果 |
| --- | --- |
| `tests/local_studio_integration.cjs` | 真实页面脚本与隔离 HTTP 服务通过。覆盖新建、中文路径、磁盘保存、最近工程、同名文件模型隔离、放弃修改、外部修改冲突、导入快照、回收排除及弹窗草稿保护 |
| `tests/local_workspace_test.cjs` | 三种模板、真实文件读写、重名/并发创建、中文路径、重命名、回收、路径边界与不可编辑文件通过 |
| `tests/learning_library.cjs` | 隔离服务及 DOM 交互通过。新建/编辑/重启读回、历史附件保留、组合检索、复制/导出/复用及版本冲突通过 |
| `tests/memory_roundtrip.py` | 实际任务生成、保存、并发冲突、服务重启、编辑后板型继承及暂停通过 |
| `tests/memory_ui.cjs` | 详情、文本转义、编辑保存、草稿保护、冲突重载、重开及需求草稿复用通过 |
| `tests/test_project.cpp` | 在现有英文启动别名与可写临时目录下 61/61，通过真实 ARM 构建。新增中文源码和快照读回覆盖 |
| 既有编辑器回归与全部前端语法 | 通过 |

集成测试为 jsdom 交互测试，Monaco 使用模型替身。真实浏览器视觉布局仍待验收，Windows UI 运行时启动报错 1920。旧 ARM GNU 链接器直接从中文物理路径运行时仍存在编码限制，当前正式服务通过已有的 `C:/mwb` 目录别名启动。

正式程序已替换并启动于 8080，旧程序备份在 `output/pre_local_studio_upgrade/minibuddy.exe`。旧服务的七条记忆与真实完成任务逐项核对后迁移，其中已有文件沿用其内容和启停状态。正式资料库读取正常。

工作区操作参考 VS Code，资料组织参考 Joplin/Snibox，记忆详情与更新参考 Mem0。参考链接见 README 的对应功能说明。

## 2026-12-07 通用复杂任务链路

- 需求解析增加业务复杂度和逐项需求，熟悉外设的状态机、滤波、协议解析及跨模块组合进入定制生成；原始需求持续传递到每个文件。
- 定制生成改为模块/接口清单后逐文件输出，先头文件再实现及主程序。单次接收超时从8秒提高到120秒，截断、临时网络故障和限流有限重试；鉴权、HTTP服务故障、非法响应分别记录原因。
- 中间源码与文件进度持久化，界面显示当前文件和完成数量。中间文件不冒充最终交付，失败也不会输出无关模板作为完成结果。
- SPL检查使用官方库并自动探测本机Keil包，将隐式未声明函数、指针不兼容、错误返回类型作为错误，进入实际诊断驱动的自动修复循环。失败修复恢复原始源码。
- Keil工程按源码使用添加ADC/I2C/SPI/DMA等标准库驱动，修复原来仅添加固定驱动导致链接失败的问题。合法连续C括号不再误判为模板变量。
- 真实配置模型：MPU6050独立驱动与ADC+TIM2定时采样+16点平均+USART1周期输出+LED组合任务均完成源码与ZIP交付。测试记录位于 output/live_generation/1796645689808889400 和 1796646273789708700。
- 前一组合源码发现无效NVIC函数后，BuildEngine调用真实模型自动修复一轮通过，随后Keil链接为0错误0警告。新组合任务完整交付后，在Keil编译链接同样为0错误0警告，生成HEX；MPU6050工程也为0错误0警告并生成HEX。未进行实物烧录或传感器电气测试。
- 最终候选的协议模拟验收覆盖超过8秒响应、4096/8192截断重试、429恢复、401明确失败、Markdown特殊字符和复杂业务路由。原有需求一致性验收、前端编辑/会话交互通过；HTTP回归193/193，真实构建引擎50/50。
- 应用内SPL自动验证等级仍为源码语法检查，不将此等级写成已链接或已烧录；上面的Keil完整编译属于本轮独立验收。
- 正式程序已替换并在8080启动，模型配置保留且已启用；程序SHA256与最终验收候选一致。旧程序备份在 output/pre_complex_upgrade/minibuddy.exe。

## 2026-12-08 复杂任务多工程实测与修复

需求路由与生成上下文、逐文件纠错、真实SPL编译链接和失败交付判定已更新，详见 [复杂任务可靠性报告](docs/COMPLEX_TASK_RELIABILITY.md)。六类真实基线中独立蜂鸣器复现DHT11硬依赖失败；修复后已消除该路由限制。候选两类真实新生成工程通过自动产物构建与Keil，另外四类遇模型HTTP402余额不足，未完成新生成验收。五份已有真实复杂工程源码使用最终构建引擎在中文目录复验，GNU与Keil均0错误0警告，生成真实产物；不计为五次新的模型生成。

最终回归：路由24、外设77、构建50、交付判定22及HTTP/ZIP183项通过；原始需求、电机、逐文件传输、截断、限流、编辑器和资料会话交互回归通过。完整SPL构建已覆盖中文物理目录、未定义接口修复及浮点格式化库依赖。没有实物烧录。

本机8080已更新并启动，旧程序备份在 output/pre_reliability_upgrade_20261208/minibuddy.exe，正式程序SHA256与最终候选相同（CE2845DF79CB668086FEB883B98A65D7E4F8DEDA11F66728698C7E51196896F8）。依照用户要求，已收回网站公开访问，只保留所有者权限；不继续发布新版。

## 2026-12-08 充值后的真实失败修复与交付

T320的实际编译失败已定位并修复：多补丁长度变化使后续位置错位、系统函数调用误判、SPL指针宏被用于预处理判断、引脚信号被当作额外器件，以及生成器外层重复整批重试。原失败源码副本在新版中1轮修复通过，Keil为0错误0警告。

充值后完成六类真实模型工程生成、源码/ZIP一致性及GNU/Keil实际编译链接：蜂鸣器、PWM调度、DHT11组合、MPU6050组合、ADC/TIM2平均采样、TB6612串口双电机。六工程Keil共2条未使用代码警告，均生成HEX；分轮次来源与原始报告保留。正式本机task_321再次完成生成与实际产物交付，Keil为0错误0警告。没有实物烧录。

另修复GNU链接警告漏计：真实task_321日志的5条warning与4条note由最终诊断器正确识别；历史报告不回写，也不冒称GNU零警告。最终构建回归51/51、真实SPL缺失接口修复通过；本轮其余路由26项、HTTP/ZIP183项及生成/编辑器/资料回归通过。

修复版保留原本地界面，在8080运行。根目录程序SHA256为409D5CD7557FDE1D933520CA65AD6CE86498B42D3C0E11CD840955E9C7D951E8；旧程序备份在output/pre_repair_transaction_fix_20261208/minibuddy.exe。详细证据见[充值后修复记录](docs/REPAIR_TRANSACTION_FIX.md)。

重启验收另修复任务详情丢失：终态任务的原始需求、步骤、诊断、事件和结果原子保存，重启后继续查看，不保存请求Key。隔离的成功/失败/取消、损坏记录及旧版兼容回归通过；原本未保存的旧流程不伪造恢复。task_321从其真实重启前快照迁移。

## 2026-12-08 电路图与接线图

修复定制工程assigns为空导致跳过出图，以及磁盘绑定后未加载SVG的问题。增加“电路与接线”页签、缩放/下载/连接表；图纸使用最终编译后源码中的GPIO，统一进入README与ZIP。T321已补齐，C/H哈希及ZIP其他内容保持一致。

六类既有真实工程源码的全部引脚和12张SVG离线验收通过；本地模拟模型的完整任务、真实编译、ZIP与重启链路通过。原图纸15项、交付判定24项、最终HTTP/ZIP183项及原本地IDE、编辑器、会话资料回归通过。完整说明见[图纸修复记录](docs/HARDWARE_DIAGRAM_FIX.md)。未执行硬件测试。

本地程序SHA256为BF15BA0AEE83B639FA6A6E7D4FFE167F613B223D84411E16F9C5904598FE0AD4，旧程序备份在output/pre_hardware_diagram_fix_20261208/minibuddy.exe。
