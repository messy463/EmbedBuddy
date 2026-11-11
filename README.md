# MiniEmbedBuddy · 单片机快速工程生成 Agent

一个聚焦**单片机嵌入式开发辅助**的本地智能体（C++ 大作业）。用户用一句自然语言描述需求，Agent 自动解析需求 → 规划 **DAG 任务图** → 依次调用工具（查板卡、校验引脚、生成代码、组装工程、打包 ZIP）→ 产出可编译的工程文件 + 接线文档，并**记录全部事件用于回放**。

复刻 WorkBuddy 内核：**一句话 → 自己拆步骤 → 调工具 → 交成品**。

## 一、快速开始

### 环境要求
- Windows + MinGW-w64 `g++`（已用 g++ 15.2 验证）
- 无需第三方库：`cpp-httplib`、`nlohmann/json` 均为单头文件，已放 `include/`

### 编译与运行
```bash
bash build.sh        # 一键编译（静态链接，产出 minibuddy.exe）
./minibuddy.exe      # 启动服务
# 浏览器打开 http://localhost:8080
```

Windows 用户也可以直接双击项目根目录的 `start.bat`。脚本会自动切换到正确的工程目录、启动服务并打开浏览器；黑色窗口需要保持打开。

### 答辩演示案例
| 一句话输入 | 产出 |
|-----------|------|
| Arduino Uno，每隔 500ms 闪烁 LED，输出完整工程和接线说明 | Arduino 工程 + wiring.md + ZIP |
| 使用 STM32F103C8T6，读取 DHT11 温湿度，大于 35℃ 开启蜂鸣器报警，输出完整 HAL 工程，给出引脚接线说明 | HAL 工程（main.c + dht11.c/h）+ wiring.md + ZIP |

产物：`output/<task_id>/project/`（工程文件）、`project.zip`（可下载）、`events.json`（事件流）、`execution_log.md`（过程记录）。

## 二、架构

```
Web 前端（DAG 可视化 + 事件流 + 成品预览 + ZIP 下载）
        │  HTTP（轮询事件流）
        ▼
C++ 调度内核（自研核心）
  规划器 ──▶ 调度器 ──▶ 工具执行器
  (需求解析) (DAG拓扑层) (8 个插件)
  事件溯源存储 · 沙箱 · 会话记忆
        │                │
        ▼                ▼
   LLM API(DeepSeek)   板卡库 / 代码模板
```

核心是**自实现的「规划 → 执行」主循环**（对应大作业红线）：
1. **需求解析**：规则引擎识别 MCU 型号、外设（DHT11/蜂鸣器/LED/按键/电机）、逻辑（温度阈值/闪烁周期）；LLM 可选增强，失败自动降级
2. **DAG 规划**：拆解为带依赖关系的步骤图（`deps` + 拓扑 `layer`）
3. **拓扑调度**：按层执行，维护步骤间数据上下文
4. **事件溯源**：每步产生事件（step_start / tool_call / step_done / step_fail），落盘供回放

## 三、工具插件（11 个，覆盖读/算/产）

