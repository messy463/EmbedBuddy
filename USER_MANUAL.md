# MiniEmbedBuddy Studio 使用说明书

> 面向第一次接触这个产品的使用者。  
> 目标：**拿到压缩包后，知道每一步点哪里、输入什么、结果在哪里、失败时怎么办。**
>
> 项目主页与源码：https://gitee.com/zhuyuchen922124/qianrushigongchengfuzhuagen  
> 技术说明：[README.md](README.md) · 接口：[API.md](API.md) · 验收：[ROBUSTNESS_REPORT.md](ROBUSTNESS_REPORT.md)

---

## 0. 先用 30 秒搞清它是什么

MiniEmbedBuddy 是一个**运行在你自己 Windows 电脑上的网页工具**：

1. 你双击 `start.bat`；
2. 浏览器自动打开 `http://localhost:8080`；
3. 在网页里用中文描述需求；
4. 它自己拆任务、生成/修改 STM32 工程、调用真实编译器编译；
5. 你下载工程 ZIP 或烧录文件。

它不是网站、不需要注册账号、不上传你的工程到我们的服务器（只有调用大模型时会把相关代码发给 DeepSeek/你配置的模型服务）。

![工作台主界面](docs/screenshots/studio_3_plan.png)

---

## 1. 你拿到的是哪一种？

| 你手里有 | 是否需要编译 | 怎么做 |
|---|---|---|
| **交付压缩包** `MiniEmbedBuddy-Studio-v1.0.1-win64.zip` | ❌ 不需要，已带 `minibuddy.exe` | 解压 → 双击 `start.bat` |
| **Gitee 源码仓库** | ✅ 需要 MinGW g++ | 安装 g++ → `bash build.sh` → `start.bat` |

> 如果你只是要使用/答辩，**用交付压缩包**，不要折腾源码。

---

## 2. 第一次启动（5 分钟）

### 第 1 步：解压

把 ZIP 解压到一个**普通英文路径**，例如：

```
D:\MiniEmbedBuddy
```

不推荐解压到 `C:\Program Files`（可能需要管理员权限），也不推荐路径里带特殊符号。
压缩包内应看到：

```
MiniEmbedBuddy-Studio\
├── minibuddy.exe
├── start.bat
├── check_env.py
├── frontend\
├── data\
├── config.example.json
└── 各种文档...
```

### 第 2 步：双击 `start.bat`

- 会弹出一个黑色命令行窗口（**不要关**，关了服务就停了）；
- 浏览器会自动打开 `http://localhost:8080`；
- 如果浏览器没自动打开，手动输入这个地址。

如果双击后黑窗口一闪就没了：

1. 在该目录空白处按住 Shift + 右键 →「在此处打开 PowerShell 窗口」；
2. 输入 `.\minibuddy.exe` 回车；
3. 把窗口里的报错发出来（常见是端口被占用或缺少文件）。

### 第 3 步：看右上角状态

| 显示 | 含义 | 你要做什么 |
|---|---|---|
| `deepseek-chat · 已连接` | 大模型可用 | 可以生成、改工程、AI 修复 |
| `规则引擎` | 没有配置 API Key | 生成任务仍可用；**改现有工程/AI 修复/代码讲解不可用** |
| `构建状态：就绪` | 服务正常 | — |

### 第 4 步：环境自检（推荐）

有 Python 的话，在项目目录执行：

```bash
python check_env.py
```

它会逐项告诉你：

- `minibuddy.exe` / 前端文件 / `config.json` 是否齐全
- 服务是否在运行
- 有没有 Arm 工具链、STM32CubeF1
- 有没有 API Key、Edge、pypdf
- `output/` 是否可写

看到 `[FAIL]` 就按它给的提示修；`[WARN]` 一般不影响核心使用。

### 第 5 步：先跑一个最简单的生成任务

在右侧输入框输入：

```
使用 STM32F103C8T6 实现 LED 每 500ms 闪烁
```

点击「发送」，等任务完成。完成后：

- 中间「构建验证」：看是否真实编译通过、Flash/RAM；
- 中间「成品」：下载 `project.zip`；
- 左侧「工程文件」：查看生成的 `main.c`。

如果这一步成功，说明产品已经正常跑起来了。

