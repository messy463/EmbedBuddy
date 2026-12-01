# MiniEmbedBuddy 项目介绍与使用指南

> 一个面向单片机（STM32 / Arduino）开发的本地 AI Agent 工作台：  
> **一句话描述需求 → 自动规划任务 → 调用工具生成/修改工程 → 真实编译 → 交付可下载的工程与报告。**
>
> 本文是面向使用者的完整介绍与操作手册；开发细节、接口字段与验收数据见：
> [`README.md`](README.md)、[`API.md`](API.md)、[`FINAL_ACCEPTANCE.md`](FINAL_ACCEPTANCE.md)。
>
> 第一次使用请先看更直白的逐步说明书：[`USER_MANUAL.md`](USER_MANUAL.md)。

---

## 目录

1. 这是什么
2. 能做什么
3. 工作原理
4. 快速开始（5 分钟跑起来）
5. 界面导览
6. 使用教程
7. 提示词怎么写
8. 项目目录结构
9. 工具与 API 速查
10. 测试与验收
11. 常见问题（FAQ）
12. 已知限制
13. 版本与提交记录
14. 5 分钟演示路线

---

## 1. 这是什么

MiniEmbedBuddy 是一个 **Windows 本地运行的嵌入式 AI 助手**，由三部分组成：

| 组成 | 说明 |
|------|------|
| **C++ Agent 内核** | 自研 DAG 任务调度、工具插件、反馈重试、事件溯源（未使用 LangChain/CrewAI） |
| **真实构建引擎** | 调用本机 `arm-none-eabi-gcc` + STM32CubeF1，真实编译出 ELF/HEX/BIN/MAP |
| **MiniEmbedBuddy Studio** | 类 IDE 的 Web 工作台：资源管理器、代码编辑器、DAG、Diff、构建、终端、AI 对话 |

它解决两类问题：

1. **从零生成**：用一句话生成可编译的 STM32 HAL 工程（LED、按键、串口、定时器、PWM、DHT11 等）。
2. **改现有工程**：导入自己的 STM32 工程，用自然语言描述修改，AI 给出最小补丁和 Diff，确认后自动应用、编译、交付，可撤销。

所有“编译成功 / Flash 占用 / 产物”均来自真实工具链，**不会伪造**；不能编译时会明确失败并说明原因。

---

## 2. 能做什么

### 2.1 核心能力

| 能力 | 说明 |
|------|------|
| 自然语言生成工程 | 解析需求 → 规划 DAG → 生成 HAL 代码 → 组装工程 → 编译 → 打包 ZIP |
| 外设组合 | 6 类组件（GPIO 输入/输出、EXTI、USART、TIMER、PWM）按需求组合，自动分配真实 STM32F1 引脚 |
| 冲突检查 | 引脚重复、USART/定时器复用、中断优先级、时钟资源冲突 |
| 真实编译 | Arm GNU Toolchain 交叉编译；产出 ELF/HEX/BIN/MAP；解析 Flash/RAM |
| 错误定位与修复 | 编译错误定位到文件:行；AI 生成补丁后自动重编译（最多 2 轮） |
| 工程导入 | 本地目录或 ZIP；ZIP 支持 `stm32_xxx/` 目录条目并自动展平单层根目录；防路径穿越；文件数/大小上限 |
| 代码理解 | 文件索引、`#include` 依赖、函数/宏符号、外设使用、MCU/构建体系识别（确定性分析） |
| 跨文件修改 | LLM 生成最小补丁 + Diff → 用户确认 → 应用到工作副本 → 编译 → 交付 |
| 撤销修改 | 工作副本恢复为导入快照，删除修改版 ZIP/报告 |
| 交付物 | 工程 ZIP、ELF/HEX/BIN/MAP、Diff、变更清单、修改报告、构建日志 |
| 辅助工具 | 原理图助手（PDF）、硬件故障诊断、学习库、会话记忆、AI 行级代码讲解、资源导航、环境依赖检测/安装 |

### 2.2 支持范围

| 项目 | 支持情况 |
|------|----------|
| STM32F103C8T6（Cortex-M3，64KB Flash / 20KB RAM） | ✅ 完整支持（真实编译） |
| Arduino Uno（ATmega328P） | ✅ 模板生成（无本地 Arduino 编译时如实降级） |
| STM32 其它 F1 型号 | ⚠️ 部分（生成按 F103 处理） |
| Keil / IAR 工程 | ⚠️ 可导入分析，构建统一走 arm-direct |
| STM32CubeIDE / CMake 结构工程 | ✅ 优先支持导入与修改 |
| ESP32 / NXP / TI | ❌ 平台接口预留，未实现后端 |
| 真机烧录 / 硬件验证 | ❌ 不执行，报告中明确标注“未烧录/未真机验证” |

