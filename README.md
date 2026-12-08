# 嵌入式单片机工程辅助Agent

一个聚焦**单片机嵌入式开发辅助**的本地智能体（C++ 大作业）。用户用一句自然语言描述需求，Agent 自动解析需求 → 规划 **DAG 任务图** → 依次调用工具（查板卡、校验引脚、生成代码、组装工程、打包 ZIP）→ 产出可编译的工程文件 + 接线文档，并**记录全部事件用于回放**。

复刻 WorkBuddy 内核：**一句话 → 自己拆步骤 → 调工具 → 交成品**。

> 📖 新手先看：[`USER_MANUAL.md`](USER_MANUAL.md)（从解压/启动到生成、改工程、烧录、排障的逐步说明）

> 📖 项目介绍与开发手册：[`PROJECT_GUIDE.md`](PROJECT_GUIDE.md)

## 一、快速开始

### 当前代码交付与诊断方式

- 输入“stm32利用tb6612电机驱动代码”会生成 `tb6612.c`、`tb6612.h`、`tb6612_config.h`、main、Keil 工程和说明。基础驱动支持双通道正反转、PWM速度、停止、短路刹车及待机。省略板型/接线时采用 STM32F103C8T6、8MHz HSE、PA6/PA7 的 TIM3_CH1/CH2，默认保持待机，接线与调用示例写入 README。
- 原始需求和明确器件会保留到生成阶段。带串口、PID、编码器、显示器等组合功能走定制模型生成，检查框架、指定器件独立驱动和关键外设实现，失败后携带检查原因纠正一次。缺少模型或生成不合格时显示具体错误。交付阶段会再次检查源码需求，模型输出受检查范围约束，实际业务和硬件仍需验证。

- 新建 STM32F103C8T6 工程默认使用 **SPL 标准外设库**，按 `board`、`bsp_*.c/.h` 和 `main.c` 分层，导出 Keil `.uvprojx`、`setup_keil.ps1`、`README.md`、`PROJECT.md`。ST SDK 不随生成代码捆绑；先按导出说明接入 SPL V3.5.0，再在 Keil 编译、配置下载器和烧录。
- Arduino/ESP32 导出 `Arduino/MiniEmbedBuddy/MiniEmbedBuddy.ino`，在 Arduino IDE 打开同名 sketch，选择板型/串口并按说明安装依赖。仍保留 `src/main.ino` 供 PlatformIO 兼容。
- **源码交付与编译验证独立**：生成任务即使本机没有目标 SDK，也会交付源代码和 `.md` 说明；构建面板会如实保留未验证/失败信息。导入工程继续保留原框架与严格构建检查，不自动转换为 SPL。
- 可通过 `MINIBUDDY_SPL_F1` 指向 ST SPL 解压目录（或其中 `Libraries`）。检测到真实 Arm GCC 和 SPL 头文件时执行目标平台语法检查；语法通过不代表已链接或有可烧录 HEX。
- 编辑器提供保留缩进的嵌入式 C/C++ 高亮、复制当前完整文件、单文件下载和代码/说明 ZIP。任务流程按实际开发阶段和文件展示，底部终端仍可查看原始事件。
- 调试诊断支持现象、日志、相关代码与 Cortex-M 故障寄存器证据；给出验证步骤、预期结果和下一步，并可复制/下载 Markdown 报告。本地分析不连接下载器，也不执行擦除或烧录。