---

## 3. 界面怎么用

```
┌──────────── 顶部：导入工程 / 新建任务 / LLM 状态 / 构建状态 / 主题 / API ────────────┐
├────────────┬──────────────────────────────────────────────┬──────────────────────┤
│ 左侧        │ 中间工作区                                    │ 右侧 AI Agent        │
│ 资源管理器  │ 代码 │ 任务流程 │ 修改对比 │ 构建验证 │ 成品    │ 对话 / 生成 / 改工程 │
├────────────┴──────────────────────────────────────────────┴──────────────────────┤
│ 底部终端：事件 | 编译日志 | 输出                                                    │
└──────────────────────────────────────────────────────────────────────────────────┘
```

### 顶部

| 按钮 | 用途 |
|---|---|
| 导入工程 | 导入你已有的 STM32 工程（目录或 ZIP） |
| 新建任务 | 清空当前选择，回到“生成”模式 |
| LLM 状态 | 看是否连上大模型 |
| 构建状态 | 当前任务是否在编译/完成 |
| ◐ | 切换深色/浅色主题 |
| API | 配置大模型 Key、测试连接 |

### 左侧

- **工程文件**：树形目录，点文件打开；有编译错误的文件会标红。
- **已导入工程**：你导入过的工程，点一下重新载入。
- **任务历史**：已完成/失败/取消的任务，点一下回看。
- **外设模块**：当前任务用了哪些外设。
- 底部按钮：原理图助手、调试诊断、学习库、资源、会话记忆、工具清单、环境依赖。

### 中间

| 标签 | 看什么 |
|---|---|
| 代码 | 源码、行号、语法高亮；点行号可定位 |
| 任务流程 | Agent 的步骤图：绿=完成、黄=执行中、红=失败、灰=等待 |
| 修改对比 | 改工程时的逐行 Diff（绿加红删） |
| 构建验证 | 编译器、验证阶梯、Flash/RAM、ELF/HEX/BIN/MAP、诊断 |
| 成品 | 工程文件列表、接线说明、自动生成的接线图/电路图、下载 ZIP、修改报告、变更清单、撤销 |

### 右侧

- 顶部切换 **生成 / 改工程**；
- 中间是对话与任务状态；
- 修改计划生成后会出现「确认应用并编译」卡片；
- 底部输入需求，`Ctrl+Enter` 发送。

### 底部

- **事件**：Agent 每一步做什么；
- **编译日志**：真实 `arm-none-eabi-gcc` 输出；
- **输出**：Studio 自己的提示和错误。

---

## 4. 场景 A：生成一个新工程

### 适合

从零做一个 LED、按键、串口、定时器、PWM、DHT11 等 STM32 小工程。

### 步骤

1. 右侧模式选 **「生成」**；
2. 输入需求，例如：

   ```
   使用 STM32F103C8T6 实现按键控制 LED，每次按下翻转状态，并通过 USART1 输出当前状态
   ```

3. 点「发送」；
4. 看「任务流程」节点逐步变绿；
5. 等右上角任务状态变成 **已完成**；
6. 打开「构建验证」确认：
   - 验证阶梯到「产物生成」；
   - Flash/RAM 有真实数字；
   - 有 `fw.elf / fw.hex / fw.bin / fw.map` 下载；
7. 打开「成品」→查看接线说明与自动生成的接线图/电路图（由 `hardware_doc_generator` 根据已分配引脚一并产出，无需再下命令，也不走「原理图助手」），并可「下载工程 ZIP」。

![生成任务](docs/screenshots/studio_6_generate.png)

### 结果在哪里

```
output\<任务ID>\
├── project.zip          ← 完整工程，给别人/自己解压
├── build\
│   ├── fw.elf           ← 调试用
│   ├── fw.hex           ← 烧录用
│   ├── fw.bin
│   └── fw.map
└── ...
```

### 怎么烧到板子

本工具**不执行烧录**。用：

- STM32CubeProgrammer，或
- ST-Link Utility

连接 ST-Link，选择 `fw.hex`，下载到板子即可。工具里的“烧录/真机”一栏会明确显示**未执行**，不会假装验证过。

---

## 5. 场景 B：修改你已有的工程（核心功能）

### 适合