---

## 3. 工作原理

```
用户一句话
   │
   ▼
┌──────────────────────────── C++ Agent 内核 ────────────────────────────┐
│ 需求解析 → 规划（规则 / LLM）→ DAG 拓扑执行 → 工具调用                  │
│                    ▲                    │                              │
│                    └── 失败重试 / 重规划 / 用户取消 ◀── 反馈             │
└───────────────────────────────┬────────────────────────────────────────┘
                                │ 16 个工具插件
        ┌───────────────────────┼────────────────────────┬──────────────────┐
        ▼                       ▼                        ▼                  ▼
  板卡/引脚/外设库        HAL 代码生成            真实构建引擎        工程组装/打包
  （pin_validate 等）   （firmware_codegen）   （compile_invoker）   （file_writer 等）
                                │                        │
                                └──────────┬─────────────┘
                                           ▼
                            output/<task>/ 工程 + ZIP + 报告 + 产物
                                           │
                                           ▼
                         Studio：DAG / 代码 / Diff / 构建 / 终端 / 下载
```

**工程修改（改现有工程）额外流程：**

```
导入工程 → 扫描理解 → LLM 生成补丁计划 → 校验 → Diff →【等待用户确认】
        → 复制工作副本 → 应用补丁 → 真实编译 → 导出 ZIP/报告/变更清单 →（可撤销）
```

---

## 4. 快速开始（5 分钟跑起来）

### 4.1 环境要求

**必需：**

| 依赖 | 要求 |
|------|------|
| Windows 10/11 x64 | WinHTTP / CreateProcessW |
| MinGW-w64 g++ | 建议 13+，实测 15.2.0 |
| 本仓库代码 | 已内置 `cpp-httplib`、`nlohmann/json` 单头文件 |

**STM32 真实编译需要：**

| 依赖 | 默认路径 |
|------|----------|
| Arm GNU Toolchain | `C:\ST\STM32CubeCLT_*\GNU-tools-for-STM32\bin`（自动探测） |
| STM32CubeF1 | `%USERPROFILE%\STM32Cube\Repository\STM32Cube_FW_F1_*`（自动探测） |

**可选：**

- DeepSeek / OpenAI 兼容 API Key（改工程、AI 修复、讲解需要；无 Key 时生成任务自动降级为规则引擎）
- Python 3.10+（运行验收测试）
- Microsoft Edge（运行浏览器 E2E）

### 4.2 获取并进入项目

```bash
cd "C:\Users\ZYC\Desktop\C++大作业"
```

如果你是从 Gitee 克隆：

```bash
git clone https://gitee.com/zhuyuchen922124/qianrushigongchengfuzhuagen.git
cd qianrushigongchengfuzhuagen
```

### 4.3 配置（可选但推荐）

```bash
cp config.example.json config.json
```

编辑 `config.json`：

```json
{
  "port": 8080,
  "llm": {
    "enabled": true,
    "api_key": "sk-你的Key",
    "host": "https://api.deepseek.com",
    "path": "/chat/completions",
    "model": "deepseek-chat"
  }
}
```

说明：

- `api_key` 也可以留空 → 生成任务仍可用（规则引擎），**改现有工程会明确失败**并提示需要配置 Key。
- 不想暴露 Key 也可以用环境变量：`set MINIBUDDY_LLM_API_KEY=sk-...`
- `config.json` 已加入 `.gitignore`，不会被提交。
- 也可以在 Studio 顶部「API」按钮里配置并「测试连接」。

### 4.4 编译

```bash
bash build.sh
```

成功后生成 `minibuddy.exe`（约 6 MB，静态链接，无需 DLL）。

> ⚠️ **编译前必须先关闭正在运行的服务**：Windows 不允许覆盖正在使用的 exe，否则会报
> `cannot open output file minibuddy.exe: Permission denied`。
> `build.sh` 会先检测并给出提示；也可执行 `taskkill /IM minibuddy.exe /F` 后再编译。

### 4.5 启动

**方式一（推荐）：双击 `start.bat`**

脚本会读取 `config.json` 的端口、启动服务并打开浏览器；黑色命令行窗口需要保持打开。

**方式二：命令行**

```bash
./minibuddy.exe
```

看到监听提示后，浏览器打开：