诊断设计参考：[Memfault Cortex-M fault example](https://github.com/memfault/interrupt/tree/master/example/cortex-m-fault-debug)、[CVRA arm-cortex-tools fault decoder](https://github.com/cvra/arm-cortex-tools/blob/master/fault.c)。Arduino 文件布局遵循 [Arduino Sketch specification](https://docs.arduino.cc/arduino-cli/sketch-specification/)。仅参考诊断方法，未将示例实现直接复制进应用。

### 环境要求
- Windows + MinGW-w64 `g++`（已用 g++ 15.2 验证）
- 无需第三方库：`cpp-httplib`、`nlohmann/json` 均为单头文件，已放 `include/`
- **编译验证（可选）**：新建标准库工程使用 ST SPL + Keil；本机 Arm GCC 可配合 `MINIBUDDY_SPL_F1` 检查真实 SPL 头文件。已有 HAL 工程仍使用 Arm GNU Toolchain + STM32CubeF1 进行交叉编译。缺少依赖会显示未验证原因，不会伪造成功。

### 编译与运行
```bash
# 编译前请先关闭正在运行的服务（Windows 不允许覆盖运行中的 exe）
bash build.sh        # 一键编译（静态链接，产出 minibuddy.exe）
cp config.example.json config.json   # 首次运行：填写 API Key（可留空，生成任务走规则引擎；PowerShell 用 Copy-Item）
./minibuddy.exe      # 启动服务
python check_env.py  # 可选：环境自检（工具链/配置/端口/前端）
# 浏览器打开 http://localhost:8080  → 嵌入式单片机工程辅助Agent 工作台
```

> ⚠️ 不要直接双击 `frontend/index.html`：Studio 需要由服务托管，`file://` 下无法访问 `/api` 与 `/static`。请用 `start.bat` 或 `minibuddy.exe` 启动。

Windows 用户也可以直接双击项目根目录的 `start.bat`。脚本会自动切换到正确的工程目录、启动服务并打开浏览器；黑色窗口需要保持打开。

> **交付前已验证“干净克隆”**：`git clone` 到空目录后执行 `bash build.sh` 成功，无 `config.json`/无 Key 时仍可启动 Studio、生成 STM32 工程并真实编译；样例工程导入正常。详见 [`ROBUSTNESS_REPORT.md`](ROBUSTNESS_REPORT.md) 第 6.1 节。

### 依赖清单

| 依赖 | 版本 / 位置 | 必需性 |
|------|-------------|--------|
| Windows 10/11 x64 | — | 必需 |
| MinGW-w64 g++ | 实测 15.2.0 | 必需（编译服务） |
| `cpp-httplib` / `nlohmann/json` | 已内置 `include/` 单头文件 | 必需（无需包管理） |
| Arm GNU Toolchain | 实测 13.3.1（`C:\ST\STM32CubeCLT_*\GNU-tools-for-STM32\bin`） | STM32 真实编译必需 |
| STM32CubeF1 | 实测 V1.8.7（`%USERPROFILE%\STM32Cube\Repository\STM32Cube_FW_F1_*`） | STM32 真实编译必需 |
| DeepSeek / OpenAI 兼容 Key | `config.json` 或 Studio「API」配置 | 可选（改工程/修复/讲解需要；无 Key 时生成任务降级） |
| Python 3.10+ | 测试脚本 | 可选（验收测试） |
| Microsoft Edge | 浏览器验收 CDP | 可选（`tests/studio_e2e.mjs`） |
| pypdf | 原理图助手 PDF 解析 | 可选（Studio 内可授权一键安装） |

`config.json` 含密钥，已在 `.gitignore` 中；模板见 `config.example.json`。

### 答辩演示案例
| 一句话输入 | 产出 |
|-----------|------|
| Arduino Uno，每隔 500ms 闪烁 LED，输出完整工程和接线说明 | Arduino 工程 + wiring.md + ZIP |
| 使用 STM32F103C8T6，读取 DHT11 温湿度，大于 35℃ 开启蜂鸣器报警，输出 Keil 标准库工程和接线说明 | SPL 多文件工程（main + board + bsp_dht11/bsp_buzzer.c/h）+ README.md + wiring.md + ZIP |
| 按键按下时点亮 LED，松开熄灭 / 按下点亮，再按熄灭 | 无 Key 也可生成按住点亮或翻转模板（STM32 为 SPL，Arduino Uno / ESP32 为草图）+ 接线与 BOM |
| stm32生成蜂鸣器驱动 | 独立有源蜂鸣器 GPIO 驱动，不再要求搭配 DHT11 |
| 串口每秒发送 hello | USART/串口按周期发送固定字符串 |
| DHT11 串口打印 | 未写板型时按 STM32F103C8T6 读取 DHT11 并从串口打印，不要求蜂鸣器 |

产物：`output/<task_id>/project/`（工程文件）、`project.zip`（可下载）、`events.json`（事件流）、`execution_log.md`（过程记录）。

## 二、架构

```
嵌入式单片机工程辅助Agent（IDE 工作台：资源管理器 / 代码编辑器 / DAG / Diff / 构建 / 终端）
        │  HTTP（轮询任务状态与事件流）
        ▼
C++ 调度内核（自研核心）
  规划器 ──▶ 调度器 ──▶ 工具执行器
  (需求解析) (DAG拓扑层) (16 个插件)
  事件溯源存储 · 沙箱 · 会话记忆
        │                │
        ▼                ▼
   LLM API(DeepSeek)   板卡库 / 外设组件库 / 代码模板
        │
        ▼
  真实构建引擎（arm-none-eabi-gcc + STM32CubeF1）→ ELF/HEX/BIN/MAP
        │
        ▼
  现有工程导入 → 确定性代码理解 → 最小补丁 → Diff 确认 → 编译 → 交付/回滚
```

核心是**自实现的「规划 → 执行」主循环**（对应大作业红线）：
1. **需求解析**：规则引擎识别 MCU 型号、外设（DHT11/蜂鸣器/LED/按键/电机）、逻辑（温度阈值/闪烁周期）；LLM 可选增强，失败自动降级
2. **DAG 规划**：拆解为带依赖关系的步骤图（`deps` + 拓扑 `layer`）
3. **拓扑调度**：按层执行，维护步骤间数据上下文
4. **事件溯源**：每步产生事件（step_start / tool_call / step_done / step_fail），落盘供回放

## 三、工具插件（16 个，覆盖读/算/产）

| 工具 | 类别 | 说明 |
|------|------|------|
| `board_info_query` | 读 | 查询开发板参数、引脚映射、支持外设 |
| `file_reader` | 读 | 读取用户上传的已有代码/ioc 配置 |
| `pin_validate` | 算 | 引脚冲突、复用冲突、电压/驱动风险校验 |
| `firmware_codegen` | 产 | 生成固件：STM32 走**外设组件组合引擎**（GPIO/EXTI/USART/TIMER/PWM），Arduino/DHT11 走原有模板 |
| `hardware_doc_generator` | 产 | 生成 wiring.md 接线文档与器件清单，并同步输出 wiring.svg 接线图与 circuit.svg 电路图（由已分配引脚绘制） |
| `bom_generator` | 产 | 生成带参考价的 BOM 物料清单 |
| `compile_invoker` | 算 | **真实交叉编译**：启动文件+链接脚本+HAL 驱动，产出 ELF/HEX/BIN/MAP，失败自动 AI 修复重编译 |
| `build_error_analyze` | 算 | 解析构建日志：错误文件/行号/类型/代码上下文 + 大模型根因分析 |
| `project_scan` | 读 | 扫描导入工程：文件索引 / include 依赖 / 函数符号 / 外设使用 / 构建体系 |
| `project_plan` | 算 | 为现有工程生成最小跨文件补丁计划 + Diff（不写工程） |
| `project_apply` | 产 | 确认后把补丁应用到工作副本，输出变更清单 |
| `project_export` | 产 | 导出修改后工程 ZIP、Diff、变更清单与修改报告 |
| `project_assemble` | 产 | 组装 PlatformIO/HAL 工程目录 |
| `file_writer` | 产 | 沙箱写入工程文件 + 打包 ZIP |
| `report_exporter` | 产 | 生成执行回放 HTML 报告 |
| `debug_diagnose` | 算 | 硬件故障诊断，输出排查步骤树 |

内置 **Arduino Uno**、**STM32F103C8T6** 与 **ESP32 DevKit V1** 板卡信息库。ESP32 使用 Arduino 框架与 PlatformIO `esp32dev` 环境。新增工具只需继承 `Tool` 接口并注册。

## 四、DAG 任务流水线

```
需求解析 ─┬─▶ 查询板卡信息 ─▶ 引脚校验 ─┬─▶ 生成固件代码 ─▶ 编译验证(自动修复) ─┐
         └─▶ 读取上传配置             ├─▶ 生成接线文档 ──────────────────────┼─▶ 组装工程 ─▶ 写入+ZIP ─▶ 回放报告
                                      └─▶ 生成 BOM 物料清单 ─────────────────┘
```

前端以分层 DAG 图实时展示节点状态（等待/执行中/完成/失败）与依赖边。

### 自主执行闭环（动态规划 + 反馈 + 自动恢复）

内核执行器采用**反馈闭环循环调度**，而非一次性遍历预设 DAG：

```
需求 → 动态规划(LLM 生成 DAG) → 执行单步 → 观察结果
  ↑                                   ↓
  └──── 重新规划 ← 重试耗尽 ← 工具失败（错误分类 + 有限重试）
```

- **动态任务规划**：大模型生成结构化计划（节点/工具/参数/依赖/预期输出），经 `validate_dag` 做**格式校验、依赖检查、循环依赖检测**后交给 C++ 调度器执行
- **执行反馈闭环**：每步执行后观察结果，成功则更新上下文；失败则进入自动错误处理，必要时**重新规划**未完成步骤（LLM 优先，规则引擎兜底），继续执行直至交付
- **自动错误处理**：区分临时性错误（可重试）与不可恢复错误（参数/配置类，直接终止）；通过**最大执行步骤数、每步最大重试次数、最大重新规划次数、LLM 调用上限**防止无限循环
- **任务状态机**：`pending → running → done / failed / cancelled`，另有 `waiting_confirm`（危险操作）；支持异步取消（`POST /api/cancel/:id`），历史任务落盘可追溯

## 五、LLM 驱动（DeepSeek）

Agent 的「需求解析 + DAG 规划」由大模型驱动：通过 Windows 原生 **WinHTTP** 直连 DeepSeek（OpenAI 兼容接口，无需 OpenSSL/libcurl），LLM 根据需求与工具清单**动态生成 DAG 任务图**（步骤顺序、依赖关系、步骤标题）。规则引擎仅在 LLM 不可用/失败时兜底降级。

编辑 `config.json`：
```json
"llm": {
  "enabled": true,
  "host": "https://api.deepseek.com",
  "path": "/chat/completions",
  "api_key": "",
  "model": "deepseek-chat"
}
```

建议把 Key 放在环境变量 `MINIBUDDY_LLM_API_KEY` 中，不要写入或提交到配置文件。未配置 Key 时软件自动使用本地规则引擎，不影响基本功能。

- 规划方式记录在 `spec.planner`（`llm` / `rule`），前端与 `execution_log.md` 可见
- 需求解析中 LLM **不覆盖引脚分配**（避免臆测引脚电压），引脚由系统默认分配 + `pin_validate` 校验
- 也可换成通义千问 Qwen（`https://dashscope.aliyuncs.com` + `/compatible-mode/v1/chat/completions`）或智谱 GLM（`https://open.bigmodel.cn` + `/api/paas/v4/chat/completions`），均为 OpenAI 兼容

## 六、目录结构

```
├── include/          # httplib.h, json.hpp
├── src/
│   ├── common.h      # 类型、工具接口、DAG 步骤、事件结构
│   ├── periph.h/.cpp # 外设组件库 + 平台适配接口 + 组合生成器
│   ├── project.h/.cpp # 现有工程导入 / 代码理解 / 补丁与 Diff
│   ├── build.h/.cpp  # 构建引擎（工具链探测/真实编译/诊断/产物/AI 修复/回滚）
│   ├── tools.cpp     # 板卡库 + 16 个工具 + ZIP 打包
│   ├── task_eval.h/.cpp # 严格任务成功判定（skipped/产物/编译/导出校验）
│   ├── agent.h/.cpp  # 内核（需求解析/DAG规划/反馈闭环调度/事件溯源/LLM/工作区）
│   └── main.cpp      # HTTP 服务（含构建进度/报告/产物/工作区与工程文件接口）
├── frontend/
│   ├── index.html    # 嵌入式单片机工程辅助Agent 工作台外壳
│   ├── styles.css    # 深色 IDE 主题与响应式布局
│   └── js/
│       ├── core.js   # API 客户端 / 全局状态 / 事件总线 / 通用工具
│       ├── editor.js # 资源管理器树 / C 语法高亮编辑器 / Diff 渲染 / 错误定位
│       ├── dag.js    # Agent 执行流程 SVG 可视化（真实 steps）
│       ├── agent.js  # AI 对话 / 任务状态消息 / 修改计划审批
│       └── app.js    # 工作区、轮询、构建/成品/终端面板、导入与工具
├── data/sample.ioc   # 示例配置文件（供 file_reader 演示）
├── data/sample_project/  # 「导入现有工程 → AI 修改」验收样例工程
├── tests/fixtures/broken_project/  # 故意含语法错误的工程（异常/修复验收）
├── check_env.py      # 环境自检（缺工具链/Key/端口占用时给出修复建议）
├── docs/screenshots/ # Studio 实机截图（答辩材料）
├── PROJECT_GUIDE.md     # 面向使用者的项目介绍与使用指南
├── USER_MANUAL.md       # 详细使用说明书（拿到产品后从这里开始）
├── ROBUSTNESS_REPORT.md # 本轮可靠性/安全修复与 601 项测试报告
├── FINAL_ACCEPTANCE.md  # 阶段验收报告（520 项断言）
├── config.example.json  # 配置模板（config.json 含 Key，不提交）
├── config.json       # 端口与 LLM 配置
├── build.sh          # 一键编译
└── output/           # 成品输出（运行时生成）
```

## 七、对应大作业要求

| 要求 | 落实 |
|------|------|
| 不少于 4 个工具，覆盖读/算/产 | 16 个工具 |
| 执行过程可见 | 前端 DAG + 步骤 + 事件流实时展示，构建进度/错误数/修复轮次独立视图 |
| 一句话 → 成品 | 两个 Demo 现场演示，产物含 ELF/HEX/BIN/MAP |
| 通过 API key 接入大模型 | config.json + 降级机制 |
| 前端界面 | 网页：DAG/事件/成品/构建验证/ZIP 下载 |
| 红线（规划→执行自实现） | 内核主循环完全自写 |
| 加分项 | 真实交叉编译 + AI 自动修复闭环 + 错误定位 + 资源占用分析 + 动态规划+反馈闭环、自动错误重试与重新规划、任务取消、硬件调试诊断、BOM 物料清单、代码行级讲解、事件溯源回放、多轮上下文记忆、危险操作二次确认、目录沙箱、技能插件化、失败降级 |

## 八、多轮记忆与危险确认

- **多轮上下文记忆**。已完成任务的记忆按任务持久化，可在「会话记忆」查看原文、编辑内容与板型、暂停或启用、填回需求框。后续任务参考最近十条已启用记录，未指定平台时沿用最新板型。保存使用版本校验，服务重启后可继续读取。
- **危险操作二次确认**：需求涉及「烧录/擦除/写 Flash」等危险操作时，任务进入 `waiting_confirm` 状态，前端弹窗要求二次确认（`POST /api/confirm/:id`），确认后才继续执行。

## 九、原理图助手与学习库

### 原理图助手（PDF 芯片手册解析）
上传本地芯片手册 PDF，自动提取文本并交给 LLM 总结关键信息，重点输出**电气特性参数**、**典型应用/参考电路**、选型要点。

- 流程：上传 PDF → `pypdf` 提取文本 → LLM 结构化总结 → 前端表格/卡片展示
- 依赖：`python -m pip install pypdf`（阿里云镜像）
- 接口：`POST /api/datasheet`（multipart 上传）

### 个人项目学习库
既可**单独新建**条目，也可在主对话完成项目后一键**「保存到学习库」**。保存内容含：引脚配置说明、接线说明（wiring.md）、关键代码文件、LLM 生成的代码讲解，便于后续查阅复用。

- 存储：`library.json`（JSON 文件持久化）
- 接口：`/api/library`（CRUD）+ `POST /api/library/save/:task_id`

「学习库」支持独立笔记、资料夹、标签、收藏组合筛选，搜索覆盖笔记和源码。资料可编辑保存，工程条目可查看引脚、接线与源码，复制文件、导出 Markdown 或追加到需求草稿。保存时校验版本，支持旧条目字段。

资料组织参考 Joplin 的笔记本、标签和搜索，源码复用参考 Snibox 的代码片段管理。[Joplin](https://github.com/laurent22/joplin)、[Snibox](https://github.com/snibox/snibox)

## 十、四大闭环增强能力

### 1. 真实编译与 AI 自动修复闭环（compile_invoker + build 引擎）

`src/build.h` / `src/build.cpp` 是独立构建引擎，不再用 stub 语法检查冒充编译：

**① 工具链自动探测**：Arm GNU Toolchain（`arm-none-eabi-gcc/objcopy/size`）、`cmake`、`make/ninja`、`g++/gcc`、`pio`、`arduino-cli`。搜索顺序：环境变量 `MINIBUDDY_ARM_TOOLCHAIN` → `C:\ST\STM32CubeCLT_*\GNU-tools-for-STM32\bin` → PATH。

**② 真实构建**（STM32F103 优先）：自动定位 STM32CubeF1 固件包（`%USERPROFILE%\STM32Cube\Repository\STM32Cube_FW_F1_*`、`MINIBUDDY_CUBE_FW_F1`、或 `data/hal/f1`），使用**启动文件 `startup_stm32f103xb.s` + 链接脚本 `STM32F103XB_FLASH.ld` + `system_stm32f1xx.c` + `stm32f1xx_hal_conf.h` + HAL 驱动源码**，按 `-mcpu=cortex-m3 -mthumb -Os -DSTM32F103xB -DUSE_HAL_DRIVER` 逐文件编译、链接，再用 `objcopy` 产出 **ELF / HEX / BIN**（含 **MAP**），并用 `size -A` 统计 **Flash / RAM 占用**。

构建方式按工程类型自动选择：项目自带 `CMakeLists.txt` 且装有 cmake → **CMake**（自动生成 `arm-none-eabi` 工具链文件）；自带 `Makefile` → **make**；Arduino/ESP32 平台探测 `pio` / `arduino-cli`；否则走 **arm-direct 直编**（本机实测主路径）。

**③ 错误定位**：解析 gcc/ld 诊断（`文件:行:列: error/warning`），提取错误类型、消息与**出错行上下文**，工程内源码错误优先；链接错误单独归类。

**④ AI 修复闭环**：`编译失败 → 结构化诊断 → 大模型返回 JSON 补丁（find/replace，逐字校验唯一性）→ 应用 → 重新编译`，最多 **3 轮**；补丁不可用时回退为整文件重写。全程保留**编译前源码快照**，修复最终失败则**回滚**并输出错误报告。

**⑤ 验证等级（绝不越级标成功）**：`none < syntax（仅语法检查）< compiled（目标平台编译）< linked（链接通过）< artifacts（ELF/HEX/BIN/MAP）`。**烧录**与**真机验证**不由本工具执行，报告与前端始终显示「未执行」。STM32 缺少真实工具链时判定为**失败**，前端明确提示「仅语法检查（未真实编译）」。

**⑥ 安全与稳定性**：`CreateProcessW + 参数数组`（不经过 cmd.exe，杜绝命令注入）；编译目录强制位于 `output/<task>/build`；单命令 60s、总时长 300s、输出 1MB 上限；超时用 Job 对象终止整个子进程树；日志做 UTF-8 清洗后再返回前端。

> 环境变量：`MINIBUDDY_ARM_TOOLCHAIN`（覆盖工具链目录）、`MINIBUDDY_CUBE_FW_F1`（覆盖固件包）、`MINIBUDDY_BUILD_ALLOW_DEGRADED=1`（允许"仅语法检查"也算通过，默认关闭）。

### 2. 硬件调试诊断助手（debug_diagnose）
内置常见故障知识库（串口乱码、I2C 无应答、HardFault 死机、定时器不触发、ADC 漂移、GPIO 无输出、烧录失败、DHT11 读取失败等），结合大模型推理，输出**排查步骤树**（最可能原因 → 先易后难排查步骤 → 修复建议）。前端「调试诊断」视图一键体验，接口 `POST /api/debug`。

### 3. BOM 物料清单（bom_generator）
生成工程时同步产出**带参考价的 BOM 表**：元件名称、参数、封装、数量、参考单价、合计总价，落盘 `bom.md`，前端成品区以表格 + 总价展示。

### 4. 代码行级讲解
成品代码视图支持**点击任意行号**，调用大模型讲解该行代码（做了什么、涉及哪些寄存器/API、为什么需要），接口 `POST /api/explain`。面向初学者，逐行讲透。

## 十一、风险说明

- 真实编译依赖本机工具链与固件包；缺失时 STM32 任务会**明确失败并给出原因**，不会降级成"假成功"。允许降级时（`MINIBUDDY_BUILD_ALLOW_DEGRADED=1`）前端仍标注「仅语法检查」。
- 工具**不烧录、不连接硬件**：烧录与真机验证一律标记为「未执行」，构建通过仅代表编译/链接/产物三级验证成立。
- LLM 生成的 C 代码不保证 100% 正确；AI 修复成功率取决于报错信息可读性，3 轮未修复会回滚并保留失败日志。
- Arduino/ESP32 平台在未安装 `arduino-cli`/`pio` 时只能做主机语法检查（真实构建为后续扩展点）。

## 十二、外部资源导航

集成常用嵌入式开发外部资源，帮助快速定位与跳转：

- **在线仿真（header 醒目入口 ⚡）**：Wokwi、Tinkercad Circuits、嘉立创 EDA 专业版、Falstad
- **资源导航视图**（侧边栏「🔗 资源导航」）：
  - 在线仿真：Wokwi / Tinkercad / 嘉立创 EDA / Falstad
  - 元器件采购：立创商城 / 得捷 Digi-Key / 贸泽 Mouser
  - 芯片官网：ST / TI / Microchip / 乐鑫 / NXP / 瑞萨
- **元器件官网自动关联**：任务涉及芯片时，成品区自动附带「🏭 芯片官网 + 📄 数据手册」按钮；BOM 物料清单中每个元件名可点击，MCU/传感器跳转厂商官网，通用元件（LED/电阻/蜂鸣器等）跳转立创商城采购页。

## 十三、构建验证接口与前端

| 方法 | 路径 | 说明 |
|------|------|------|
| GET | `/api/toolchain` | 工具链与固件包探测结果（可用性、版本、路径、缺失项） |
| GET | `/api/build/:id` | 构建实时进度（`progress`）+ 最终报告（`report`） |
| GET | `/api/build/:id/log` | 下载完整构建日志 `build_log.txt` |
| GET | `/api/build/:id/report` | 下载验证报告 `build_report.md` |
| GET | `/api/artifact/:id/:name` | 下载产物（白名单：`fw.elf` / `fw.hex` / `fw.bin` / `fw.map`） |

产物与报告落盘：`output/<task_id>/build/`（`fw.elf`、`fw.hex`、`fw.bin`、`fw.map`、`build_log.txt`、`build_report.json/md`、`progress.json`）；工程 ZIP 额外包含启动文件、链接脚本、HAL 配置、`system_stm32f1xx.c` 与 `BUILD.md`。

Studio「构建验证」标签页实时展示：构建阶段、尝试次数、AI 修复轮次、错误/警告数、验证阶梯（语法 → 编译 → 链接 → 产物 → 烧录 → 真机）、Flash/RAM 占用条、产物下载、诊断表（文件:行 + 代码上下文，点击可跳转到编辑器对应行）。底部终端另提供完整编译日志。

## 十四、外设组件组合引擎（模块化生成）

原有固件生成是「每个场景一份完整模板」，组合能力弱。本阶段新增 `src/periph.h/.cpp`，把外设抽象为**独立组件**，由平台适配层完成引脚分配、资源校验与代码组合，模板系统保留用于 DHT11/Arduino 等场景。

### 1. 分层架构

```
Agent 需求解析（外设关键词 → features）
        │
        ▼
ComponentLibrary（6 个组件：gpio_out / gpio_in / exti / usart / timer / pwm）
        │  组件定义：参数、依赖、资源、接口
        ▼
PlatformBackend（STM32F1 已实现；ESP32/NXP/TI 预留同一接口）
        │  assign() 引脚/外设/中断分配 · validate() 冲突校验 · generate() 代码组合
        ▼
GeneratedProject（Core/Inc + Core/Src + PROJECT.md）
        │
        ▼
真实构建引擎（arm-none-eabi-gcc + CubeF1）→ ELF/HEX/BIN/MAP
```

### 2. 组件与资源

| 组件 | 依赖 | 参数 | 资源占用 |
|------|------|------|----------|
| `gpio_out` | — | `pin`、`active_low` | 1 GPIO + GPIOx 时钟 |
| `gpio_in` | — | `pin`、`pull` | 1 GPIO + GPIOx 时钟 |
| `exti` | `gpio_in` | `trigger`、`debounce_ms` | EXTI 线 + NVIC 通道 |
| `usart` | — | `instance`(USART1/2/3)、`baudrate` | USART + TX/RX 引脚 + IRQ |
| `timer` | — | `instance`(TIM2/3/4)、`period_ms` | TIMx + IRQ（72MHz 定时器时钟） |
| `pwm` | — | `instance`、`channel`、`freq_hz`、`duty_pct` | TIMx 通道 + 复用引脚 |

### 3. 自动组合（不是模板拼接）

- **初始化**：`Core/Inc/mwb_config.h`（引脚/实例/参数宏）+ `Core/Inc/mwb_periph.h`（驱动接口）+ `Core/Src/mwb_periph.c`（时钟/GPIO/USART/TIM/PWM 初始化、HAL MspInit、中断向量与回调、收发接口）
- **业务逻辑**：按 `logic` 组合生成 `Core/Src/main.c`：`blink`（HAL_Delay 翻转）/ `timer_blink`（定时事件翻转）/ `exti_toggle`（EXTI 回调翻转）/ `exti_toggle_report`（翻转 + USART 状态输出）/ `poll_toggle`（轮询消抖）/ `pwm_sweep`（占空比渐变）/ `usart_only`（回显）
- **文档**：`PROJECT.md`（组件表、引脚表、参数、构建说明）随工程交付

### 4. 引脚/资源冲突检查

分配器与校验器基于**真实芯片能力表**（非虚构）：

| 错误码 | 场景 | 处理 |
|--------|------|------|
| `PIN_INVALID` | 引脚不存在于 STM32F103C8T6 / 名称非法 | 拒绝 + 列出可用引脚 |
| `PIN_RESERVED` | PA13/PA14（SWD 调试口） | 拒绝 + 建议更换 |
| `PIN_CONFLICT` | 同一引脚被两个外设占用 | 拒绝 + 指出占用者 |
| `PIN_MUX` | USART/PWM 引脚与复用表不符 | 拒绝 + 给出正确映射（如 USART1=PA9/PA10） |
| `PERIPH_CONFLICT` | 同一 TIMx 同时做基础定时与 PWM | 拒绝 + 建议换 TIM |
| `CLOCK_CONFLICT` / `PARAM_INVALID` | 定时周期/PWM 频率超出 16 位定时器能力 | 拒绝 + 给出可行区间 |
| `PIN_JTAG` / `PIN_DRIVE` | PA15/PB3/PB4、PC13 驱动能力 | 警告 + 处理建议 |

自动分配默认值：LED=PC13（低电平点亮）、按键=PB5（EXTI9_5）、USART1=PA9/PA10、TIM2 定时、TIM3_CH1=PA6 PWM；已被占用时按候选表顺延。

### 5. 平台扩展点

新增平台只需实现 `PlatformBackend`（`id/display_name/match/capabilities/assign/validate/generate`）并在 `find_platform()` 注册；`GET /api/peripherals` 已返回 `stm32f1`（已实现）与 `esp32/nxp/ti`（预留）。

### 6. 验收场景实测

| 场景 | 逻辑 | 组件 | 真实构建 | Flash / RAM |
|------|------|------|----------|-------------|
| GPIO 控制 LED 闪烁 | `blink` | gpio_out | ✅ ELF/HEX/BIN/MAP | 2796 B / 1584 B |
| 按键中断切换 LED | `exti_toggle` | gpio_out + gpio_in + exti | ✅ | 2952 B / 1592 B |
| 按键 + LED + USART1 状态输出 | `exti_toggle_report` | + usart | ✅ | 7764 B / 2144 B |

## 十五、现有工程导入与 AI 跨文件修改

### 1. 工程导入

- 支持**本地目录**或 **ZIP** 导入；工程复制到 `output/<project_id>/input`，**原目录只读**、不会被直接改写
- ZIP 先解析中央目录并校验每个条目名：拒绝绝对路径、盘符、`..` 穿越；**支持 `stm32_xxx/` 这类目录条目**，并自动把单层顶层目录当作工程根；解压后再次校验落盘路径；文件数 ≤3000、总大小 ≤100MB
- 自动识别：MCU、构建体系（cmake / stm32cubeide / keil / makefile / platformio）、源码/头文件/构建配置、include 依赖、函数与宏符号、外设使用

### 2. 理解引擎（确定性优先）

`src/project.h/.cpp` 提供不依赖大模型的静态分析：文件索引、`#include` 依赖（相对目录 + 头文件目录按文件名唯一解析）、函数/宏符号（含文件与行号）、外设使用统计。这些结果作为大模型上下文，**跨文件关系不靠模型猜测**。

### 3. 修改流程

```
扫描工程 → 生成修改计划（补丁 + 新文件）→ 校验 → Diff → 用户确认 → 应用 → 真实编译 → 导出
```

- 补丁为 `find/replace` 片段，逐字校验且必须唯一；拒绝整文件重写（覆盖比例 >90% 拒绝）、非法新文件路径、超量修改（≤8 文件/12 补丁/6 新文件）
- 计划校验失败时**自动修正 2 轮**（回传失败原因与相关文件原文）
- **确认前不写工程**：计划阶段只在内存中计算 Diff；确认后才创建 `work/` 工作副本并应用补丁
- 不合理需求**确定性拒绝**（换芯片/平台、删除工程、烧录、描述过短），任务失败且工程零改动

### 4. 交付与回滚

| 交付物 | 位置 / 接口 |
|--------|-------------|
| 修改后工程 ZIP | `output/<task>/project.zip`，`GET /api/zip/:id` |
| Diff | `output/<task>/diff.patch`，`GET /api/task/:id/diff` |
| 变更清单 | `output/<task>/CHANGES.md`，`GET /api/task/:id/changes` |
| 修改报告 | `output/<task>/MODIFY_REPORT.md`，`GET /api/task/:id/report` |
| 编译结果 | `output/<task>/build/`（复用真实构建引擎） |
| 回滚 | `POST /api/task/:id/revert`，工作副本恢复为导入快照并删除修改版 ZIP/报告 |

### 5. 验收实测

样例工程 `data/sample_project`（CMake + HAL，LED 500ms 闪烁）：

- 需求："在我现有 STM32F103 工程中增加按键控制 LED……并通过串口输出状态"
- 结果：计划 6 个文件（2 处补丁 + 4 个新文件）→ 确认 → 修改 5 个文件 → **真实编译通过（artifacts，Flash 3860B / RAM 1664B）**
- 原有 `LED_Toggle`/`led.c` 未被破坏；新增按键与 USART 模块
- 故意输入"把工程改成 ESP32 并删除所有文件"→ 任务失败并说明限制，工程未被修改

## 十六、嵌入式单片机工程辅助Agent 工作台（前端）

前端已从单页表单升级为**专业嵌入式 AI IDE**：深色主题、四区布局、全部数据来自真实后端，没有假进度或假按钮。

### 1. 布局与能力

| 区域 | 功能 | 数据来源 |
|------|------|----------|
| 顶部栏 | 品牌、导入工程、新建任务、LLM 连接状态、构建状态、主题切换、API 配置 | `/api/config`、`/api/llm` |
| 左侧资源管理器 | 工程文件树（展开/折叠）、已导入工程、任务历史、外设模块；外设库标签页 | `/api/workspace`、`/api/task/:id/files`、`/api/peripherals` |
| 中间工作区 | 代码（行号 + C 语法高亮 + 文件标签页 + 错误行标记）、任务流程 DAG、修改对比 Diff、构建验证、成品 | `/api/task/:id`、`/api/task/:id/diff`、`/api/build/:id/*` |
| 右侧 AI Agent | 对话、生成/改工程模式切换、工程选择、任务开始/取消、修改计划审批、ZIP 下载 | `/api/task`、`/api/project/:id/task`、`/api/confirm/cancel` |
| 底部终端 | 事件流 / 编译日志 / Studio 输出，可清空 | `/api/task/:id` 的 `events`、`/api/build/:id/log` |

### 2. 关键交互（全部真实）

- **改工程闭环**：导入目录/ZIP → 自动切换到「改工程」→ 输入自然语言 → Agent 规划（DAG 节点实时变色）→ Diff 逐行审核 → 确认应用 → 真实编译 → 成品文件树 / ZIP / 修改报告 / 撤销
- **生成闭环**：一句话 → 规则/LLM 规划 → 工具执行 → 编译日志与产物（ELF/HEX/BIN/MAP）→ 工程文件树 → ZIP
- **错误定位**：构建诊断表点击某行 → 自动打开对应文件并滚动/高亮该行；编辑器行号标红
- **编辑器**：自研轻量 C/C++ 高亮（关键字/类型/字符串/数字/注释/预处理/函数调用），无外部依赖
- **深链接**：`#task=task_12`、`#project=proj_1`、`#task=task_12&tab=dag`，刷新不丢上下文
- **原有能力全部保留**：原理图助手（PDF）、硬件调试诊断、学习库（列表 + 保存）、资源导航、会话记忆、工具清单、行级 AI 代码讲解、LLM 配置

### 3. 前端架构

- 无构建步骤、无前端框架依赖：原生 ES2020，按职责拆分为 `core.js / editor.js / dag.js / agent.js / app.js`
- 静态资源由 C++ 服务托管：`svr.set_mount_point("/static", "frontend")`
- 所有视图由 `/api/task/:id` 轮询驱动；DAG 节点、日志、诊断、产物均取后端真实字段
- 工作副本文件接口：任务级 `/api/task/:id/files`、`/api/task/:id/file?path=`；工程级 `/api/project/:id/files`、`/api/project/:id/file?path=`

### 4. 前端验收

`node tests/studio_e2e.mjs` 使用 Edge headless + CDP **真实点击**完整流程并检查控制台/网络：

```
[1] 页面加载            → 组件、面板、任务历史
[2] 导入工程            → 对话框、文件树、自动切「改工程」
[3] 提交需求            → Agent 规划、等待确认、Diff 面板
[4] 确认应用            → 任务完成、构建通过、ZIP、新增模块
[5] 交付接口            → ZIP / 修改报告 200
[6] 编辑器              → 行号、语法高亮
[7] 响应式              → 820px 无横向溢出、侧栏抽屉
[9] 生成新工程          → 编译通过、文件树、ZIP
[10] 控制台/网络        → 0 错误、0 异常、0 失败 API
```

## 十七、测试

| 测试 | 位置 | 说明 |
|------|------|------|
| 单元测试 | `tests/test_core.cpp` | DAG 格式校验 / 循环依赖检测 / 错误分类（14 用例） |
| 集成测试 | `tests/integration_test.py` | 完整链路 + 异常场景（15 用例） |
| 构建引擎测试 | `tests/test_build.cpp` | 工具链探测 / 真实编译产物 / 错误定位 / 修复重编译 / 缺链接脚本 / 缺工具链 / CMake 策略 / 真实大模型修复（53 用例，`--llm` 触发联网） |
| 外设组件测试 | `tests/test_periph.cpp` | 组件库 / 需求→组件 / 三场景真实编译 / 引脚·复用·中断·时钟冲突 / USART2·多定时器（80 用例） |
| 工程理解测试 | `tests/test_project.cpp` | 导入复制 / ZIP 穿越防护 / 补丁重叠与原子回滚 / 路径安全 / 符号与 include / 修改后编译（58 用例） |
| **任务成功判定测试** | `tests/test_task_eval.cpp` | skipped/pending/缺步骤/编译失败/产物缺失/导出失败/修改文件缺失（18 用例） |
| 构建验收测试 | `tests/build_acceptance.py` | 端到端真实构建、产物下载、验证等级、Arduino 诚实降级（35 用例） |
| 外设验收测试 | `tests/periph_acceptance.py` | 三场景端到端 + 组件库接口 + ZIP/产物 + 旧模板回归（92 用例） |
| 工程修改验收测试 | `tests/project_acceptance.py` | 导入 → 计划/Diff → 确认 → 编译 → 交付 → 回滚 → 不合理需求 → ZIP 导入（48 用例） |
| Agent 闭环测试 | `tests/agent_build_fix_test.py` | 故障注入→AI 修复；工具链缺失→任务必须失败（11 用例，自动拉起独立服务进程） |
| **最终集成 / 异常验收** | `tests/final_integration.py` | 环境与接口、生成闭环、改工程闭环、非法输入/路径穿越/不支持需求/取消/损坏工程、无 Key 降级、无工具链（90 用例） |
| **缺陷回归与安全测试** | `tests/robustness_regression.py` | ZIP 穿越/保留名/ADS/本地头伪造/特殊文件/大小伪造/符号链接/炸弹、超步数、导出失败、编译失败且修复不可用（41 用例） |
| **Studio 浏览器验收** | `tests/studio_e2e.mjs` | Edge headless + CDP 真实点击：导入（目录 + 含目录条目的 ZIP）→审批 Diff→编译→ZIP→生成工程→记忆/工具/环境依赖/学习库/讲解→响应式→控制台/网络（46 用例） |

共 13 套测试、**601 项断言**，全部通过（`test_build` 的 `--llm` 会真实联网调用大模型）。详见 [`ROBUSTNESS_REPORT.md`](ROBUSTNESS_REPORT.md) 与 [`FINAL_ACCEPTANCE.md`](FINAL_ACCEPTANCE.md)。

运行方式：
```bash
# 单元测试
g++ -std=c++17 -O1 -static -Isrc -Iinclude tests/test_core.cpp -o tests/test_core.exe && ./tests/test_core.exe

# 构建引擎测试（加 --llm 会真实调用大模型验证修复闭环）
g++ -std=c++17 -O1 -static -Isrc -Iinclude tests/test_build.cpp src/build.cpp src/llm.cpp src/tools.cpp src/diagram.cpp src/periph.cpp src/project.cpp -o tests/test_build.exe -lws2_32 -lwinhttp
./tests/test_build.exe --llm

# 外设组件测试（含三场景真实编译）
g++ -std=c++17 -O1 -static -Isrc -Iinclude tests/test_periph.cpp src/periph.cpp src/build.cpp src/llm.cpp -o tests/test_periph.exe -lws2_32 -lwinhttp
./tests/test_periph.exe

# 工程理解 / 修改测试
g++ -std=c++17 -O1 -static -Isrc -Iinclude tests/test_project.cpp src/project.cpp src/build.cpp src/llm.cpp -o tests/test_project.exe -lws2_32 -lwinhttp
./tests/test_project.exe

# 任务成功判定测试
g++ -std=c++17 -O1 -static -Isrc -Iinclude tests/test_task_eval.cpp src/task_eval.cpp -o tests/test_task_eval.exe
./tests/test_task_eval.exe

# 接线图 / 电路图生成测试
g++ -std=c++17 -O1 -static -Isrc -Iinclude tests/test_diagram.cpp src/diagram.cpp -o tests/test_diagram.exe
./tests/test_diagram.exe

# 集成 / 验收测试（先启动服务 ./minibuddy.exe）
python tests/integration_test.py
python tests/build_acceptance.py
python tests/periph_acceptance.py
python tests/project_acceptance.py
python tests/agent_build_fix_test.py     # 自动在 8090/8091 端口拉起独立服务
python tests/final_integration.py        # 最终集成 + 异常验收（90 项，会自动拉起 8097/8098）
python tests/robustness_regression.py    # 缺陷回归 + ZIP 安全（41 项，会自动拉起 8111/8112/8113）

# Studio 前端浏览器验收（Edge headless + CDP 真实点击）
node tests/studio_e2e.mjs
```

## 十八、最终验收与答辩

完整报告见 [`FINAL_ACCEPTANCE.md`](FINAL_ACCEPTANCE.md)。核心结论：

- **13 套测试 / 601 项断言全部通过**，0 失败（含本轮新增的 18 项任务判定 + 41 项缺陷回归）
- 生成任务 `task_162`：DHT11 报警工程，真实编译 `artifacts`，Flash 4352 B / RAM 1584 B
- 改工程任务 `task_150`：修改 5 个文件，真实编译 `artifacts`，Flash 3888 B / RAM 1664 B，ZIP/报告/回滚全部验证
- Studio 浏览器验收 46 项：**控制台 0 错误、0 未捕获异常、0 失败 API 请求**
- 异常全覆盖：无 API Key、工具链缺失、任务取消、损坏工程、非法输入、ZIP 路径穿越、不支持需求

### 答辩演示（约 6 分钟）

1. `start.bat` 启动 → 打开 Studio，介绍四区布局
2. 「导入工程」→ `data/sample_project` → 自动切「改工程」
3. 输入“增加按键控制 LED……串口输出状态” → 观察 DAG/事件流
4. 「修改对比」审核 Diff → 确认应用
5. 「构建验证」看验证阶梯/Flash/RAM/产物 → 点击诊断跳转源码行
6. 「成品」下载 ZIP / 修改报告 / 变更清单（可选演示撤销）
7. 切「生成」模式演示 DHT11 报警工程
8. 展示记忆 / 工具清单 / 学习库 / AI 讲解，最后运行 `python tests/final_integration.py` 摘要

截图：`docs/screenshots/studio_3_plan.png`（计划与 Diff）、`studio_4_done.png`（交付）、`studio_6_generate.png`（DAG）、`studio_5_narrow.png`（响应式）。

### 明确未测试

真机烧录与硬件验证、Keil/IAR 构建、ESP32/NXP/TI 后端、多用户并发、真实移动端矩阵、>3000 文件超大工程。

## 十一、真 IDE 能力（可直接改代码并保存到本地）

代码区已从「只读高亮表格」换成 **Monaco 编辑器**（前端本地 vendor，离线可用，无 CDN 依赖）：

| 能力 | 说明 |
|------|------|
| 可编辑 | Monaco 0.58，C/C++ 语法高亮、多光标、查找替换、撤销重做 |
| 可保存 | `Ctrl+S` 或「保存 Ctrl+S」写回磁盘；标签打未保存圆点；关标签/关页面前提示 |
| 打开本地文件夹 | 资源管理器左上 📂 选择任意目录，递归建树（跳过 `.git` / `node_modules` / `.mwb-trash`） |
| 新建本地工程 | 顶部「新建工程」，选择保存位置，创建 STM32F103C8T6 SPL/Keil、Arduino 或空工程 |
| 最近工程 | 打开的本地文件夹记录在当前浏览器中，可从左侧重新打开 |
| 文件操作 | 文件树右键：新建文件 / 新建文件夹 / 重命名 / 删除（删除进 `.mwb-trash`，可找回） |
| 产物联动 | 任务完成后自动把 `output/<task>/project` 绑定为工作区，改完直接保存 |
| 安全边界 | 写操作必须落在所选工作区内；系统目录拒绝写入；路径穿越 403；mtime 冲突 409 |

接口定义见 `API.md` 的「本地文件夹读写 API」。回归测试：

本地目录直接编辑原文件。ZIP 工程编辑解压后的工作目录。右侧 Agent 修改本地工程时从当前磁盘建立快照，审核后保存到任务工作副本。打开工程的操作参考 VS Code 的文件夹工作区，记忆编辑参考 Mem0 的按 ID 查看和更新接口。[VS Code](https://github.com/microsoft/vscode-docs/blob/main/docs/editor/workspaces.md)、[Mem0](https://github.com/mem0ai/mem0/blob/main/mem0/memory/main.py)

```bash
node tests/ide_e2e.mjs                        # 打开文件夹 -> 编辑 -> 保存到磁盘
node tests/task_workspace_binding_check.mjs   # 任务产物绑定为可编辑工作区
node tests/multifile_fallback_check.mjs       # AI 多文件显式降级 + 产物工程树
```

### 多文件代码生成与原子落盘

简单外设任务使用已有模板或组件组合；复杂业务根据原始需求定制开发。没有模型 Key 时，下面几类常见课设句子走规则模板，并交付固件、`wiring.md`、`wiring.svg`、`circuit.svg`、BOM 和 ZIP：按住点亮/松开熄灭、按下翻转、独立蜂鸣器驱动、串口周期发送固定字符串、DHT11 读取后串口打印。STM32 默认 STM32F103C8T6；句子里写了 Arduino Uno 或 ESP32 时走已有的 Arduino 草图模板。图纸仍由已分配引脚生成。状态机、滤波、协议解析、非默认引脚和未支持的芯片仍进入定制流程。定制失败会保留诊断，不会用 TODO 骨架冒充完成。

定制流程先规划模块、依赖和公共接口，再按头文件、驱动、主程序、说明文档的顺序逐文件生成。
每轮携带原始需求、完整模块方案和已生成的头文件；文件正文不再塞入一个大型 JSON。
截断、临时网络错误和限流会有限重试，鉴权失败则明确提示。单次接收超时提高到 120 秒。
定制任务失败会保留诊断及生成中的文件，不会把其他示例当作需求完成。

STM32 自动组装 SPL 基础文件、独立驱动、Keil 工程及 Markdown 说明，并按实际使用加入标准库驱动。
检测到官方 SPL、CMSIS、Arm 工具链及 F103 GNU 启动/链接文件时，执行真实编译、链接和 ELF/HEX/BIN/MAP 生成，
根据编译或跨文件链接诊断有限轮次修复。缺少完整环境时如实保留语法检查等级，已知编译错误不会当成交付成功。
生成失败不再用 TODO 驱动骨架代替完整实现。具体验证等级见 BUILD_STATUS.md；硬件测试仍需实际开发板。
Arduino 输出可在 Arduino IDE 打开的草图目录。详见 [复杂任务验收](docs/COMPLEX_TASK_RELIABILITY.md)。

文件落盘改为事务式：**全量校验 → 写暂存目录 → 原子替换 `project/`**，中途任一步失败回滚，不会留下半成品工程。

| 环境变量 | 作用 |
|---------|------|
| `MINIBUDDY_NO_MULTIFILE=1` | 强制走内置模板（答辩求稳 / 无网环境） |
| `MINIBUDDY_NO_AI_REPAIR=1` | 关闭编译失败后的 AI 自动修复 |
| `MINIBUDDY_SPL_F1=<目录>` | 指定 STM32F10x 标准外设库路径，用于 Keil SPL 工程真实编译 |