你已经有 STM32CubeIDE / CMake 结构的 STM32 工程，想加按键、串口、改周期等。

### 前提

- 需要配置 API Key（改工程必须用大模型规划）；
- 建议先用 `python check_env.py` 确认工具链可用。

### 第 1 步：导入工程

1. 顶部「导入工程」；
2. 两种方式二选一：
   - 输入本地目录，例如 `D:\work\my_stm32_project`；
   - 或选择一个 `.zip`；
3. 点「导入」。

导入成功后：

- 左侧出现文件树；
- 右侧自动切到「改工程」；
- 底部出现工程名。

> 支持的 ZIP：普通目录结构、`stm32_xxx/` 顶层目录、Windows 压缩包。  
> 不支持：路径穿越、符号链接、FIFO/设备文件、压缩炸弹、ZIP64。

### 第 2 步：描述修改

例如：

```
在我现有 STM32F103 工程中增加按键控制 LED 的功能，每次按下改变 LED 状态，同时通过串口输出状态。
```

点「发送」。

### 第 3 步：审核修改计划

任务会变成 **待确认**，中间自动切到「修改对比」：

- 绿色是新增代码；
- 红色是删除代码；
- 右侧卡片显示涉及多少文件、多少补丁。

**这一步不会修改你的原工程。** 只有你点确认才会应用到工作副本。

### 第 4 步：确认应用并编译

点「确认应用并编译」，系统会：

1. 复制一份工作副本；
2. 应用补丁；
3. 真实编译；
4. 如果编译失败，尝试 AI 修复（最多 2 轮）；
5. 导出 ZIP、Diff、变更清单、修改报告。

### 第 5 步：验收与下载

- 「构建验证」：看是否 `artifacts`、Flash/RAM；
- 「成品」：下载 ZIP / 修改报告 / 变更清单；
- 点文件树里的 `main.c`，确认原逻辑还在、新功能已加入。

![交付结果](docs/screenshots/studio_4_done.png)

### 第 6 步：不满意？撤销

「成品」→「撤销修改」：

- 工作副本恢复为导入时的快照；
- 修改版 ZIP/报告删除；
- 原工程始终没被直接改过。

---

## 6. 场景 C：只想看历史/构建结果

- 左侧「任务」→ 点任务；
- 中间「代码 / 任务流程 / 构建验证 / 成品」随任务恢复；
- 地址栏会变成 `#task=task_xxx`，可以收藏/刷新不丢。

也可以直接用深链接：

```
http://localhost:8080/#task=task_1
http://localhost:8080/#task=task_1&tab=dag
http://localhost:8080/#task=task_1&tab=build
```

把 `task_1` 换成你的任务 ID。

---

## 7. 辅助功能怎么用

| 功能 | 入口 | 怎么用 | 前提 |
|---|---|---|---|
| 原理图助手 | 左下 | 选 PDF → 解析，输出电气参数/典型电路/要点 | Python + pypdf（缺 pypdf 可一键授权安装） |
| 调试诊断 | 左下 | 输入“串口乱码/不复位”等现象 → 给排查步骤 | API Key |
| 学习库 | 左下 | 查看保存的工程；任务完成后「保存到学习库」 | — |
| 资源导航 | 左下 | 打开 Wokwi、立创、ST 等网站 | 浏览器联网 |
| 会话记忆 | 左下 | 最近需求记录 | — |
| 工具清单 | 左下 | 查看 16 个工具 | — |
| 环境依赖 | 左下 | 检测 Python/pypdf/工具链/固件，pypdf 可授权安装 | — |
| AI 代码讲解 | 编辑器上方「AI 讲解」 | 先点某一行号，再点「AI 讲解」 | API Key |

---

## 8. 配置 API Key（两种方式）

### 方式一：网页里配置（推荐）

1. 顶部「API」；
2. 填：
   - 服务地址：`https://api.deepseek.com`
   - 接口路径：`/chat/completions`
   - 模型：`deepseek-chat`
   - API Key：你的 Key；
3. 点「测试连接」；
4. 点「保存」；
5. 右上角变成 `deepseek-chat · 已连接`。

不需要重启服务。

### 方式二：改 `config.json`