```
http://localhost:8080
```

### 4.6 验证是否正常

先运行环境自检（推荐）：

```bash
python check_env.py
```

它会逐项检查：`minibuddy.exe`、前端文件、`config.json`、API Key、服务端口、Studio 首页、静态资源、16 个工具、Arm 工具链、CubeF1、Edge、pypdf、`output/` 可写性，并给出修复建议。

也可以直接请求健康检查：

```bash
curl http://127.0.0.1:8080/api/health
```

应返回类似：

```json
{"ok": true, "service": "MiniEmbedBuddy", "port": 8080}
```

Studio 顶部右侧会显示：

- `deepseek-chat · 已连接`（LLM 正常）
- 或 `规则引擎`（未配置 Key，生成任务仍可用）

---

## 5. 界面导览

Studio 分为四个区域：

```
┌────────────────────────── 顶部：导入工程 / 新建任务 / LLM 状态 / 构建状态 / 主题 / API ──────────────────────────┐
├──────────────┬──────────────────────────────────────────────────────────────┬────────────────────────────────────┤
│ 左侧          │ 中间工作区                                                    │ 右侧 AI Agent                       │
│ 资源管理器    │ 代码 │ 任务流程 │ 修改对比 │ 构建验证 │ 成品                      │ 对话 / 模式切换 / 计划确认          │
├──────────────┴──────────────────────────────────────────────────────────────┴────────────────────────────────────┤
│ 底部终端：事件 | 编译日志 | 输出                                                                                  │
└──────────────────────────────────────────────────────────────────────────────────────────────────────────────────┘
```

![修改计划与 Diff](docs/screenshots/studio_3_plan.png)

### 左侧：资源管理器

- **工程文件**：树形目录，点击打开代码；有编译错误的文件标红
- **已导入工程**：历史导入的工程，点击载入
- **任务历史**：已完成/失败/取消的任务，点击回看
- **外设模块**：当前任务用到的组件（或组件库摘要）
- 顶部标签页：`资源管理器 / 外设（组件库） / 任务`
- 底部按钮：原理图助手、调试诊断、学习库、资源、会话记忆、工具清单、环境依赖

### 中间：工作区

| 标签 | 内容 |
|------|------|
| **代码** | 文件标签页、行号、C/C++ 语法高亮、错误行标记；点行号可定位 |
| **任务流程** | DAG 节点、依赖箭头、状态颜色（绿=完成、黄=执行中、红=失败、灰=等待） |
| **修改对比** | 逐行 Diff（绿色新增、红色删除、`@@` 分段），可复制 |
| **构建验证** | 构建环境、验证阶梯、Flash/RAM、产物下载、诊断表、编译日志尾部 |
| **成品** | 工程文件树、ZIP、修改报告、变更清单、保存学习库、撤销修改 |

### 右侧：AI Agent

- 顶部：`生成` / `改工程` 模式切换，任务状态徽章
- 对话区：用户需求、Agent 计划、编译结果、失败原因
- 修改计划卡：文件数/补丁数/新增数 + 「确认应用并编译」「查看 Diff」「取消」
- 底部：工程选择、输入框、取消/下载 ZIP/发送

### 底部：终端

- **事件**：后端真实事件流（step_start/step_done/tool_call/build_start…）
- **编译日志**：`arm-none-eabi-gcc` 真实输出
- **输出**：Studio 操作日志与错误

---

## 6. 使用教程

### 6.1 场景 A：一句话生成新工程

1. 打开 Studio，确认右侧模式为 **「生成」**
2. 在输入框输入需求，例如：

   ```
   使用 STM32F103C8T6 实现 LED 每 500ms 闪烁，并通过 USART1 每秒输出一次状态
   ```

3. 点击「发送」（或 `Ctrl+Enter`）
4. 观察：
   - 右侧 Agent 显示“已创建任务”“已生成执行计划”
   - 中间「任务流程」节点依次变绿
   - 底部「事件」滚动真实事件
5. 完成后：
   - 「构建验证」查看验证阶梯、Flash/RAM、ELF/HEX/BIN/MAP 下载
   - 「成品」查看文件树，点「下载工程 ZIP」
   - 代码标签页会自动打开 `Core/Src/main.c`

![生成任务与文件树](docs/screenshots/studio_6_generate.png)

**支持的提示词示例：**