| 工具 | 类别 | 说明 |
|------|------|------|
| `board_info_query` | 读 | 查询开发板参数、引脚映射、支持外设 |
| `file_reader` | 读 | 读取用户上传的已有代码/ioc 配置 |
| `pin_validate` | 算 | 引脚冲突、复用冲突、电压/驱动风险校验 |
| `firmware_codegen` | 产 | 生成 C 代码（HAL/Arduino、DHT11 驱动） |
| `hardware_doc_generator` | 产 | 生成 wiring.md 接线文档与器件清单 |
| `bom_generator` | 产 | 生成带参考价的 BOM 物料清单 |
| `compile_invoker` | 算 | 编译/语法验证，报错自动回传大模型修复 |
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
│   ├── tools.cpp     # 板卡库 + 8 个工具 + ZIP 打包
│   ├── agent.h/.cpp  # 内核（需求解析/DAG规划/拓扑调度/事件溯源/LLM）
│   └── main.cpp      # HTTP 服务
├── frontend/index.html
├── data/sample.ioc   # 示例配置文件（供 file_reader 演示）
├── config.json       # 端口与 LLM 配置
├── build.sh          # 一键编译
└── output/           # 成品输出（运行时生成）
```

## 七、对应大作业要求

| 要求 | 落实 |
|------|------|
| 不少于 4 个工具，覆盖读/算/产 | 11 个工具 |
| 执行过程可见 | 前端 DAG + 步骤 + 事件流实时展示 |
| 一句话 → 成品 | 两个 Demo 现场演示 |
| 通过 API key 接入大模型 | config.json + 降级机制 |
| 前端界面 | 网页：DAG/事件/成品/ZIP 下载 |
| 红线（规划→执行自实现） | 内核主循环完全自写 |
| 加分项 | 动态规划+反馈闭环、自动错误重试与重新规划、任务取消、编译验证闭环、硬件调试诊断、BOM 物料清单、代码行级讲解、事件溯源回放、多轮上下文记忆、危险操作二次确认、目录沙箱、技能插件化、失败降级 |

## 八、多轮记忆与危险确认

- **多轮上下文记忆**：Agent 维护会话历史（保留最近 10 条任务摘要）。用户后续任务未指定平台时，自动复用上次的平台/MCU；LLM 需求解析也会注入历史上下文。前端「会话记忆」面板展示。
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

## 十、四大闭环增强能力

### 1. 编译验证闭环（compile_invoker）
生成的代码紧接着做一次**编译/语法验证**：自动探测本机编译器（`arm-none-eabi-gcc` / `arduino-cli` / `pio` / `g++` / `gcc`）。检测到交叉编译器时走真实编译；否则降级为 **g++/gcc 语法检查**（内置 STM32 HAL 与 Arduino 的 stub 头文件）。编译报错会自动回传大模型修复并重试（最多 3 轮），前端成品区展示「✓ 编译验证通过 / ✗ 未通过」徽标，如实标注验证方式，绝不伪造编译成功。

### 2. 硬件调试诊断助手（debug_diagnose）
内置常见故障知识库（串口乱码、I2C 无应答、HardFault 死机、定时器不触发、ADC 漂移、GPIO 无输出、烧录失败、DHT11 读取失败等），结合大模型推理，输出**排查步骤树**（最可能原因 → 先易后难排查步骤 → 修复建议）。前端「调试诊断」视图一键体验，接口 `POST /api/debug`。

### 3. BOM 物料清单（bom_generator）
生成工程时同步产出**带参考价的 BOM 表**：元件名称、参数、封装、数量、参考单价、合计总价，落盘 `bom.md`，前端成品区以表格 + 总价展示。

### 4. 代码行级讲解
成品代码视图支持**点击任意行号**，调用大模型讲解该行代码（做了什么、涉及哪些寄存器/API、为什么需要），接口 `POST /api/explain`。面向初学者，逐行讲透。

## 十一、风险说明

- 编译验证在无交叉编译器时降级为**语法检查**（g++/gcc + stub 头文件），结果如实标注，不等同于真实硬件编译。
- LLM 生成的 C 代码不保证 100% 正确；核心价值在于 **Agent 调度与可观测执行流程**，而非零 bug 代码。
- 安装 PlatformIO CLI 或 `arm-none-eabi-gcc` 后，`compile_invoker` 会自动升级为真实编译。

## 十二、外部资源导航

集成常用嵌入式开发外部资源，帮助快速定位与跳转：

- **在线仿真（header 醒目入口 ⚡）**：Wokwi、Tinkercad Circuits、嘉立创 EDA 专业版、Falstad
- **资源导航视图**（侧边栏「🔗 资源导航」）：
  - 在线仿真：Wokwi / Tinkercad / 嘉立创 EDA / Falstad
  - 元器件采购：立创商城 / 得捷 Digi-Key / 贸泽 Mouser
  - 芯片官网：ST / TI / Microchip / 乐鑫 / NXP / 瑞萨
- **元器件官网自动关联**：任务涉及芯片时，成品区自动附带「🏭 芯片官网 + 📄 数据手册」按钮；BOM 物料清单中每个元件名可点击，MCU/传感器跳转厂商官网，通用元件（LED/电阻/蜂鸣器等）跳转立创商城采购页。

## 十三、测试

| 测试 | 位置 | 说明 |
|------|------|------|
| 单元测试 | `tests/test_core.cpp` | DAG 格式校验 / 循环依赖检测 / 错误分类（14 用例） |
| 集成测试 | `tests/integration_test.py` | 完整链路 + 异常场景（14 用例） |

运行方式：
```bash
# 单元测试
g++ -std=c++17 -O1 -static -Isrc -Iinclude tests/test_core.cpp -o tests/test_core.exe && ./tests/test_core.exe

# 集成测试（先启动服务 ./minibuddy.exe）
python tests/integration_test.py
```