1. 把 `config.example.json` 复制为 `config.json`；
2. 编辑：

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

3. 重启 `start.bat`。

> 也可以不写进文件，用环境变量：`set MINIBUDDY_LLM_API_KEY=sk-...`  
> `config.json` 已被 `.gitignore` 排除，不会被提交。

---

## 9. 安装/检查真实编译环境

没有 Arm 工具链时：**生成任务会失败在编译阶段**，这不是产品 bug。

### 需要两个东西

| 组件 | 作用 | 推荐安装 |
|---|---|---|
| Arm GNU Toolchain | `arm-none-eabi-gcc` 交叉编译器 | 安装 STM32CubeCLT（自带） |
| STM32CubeF1 | HAL 驱动、CMSIS、启动文件、链接脚本 | STM32CubeMX 里安装 F1 固件包 |

### 默认探测路径

```
C:\ST\STM32CubeCLT_*\GNU-tools-for-STM32\bin
%USERPROFILE%\STM32Cube\Repository\STM32Cube_FW_F1_*
```

### 装完怎么确认

打开 Studio →「构建验证」→「构建环境」，应显示：

- ✓ Arm GNU Toolchain
- ✓ STM32CubeF1

或者命令行：

```bash
python check_env.py
```

如果装在特殊目录，设置环境变量：

```bash
set MINIBUDDY_ARM_TOOLCHAIN=D:\toolchains\arm-gnu\bin
```

然后重启服务。

---

## 10. 目录与数据管理

| 目录/文件 | 内容 | 能不能删 |
|---|---|---|
| `output\<task_id>\project.zip` | 成品工程 | 可删（删了历史下载就没了） |
| `output\<task_id>\build\` | ELF/HEX/BIN/MAP、日志、报告 | 可删 |
| `output\<task_id>\work\` | 改工程的工作副本 | 可删，不影响原工程 |
| `output\proj_*\input\` | 导入工程的只读快照 | 可删（会失去导入工程） |
| `uploads\` | PDF 等临时上传 | 可删 |
| `config.json` | 你的 Key/端口 | **删了就回到规则引擎** |
| `library.json` | 学习库 | 删了学习库清空 |

清理建议：

1. 先关闭 `start.bat` 黑窗口；
2. 删除 `output\`、`uploads\`；
3. 重新启动。

---

## 11. 常见问题（按现象查）

### 11.1 双击 `start.bat` 没反应 / 黑窗口一闪而过

1. 右键「在终端中打开」，运行 `.\minibuddy.exe` 看报错；
2. 大概率是：
   - 端口 8080 被占用；
   - 解压不完整（缺 `frontend`）；
   - 杀毒软件拦截 exe。

### 11.2 页面提示“请通过服务启动，不要直接双击 index.html”

你打开了 `frontend\index.html`。  
正确做法：双击 `start.bat`，访问 `http://localhost:8080`。

### 11.3 提示 `MiniEmbedBuddy is already running on port 8080`

已经有一个实例在跑。  
- 直接用浏览器打开 `http://localhost:8080`；
- 或关掉旧的黑窗口再启动。

### 11.4 提示 `Failed to bind port` / 端口被占用

改 `config.json` 的 `port`（例如 8081），重启，然后访问 `http://localhost:8081`。

### 11.5 右上角一直显示“规则引擎”

没有配置 Key。生成任务仍可用；改工程/修复/讲解会失败。按第 8 节配置。

### 11.6 生成任务失败，提示缺少工具链

按第 9 节安装 Arm GNU Toolchain + STM32CubeF1；装完重启服务，再看「构建验证 → 构建环境」。

### 11.7 改工程时任务失败，提示“生成修改计划失败”

常见原因：
- 没配置 Key；
- Key 无效/欠费/网络超时；
- 需求超出范围（换芯片、删工程、烧录会被明确拒绝）。

看底部「事件」里的具体错误，或摘要里的原因。

### 11.8 导入 ZIP 失败，提示“不安全路径”

你的 ZIP 里确实包含 `../`、绝对路径、`CON` 等 Windows 保留名、符号链接或压缩炸弹。  
换一个正常压缩包；目录导入也可以。

### 11.9 PDF 解析失败，提示安装 pypdf