```
使用 STM32F103C8T6 实现按键控制 LED，每次按下翻转状态，并通过 USART1 输出当前状态
使用 STM32F103C8T6 读取 DHT11 温湿度，大于 35℃ 开启蜂鸣器报警，输出完整 HAL 工程
使用 STM32F103C8T6 输出 1kHz、50% 占空比的 PWM 波
Arduino Uno，每隔 500ms 闪烁 LED，输出完整工程和接线说明
```

### 6.2 场景 B：修改现有工程（核心功能）

**Step 1：导入工程**

- 顶部「导入工程」→ 输入本地目录路径（推荐 `data/sample_project`）或选择 ZIP → 「导入」

**Step 2：确认导入结果**

- 左侧「工程文件」出现文件树
- 右侧模式自动切到 **「改工程」**，底部显示所选工程
- 可以点开 `Core/Src/main.c` 查看原代码

**Step 3：描述修改需求**

```
在我现有 STM32F103 工程中增加按键控制 LED 的功能，每次按下改变 LED 状态，同时通过串口输出状态。
```

**Step 4：审核修改计划**

- 任务状态变为 **「待确认」**
- 中间自动切到「修改对比」，逐行查看 Diff
- 右侧计划卡显示涉及文件、补丁数、新增文件数

**Step 5：确认应用**

- 点「确认应用并编译」
- 系统复制工作副本 → 应用补丁 → 真实编译
- 编译失败会自动尝试 AI 修复（最多 2 轮），仍失败则任务失败并说明原因

**Step 6：查看结果与下载**

- 「构建验证」：验证阶梯、Flash/RAM、产物
- 「成品」：文件树（含新增模块）、下载 ZIP / 修改报告 / 变更清单
- 「保存到学习库」可留档

![交付成品与构建结果](docs/screenshots/studio_4_done.png)

**Step 7（可选）：撤销修改**

- 「成品」→「撤销修改」→ 工作副本恢复为导入快照，修改版 ZIP/报告删除

> 重要：**确认前不会修改原工程**；所有改动先在工作副本中进行。

### 6.3 场景 C：构建验证与错误定位

1. 打开「构建验证」
2. 查看顶部「构建环境」：工具链/固件包是否可用
3. 查看验证阶梯：

   ```
   语法检查 → 目标平台编译 → 链接 → 产物生成 →（烧录：未执行）→（真机：未执行）
   ```

4. 若有编译错误，诊断表会显示 `文件:行`、错误信息与代码上下文
5. **点击诊断行** → 自动切到代码标签并定位到对应行（行号标红）
6. 底部「编译日志」可查看完整 gcc 输出

### 6.4 场景 D：交付物说明

每次成功任务都会在 `output/<task_id>/` 生成：

| 文件/目录 | 内容 |
|-----------|------|
| `project.zip` | 完整工程（源码、头文件、CMakeLists、README、链接脚本、启动文件等） |
| `build/fw.elf` | 可调试 ELF |
| `build/fw.hex` | 烧录用 HEX |
| `build/fw.bin` | 二进制固件 |
| `build/fw.map` | 链接映射（查看符号/段大小） |
| `build/build_report.md` | 构建验证报告（含 Flash/RAM、阶梯、诊断） |
| `diff.patch` | 修改前后 Diff（改工程任务） |
| `CHANGES.md` | 变更清单（改工程任务） |
| `MODIFY_REPORT.md` | 工程修改报告（改工程任务） |
| `events.json` | 完整事件流（可回放） |

用 ST-Link / DAP-Link 等工具把 `fw.hex` 烧录到板子即可（本工具不执行烧录）。

### 6.5 场景 E：辅助工具

| 工具 | 入口 | 说明 |
|------|------|------|
| 原理图助手 | 左下「原理图助手」 | 上传芯片手册 PDF，提取电气参数/典型电路/要点；首次缺少 `pypdf` 时可点「授权自动安装」，安装后自动重新解析 |
| 调试诊断 | 左下「调试诊断」 | 描述故障现象，给出可能原因、排查步骤、修复建议 |
| 学习库 | 左下「学习库」 | 查看已保存工程条目；任务完成后「保存到学习库」 |
| 资源导航 | 左下「资源」 | Wokwi/Tinkercad/立创/ST/TI 等链接 |
| 会话记忆 | 左下「会话记忆」 | 最近需求记录 |
| 工具清单 | 左下「工具清单」 | 查看 16 个工具及说明 |
| 环境依赖 | 左下「环境依赖」 | 检测 Python / pypdf / Arm 工具链 / CubeF1；pypdf 可授权一键安装，工具链给出官方下载入口 |
| AI 代码讲解 | 编辑器上方「AI 讲解」 | 点击某行 → 讲解该行代码、涉及寄存器/API、为什么这样写 |