点页面里的「授权自动安装 pypdf」，等安装完会自动重试。  
需要：本机有 Python、能联网。也可以手动：

```bash
python -m pip install --user pypdf
```

### 11.10 编译失败，但我想看原因

- 中间「构建验证」→ 诊断表：文件:行 + 错误 + 上下文；
- 点击诊断行会跳到代码对应行；
- 底部「编译日志」有完整 gcc 输出；
- `output\<task>\build\build_log.txt` 也可直接打开。

### 11.11 任务失败后没有 ZIP

这是**故意的**：失败/超步数/导出失败不会产出“假成品”。  
先修环境或需求，再重试。

### 11.12 源码方式 `bash build.sh` 报 `Permission denied`

服务还在运行，exe 被占用。先关闭黑窗口，或：

```bat
taskkill /IM minibuddy.exe /F
```

然后再编译。

### 11.13 换了电脑，只复制了 `minibuddy.exe`

不行。必须复制整个目录（`frontend`、`data`、`config.example.json` 等）。  
最简单：复制交付 ZIP 或重新 clone。

---

## 12. 这个产品不做什么

为了避免误解，明确边界：

| 不做 | 说明 |
|---|---|
| 不烧录 | 只生成 HEX/BIN/ELF/MAP；烧录请用 ST-Link 工具 |
| 不验证真机 | 报告里“烧录/真机”固定为未执行 |
| 不执行你工程的构建脚本 | 导入工程不会被 `CMakeLists.txt`/Makefile 执行；STM32 构建走受控 arm-direct |
| 不支持所有芯片 | STM32F1 完整；ESP32/NXP/TI 未实现；Keil 仅分析 |
| 不是在线服务 | 本地 Windows 程序，不需要注册 |
| 不保证 AI 一次成功 | 失败会给出原因，可重试/换描述 |

---

## 13. 一次完整演示流程（答辩可用，约 6 分钟）

1. 双击 `start.bat`，展示 Studio 四区；
2. 顶部「导入工程」→ 输入 `data/sample_project`；
3. 输入：“增加按键控制 LED，按下翻转，并通过串口输出状态”；
4. 等「待确认」，打开「修改对比」讲 Diff；
5. 点「确认应用并编译」；
6. 打开「构建验证」讲真实工具链、Flash/RAM、四件套；
7. 打开「成品」下载 ZIP / 修改报告；
8. （可选）点「撤销修改」；
9. 切「生成」模式演示一个 DHT11 工程；
10. 展示「环境依赖」「工具清单」「学习库」等。

---

## 14. 交付前自检清单

- [ ] 解压后 `start.bat` 能启动，浏览器能打开；
- [ ] `python check_env.py` 无 `[FAIL]`；
- [ ] 无 Key 时能完成一次生成任务（规则引擎）；
- [ ] 有 Key 时能完成一次导入 → 修改 → 编译 → 下载；
- [ ] 构建验证能看到 ELF/HEX/BIN/MAP + Flash/RAM；
- [ ] 知道失败时去哪里看原因（事件/构建验证/日志）；
- [ ] 知道本工具不烧录。

---

## 15. 最短上手路径（懒人版）

```text
1. 解压 ZIP 到 D:\MiniEmbedBuddy
2. 双击 start.bat
3. 浏览器打开 http://localhost:8080
4. 右侧输入：使用 STM32F103C8T6 实现 LED 每 500ms 闪烁
5. 点发送 → 等完成 → 成品 → 下载 ZIP
```

要改现有工程时，再做两件事：

```text
6. 顶部 API → 填 DeepSeek Key → 保存
7. 顶部 导入工程 → 输入 data/sample_project → 按提示修改
```

---

## 16. 还需要帮助

- 先看：[PROJECT_GUIDE.md](PROJECT_GUIDE.md)（更完整的项目介绍）
- 看测试数据：[ROBUSTNESS_REPORT.md](ROBUSTNESS_REPORT.md)
- 看接口：[API.md](API.md)
- 看环境：[check_env.py](check_env.py) 的输出
- 提交问题：附上「事件」最后几行、`check_env.py` 输出、`output\<task>\build\build_log.txt`

**记住一句话：不要双击 `index.html`，要双击 `start.bat`；不要找安装包，解压即用。**