### 6.6 任务历史与深链接

- 左侧「任务」标签页：历史任务列表，点击回看代码/DAG/构建/成品
- 深链接（可收藏/分享给同学演示）：

  ```
  http://localhost:8080/#task=<你的任务ID>
  http://localhost:8080/#task=<你的任务ID>&tab=dag
  http://localhost:8080/#project=<你的工程ID>
  ```

  可用 `tab=` 值：`code` / `dag` / `diff` / `build` / `result`；任务/工程 ID 可从左侧列表或接口响应中获得。

---

## 7. 提示词怎么写

### 7.1 推荐结构

```
[芯片/开发板] + [外设/功能] + [触发条件/参数] + [输出要求]
```

好例子：

```
使用 STM32F103C8T6，PA0 接按键（上拉输入），PC13 接 LED，
按键按下翻转 LED，并通过 USART1（115200）输出 LED 状态。
```

### 7.2 支持的关键词（生成模式）

| 关键词 | 组件 |
|--------|------|
| LED / 灯 / 闪烁 | GPIO 输出 |
| 按键 / button / KEY | GPIO 输入 + 消抖 |
| 中断 / EXTI | 外部中断 |
| 串口 / USART / UART / 打印 | USART |
| 定时器 / timer / 周期 | TIMER |
| PWM / 占空比 / 呼吸灯 | PWM |
| DHT11 / 温湿度 / 蜂鸣器 | 传感器/执行器模板 |

参数可写：`间隔 500ms`、`波特率 115200`、`阈值 35℃`、`PWM 1kHz / 50%`。

### 7.3 改工程模式的写法

- 说明“在现有工程中增加/修改什么”，不要要求换芯片或删除工程（会被拒绝）
- 例子：

  ```
  在现有工程中把 LED 闪烁周期从 500ms 改成 200ms
  在现有工程中增加按键中断，按下时通过串口发送 "KEY"
  ```

### 7.4 会被拒绝的需求（确定性拦截）

- 换芯片/平台（ESP32、Arduino 改 STM32 等）
- 删除工程/删除所有文件
- 烧录到板子
- 描述过短（如“好”“改一下”）

拒绝时任务 `failed`，工程不会被修改。

---

## 8. 项目目录结构

```
C++大作业/
├── src/                    # C++ 服务端
│   ├── main.cpp            # HTTP 路由、静态资源托管
│   ├── agent.cpp/.h        # Agent 内核：规划、DAG 调度、重试、取消、工作区
│   ├── tools.cpp           # 16 个工具插件 + ZIP 打包
│   ├── build.cpp/.h        # 真实构建引擎（工具链、编译、诊断、产物、AI 修复）
│   ├── periph.cpp/.h       # 外设组件库 + STM32F1 平台适配 + 冲突检查
│   ├── project.cpp/.h      # 工程导入、代码理解、补丁、Diff、回滚
│   ├── llm.cpp/.h          # DeepSeek/OpenAI 兼容客户端
│   ├── library.cpp/.h      # 学习库
│   └── common.h / dag.h    # 类型、工具接口、DAG 校验
├── frontend/               # Studio 工作台（无需构建）
│   ├── index.html
│   ├── styles.css
│   └── js/                 # core / editor / dag / agent / app
├── include/                # cpp-httplib.h、json.hpp
├── data/sample_project/    # 改工程验收样例（CMake + HAL）
├── tests/                  # 13 套测试 + fixtures
├── docs/screenshots/       # 答辩截图
├── build.sh                # 一键编译
├── start.bat               # 一键启动（读配置端口 + 开浏览器）
├── config.example.json     # 配置模板
├── README.md               # 开发/架构说明
├── API.md                  # 接口文档
├── FINAL_ACCEPTANCE.md     # 最终验收报告
└── output/                 # 运行时产物（任务、ZIP、构建结果；已 gitignore）
```

---

## 9. 工具与 API 速查

### 9.1 16 个工具

| 工具 | 作用 |
|------|------|
| `board_info_query` | 查询板卡/芯片信息、引脚映射 |
| `pin_validate` | 引脚冲突、复用、电压/电流校验 |
| `file_reader` | 读取用户上传/工作区中的代码、ioc 等文件 |
| `firmware_codegen` | 生成 STM32 HAL / Arduino 代码（内部完成外设组件组合） |
| `hardware_doc_generator` | 生成接线文档 `wiring.md`，以及 `wiring.svg` 接线图和 `circuit.svg` 电路图 |
| `bom_generator` | 生成 BOM 物料清单 |
| `project_assemble` | 组装工程目录结构 |
| `file_writer` | 写入文件并打包 ZIP |
| `compile_invoker` | 真实交叉编译，产出 ELF/HEX/BIN/MAP |
| `build_error_analyze` | 解析编译错误、定位文件/行、AI 根因分析 |
| `debug_diagnose` | 硬件故障诊断 |
| `project_scan` | 扫描导入工程（文件/符号/依赖/外设） |
| `project_plan` | 生成跨文件修改计划 + Diff |
| `project_apply` | 确认后应用补丁到工作副本 |
| `project_export` | 导出 ZIP/报告/变更清单 |
| `report_exporter` | 生成 Agent 执行回放 HTML 报告 |

### 9.2 常用接口

| 方法 | 路径 | 说明 |
|------|------|------|
| GET | `/api/health` | 健康检查 |
| GET | `/api/workspace` | 任务历史 + 已导入工程 |
| POST | `/api/task` | 提交生成任务 |
| GET | `/api/task/:id` | 任务状态（步骤/事件/结果） |
| POST | `/api/confirm/:id` | 确认危险操作/修改计划 |
| POST | `/api/cancel/:id` | 取消任务 |
| GET | `/api/zip/:id` | 下载工程 ZIP |
| GET | `/api/artifact/:id/:name` | 下载 ELF/HEX/BIN/MAP |
| GET | `/api/build/:id/report` | 构建验证报告 |
| POST | `/api/project/import` | 导入工程（路径或 ZIP） |
| POST | `/api/project/:id/task` | 提交改工程任务 |
| GET | `/api/task/:id/diff` | 下载 Diff |
| GET | `/api/task/:id/changes` | 变更清单 |
| GET | `/api/task/:id/report` | 修改报告 |
| POST | `/api/task/:id/revert` | 撤销修改 |
| GET | `/api/toolchain` | 工具链探测 |
| GET | `/api/peripherals` | 组件库与平台能力 |
| GET/POST | `/api/llm` | 查看/保存 LLM 配置 |
| POST | `/api/llm/test` | 测试 LLM 连接 |

完整字段见 [`API.md`](API.md)。

---

## 10. 测试与验收

### 10.1 运行全部测试

```bash
# C++ 测试（需先编译测试可执行文件）
g++ -std=c++17 -O1 -static -Isrc -Iinclude tests/test_core.cpp -o tests/test_core.exe && ./tests/test_core.exe
g++ -std=c++17 -O1 -static -Isrc -Iinclude tests/test_build.cpp src/build.cpp src/llm.cpp src/tools.cpp src/diagram.cpp src/periph.cpp src/project.cpp -o tests/test_build.exe -lws2_32 -lwinhttp && ./tests/test_build.exe --llm
g++ -std=c++17 -O1 -static -Isrc -Iinclude tests/test_periph.cpp src/periph.cpp src/build.cpp src/llm.cpp -o tests/test_periph.exe -lws2_32 -lwinhttp && ./tests/test_periph.exe
g++ -std=c++17 -O1 -static -Isrc -Iinclude tests/test_project.cpp src/project.cpp src/build.cpp src/llm.cpp -o tests/test_project.exe -lws2_32 -lwinhttp && ./tests/test_project.exe
g++ -std=c++17 -O1 -static -Isrc -Iinclude tests/test_task_eval.cpp src/task_eval.cpp -o tests/test_task_eval.exe && ./tests/test_task_eval.exe

# Python 验收（需先启动服务）
python tests/integration_test.py
python tests/build_acceptance.py
python tests/periph_acceptance.py
python tests/project_acceptance.py
python tests/agent_build_fix_test.py
python tests/final_integration.py
python tests/robustness_regression.py

# 浏览器 E2E（Edge headless + CDP）
node tests/studio_e2e.mjs
```

### 10.2 实测结果（本机）

| 套件 | 断言 |
|------|------|
| `test_core` | 14 |
| `test_build --llm` | 53 |
| `test_periph` | 80 |
| `test_project` | 58 |
| `test_task_eval` | 18 |
| `integration_test` | 15 |
| `build_acceptance` | 35 |
| `periph_acceptance` | 92 |
| `project_acceptance` | 48 |
| `agent_build_fix_test` | 11 |
| `final_integration` | 90 |
| `robustness_regression` | 41 |
| `studio_e2e` | 46 |
| **合计** | **601 项，0 失败** |

真实任务示例：

- 生成：DHT11 报警工程，`artifacts`，Flash 4352 B / RAM 1584 B
- 改工程：样例工程修改 5 个文件，`artifacts`，Flash 3888 B / RAM 1664 B

> 测试会真实调用大模型与工具链，完整跑完约 20–40 分钟；详细结果见 [`FINAL_ACCEPTANCE.md`](FINAL_ACCEPTANCE.md)。

---

## 11. 常见问题（FAQ）

**Q1：顶部显示“规则引擎”，改工程提示需要大模型？**  
A：`config.json` 未配置 `api_key`。复制 `config.example.json` 为 `config.json` 并填入 Key，或在 Studio「API」中配置；保存后刷新页面。

**Q2：构建失败，提示缺少工具链？**  
A：安装 Arm GNU Toolchain 与 STM32CubeF1；或设置 `MINIBUDDY_ARM_TOOLCHAIN` 指向工具链 `bin` 目录。打开「构建验证 → 构建环境」可看到探测结果。

**Q3：端口 8080 被占用？**  
A：修改 `config.json` 的 `port`，重启服务；`start.bat` 会自动读取新端口。

**Q4：导入工程失败？**  
A：确认路径存在；ZIP 不能包含 `../`、绝对路径；文件数 ≤3000、大小 ≤100MB；工程需包含 `.c/.h` 源码。

**Q5：任务一直“执行中”？**  
A：大模型网络慢或工具链首次调用；可点「取消」，或查看底部「事件」定位当前步骤。无 Key 时生成任务会走规则引擎，通常更快。

**Q6：编译错误能自动修吗？**  
A：会。构建引擎把错误定位到文件/行，调用大模型生成补丁后重编译，最多 2 轮；仍失败会如实返回错误与诊断。

**Q7：能烧录到板子吗？**  
A：不能。工具只产出 ELF/HEX/BIN/MAP，报告中明确标注“未烧录/未真机验证”。请用 ST-Link Utility、STM32CubeProgrammer 等自行烧录。

**Q8：修改后的工程在哪里？**  
A：`output/<task_id>/work/`（工作副本）、`project.zip`（打包）、`MODIFY_REPORT.md`（报告）。也可在「成品」直接下载。

**Q9：如何回到修改前？**  
A：「成品」→「撤销修改」，或 `POST /api/task/<id>/revert`。工作副本会恢复为导入快照。

**Q10：支持 Keil 工程吗？**  
A：可以导入并分析文件结构（`.uvprojx` 识别），但构建统一使用受控 arm-direct 流程；若工程依赖 Keil 专有配置，编译可能失败并给出原因。

**Q11：能不能在线编辑代码后编译？**  
A：编辑器用于查看/审核，不提供绕过验证的裸编辑保存；修改请通过「改工程」流程（AI 计划 → Diff → 确认 → 编译），以保证可编译与可回滚。

**Q12：测试脚本会不会修改我的工程？**  
A：测试导入的是副本（`data/sample_project`），不会修改源目录；所有产物在 `output/`。

**Q13：双击 `frontend/index.html`，页面样式全无、按钮都没反应？**  
A：Studio 必须由服务托管，不能以 `file://` 直接打开（浏览器会拦截 `/api` 与 `/static`）。请双击 `start.bat` 或运行 `minibuddy.exe`，访问 `http://localhost:8080`。直接双击 HTML 时页面也会显示同样的提示。

**Q14：`bash build.sh` 报 `Permission denied` / `cannot open output file minibuddy.exe`？**  
A：服务正在运行，exe 被占用。关闭服务窗口，或执行 `taskkill /IM minibuddy.exe /F`，再重新编译；`build.sh` 已内置检测并提示。

**Q15：启动后立刻退出，或提示 `already running` / `Port is already in use`？**  
A：该端口已有实例（或其它程序）在监听。`start.bat` 检测到已运行时会直接打开浏览器；如果是别的程序占用，请关闭它或修改 `config.json` 的 `port`。

**Q16：把 `minibuddy.exe` 单独复制到别的电脑/目录，页面 404 或提示找不到 `frontend/index.html`？**  
A：不能只复制 exe。请复制完整项目目录（至少包含 `frontend/`、`config.example.json`、`data/`），或在目标机重新 `git clone` + `bash build.sh`。

**Q17：测试脚本报 `Connection refused` / `HTTP 404`？**  
A：Python 验收测试需要先启动服务（8080）；`final_integration.py` 还需要 API Key 与 STM32 工具链；`studio_e2e.mjs` 还需要 Edge。先运行 `python check_env.py` 看缺什么，再按提示补齐。

**Q18：`tests/test_build.exe --llm` 或 `project_acceptance.py` 部分失败？**  
A：这些测试会真实调用大模型与工具链，属于“依赖不满足就失败”的测试，不是功能坏了。确认 `config.json` 的 Key 有效、`/api/toolchain` 显示工具链/固件包均可用。

**Q19：导入 ZIP 时报“包含不安全路径：stm32_hal_ch1116/”？**  
A：这是旧版本把**目录条目**误判为路径穿越，已修复。现在支持 `stm32_xxx/` 目录条目，并会自动把单层顶层目录当作工程根；请更新到最新代码并重启服务。

**Q20：PDF 解析提示“请安装 pypdf”？**  
A：新版已支持自动安装：上传后若缺少组件，会显示「授权自动安装 pypdf」按钮，点击后后端执行 `python -m pip install --user pypdf`，安装完成自动重新解析。也可以在左下「环境依赖」中提前安装/检测。

**Q21：Arm 工具链 / STM32CubeF1 能自动安装吗？**  
A：这两项体积大、需要 ST 账号或管理员权限，不做静默安装。左下「环境依赖」会检测并给出官方下载入口；安装后点「重新检测」即可，无需重启（下一次构建自动使用）。

---

## 12. 已知限制

| 限制 | 说明 |
|------|------|
| 仅 Windows | 依赖 WinHTTP 与 CreateProcessW |
| 编译需停服务 | Windows 不允许覆盖运行中的 exe；`build.sh` 会提示 |
| 不烧录 | 无 ST-Link/OpenOCD 集成，硬件验证需自行完成 |
| 平台范围 | STM32F1 完整；ESP32/NXP/TI 未实现 |
| Keil/IAR | 仅文件分析，不按原构建系统编译 |
| 单用户 | 本地单实例，无登录/多租户 |
| 修改不叠加 | 新任务基于导入快照，不自动叠加之前修改 |
| 编辑器只读 | 改动走 AI 补丁 + 编译验证 |
| 超大工程 | >3000 文件或 >100MB 拒绝导入 |
| LLM 依赖 | 改工程/修复/讲解需要 Key；无 Key 时仅生成任务可用 |
| PDF 解析 | 需要可选 `pypdf`，缺失时明确报错 |

---

## 13. 版本与提交记录

| 提交 | 内容 |
|------|------|
| `dcd8d5e` | 自主工程 Agent（规划/反馈/重试/取消） |
| `8ecd10e` | 真实编译与 AI 修复闭环 |
| `18e8b0f` | 外设组件组合引擎 |
| `b4a8096` | 现有工程导入、理解、跨文件修改与回滚 |
| `8f496ad` | MiniEmbedBuddy Studio IDE 前端 |
| `aebc8b4` | 最终集成：保留能力、LLM 降级、异常验收 |
| `0f7f487` | 最终验收报告与答辩材料 |
| `0296aa9` | 报告版本更新 |

查看历史：

```bash
git log --oneline
```

回滚到任一阶段：

```bash
git checkout <commit>
```

---

## 14. 5 分钟演示路线

| 时间 | 操作 | 说明 |
|------|------|------|
| 0:00 | 双击 `start.bat` | 自动启动并打开 Studio |
| 0:20 | 导入 `data/sample_project` | 展示真实代码理解与文件树 |
| 0:50 | 输入“增加按键控制 LED + 串口输出” | 展示 Agent 规划与 DAG |
| 1:30 | 审核 Diff | 逐行对比，确认前工程不变 |
| 2:00 | 确认应用并编译 | 真实 arm-none-eabi 编译 |
| 2:40 | 构建验证 | 阶梯、Flash/RAM、产物、诊断跳转 |
| 3:10 | 成品 → 下载 ZIP / 报告 | 交付物展示 |
| 3:30 | 撤销修改（可选） | 证明可回滚 |
| 3:50 | 切「生成」模式，输入 DHT11 需求 | 展示生成链路 |
| 4:30 | 记忆 / 工具清单 / 学习库 / AI 讲解 | 辅助能力 |
| 4:50 | `python tests/final_integration.py` | 90 项异常/闭环验收 |

---

**祝使用顺利。**  
如果这是课程作业，建议先按第 4 节跑通一次，再按第 6 节完成“导入 → 修改 → 编译 → 下载”闭环，最后用第 14 节路线演示。
