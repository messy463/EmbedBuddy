# 嵌入式单片机工程辅助Agent API 对接文档

> 协议 HTTP/1.1 · 数据格式 JSON（UTF-8）· 基础地址 `http://localhost:8080`（端口可用环境变量 `PORT` 覆盖）

## 接口总览

| 方法 | 路径 | 说明 |
|------|------|------|
| GET | `/` | 前端页面 |
| GET | `/api/tools` | 工具插件清单 |
| GET | `/api/config` | LLM 配置状态 |
| POST | `/api/task` | 提交任务 |
| GET | `/api/task/:id` | 查询任务状态（含步骤/事件/成品） |
| POST | `/api/confirm/:id` | 危险操作二次确认 |
| POST | `/api/cancel/:id` | 取消任务（异步安全） |
| GET | `/api/memory` | 会话记忆 |
| GET | `/api/zip/:id` | 下载工程 ZIP |
| POST | `/api/datasheet` | 上传 PDF 芯片手册解析 |
| POST | `/api/debug` | 硬件故障诊断（排查步骤树） |
| POST | `/api/explain` | 代码行级讲解 |
| GET / POST | `/api/library` | 学习库列表 / 新建条目 |
| GET / DELETE | `/api/library/:id` | 查看 / 删除学习库条目 |
| POST | `/api/library/save/:id` | 将已完成任务保存到学习库 |
| GET | `/api/toolchain` | 工具链与固件包探测（构建能力） |
| GET | `/api/peripherals` | 外设组件库 + 平台能力（引脚/复用/约束） |
| GET | `/api/build/:id` | 构建实时进度 + 最终验证报告 |
| GET | `/api/build/:id/log` | 下载构建日志 |
| GET | `/api/build/:id/report` | 下载验证报告（Markdown） |
| GET | `/api/artifact/:id/:name` | 下载构建产物（elf/hex/bin/map） |
| POST | `/api/project/import` | 导入现有工程（目录路径或 ZIP） |
| GET | `/api/project/:id` | 导入工程信息（文件/符号/外设/构建体系） |
| POST | `/api/project/:id/task` | 提交对现有工程的修改需求 |
| GET | `/api/task/:id/diff` | 下载修改前后 Diff |
| GET | `/api/task/:id/changes` | 下载代码变更清单 |
| GET | `/api/task/:id/report` | 下载工程修改报告 |
| POST | `/api/task/:id/revert` | 撤销修改（恢复导入快照） |
| GET | `/api/workspace` | 工作区：任务历史 + 已导入工程（Studio 左侧栏） |
| GET | `/api/task/:id/files` | 任务工作副本文件列表（改工程任务） |
| GET | `/api/task/:id/file?path=` | 读取任务工作副本文件（编辑器） |
| GET | `/api/project/:id/files` | 导入工程文件列表（input/work） |
| GET | `/api/project/:id/file?path=&base=` | 读取导入工程文件 |
| GET | `/api/deps` | 运行环境依赖检测（Python / pypdf / 工具链 / 固件包） |
| POST | `/api/deps/install` | 授权安装轻量依赖（当前支持 pypdf） |

> 环境变量：`PORT`（端口）、`MINIBUDDY_LLM_API_KEY`（覆盖配置中的 Key）、`MINIBUDDY_NO_LLM=1`（强制关闭大模型，用于无 Key 降级验收）、`MINIBUDDY_ARM_TOOLCHAIN`（自定义工具链目录）、`MINIBUDDY_INJECT_FAULT`（测试故障注入）。
>
> 验收专用（正常使用不要设置）：`MINIBUDDY_MAX_STEPS`（限制步数，验证 skipped 不得 done）、`MINIBUDDY_NO_AI_REPAIR=1`（关闭 AI 修复）、`MINIBUDDY_FAIL_EXPORT=1`（注入导出失败）。

---

## 1. 提交任务

**POST** `/api/task`

**请求体**

| 参数 | 类型 | 必填 | 说明 | 示例值 |
|------|------|------|------|--------|
| `input` | string | 是 | 自然语言需求描述 | `使用 STM32F103C8T6，读取 DHT11 温湿度，大于 35℃ 开启蜂鸣器报警` |

```json
{ "input": "使用 STM32F103C8T6，读取 DHT11 温湿度，大于 35℃ 开启蜂鸣器报警" }
```

**响应** `200`

| 参数 | 类型 | 说明 |
|------|------|------|
| `task_id` | string | 任务 ID，用于后续轮询 |

```json
{ "task_id": "task_3" }
```

---

## 2. 查询任务状态（核心，轮询用）

**GET** `/api/task/:id`

前端以 400ms 间隔轮询此接口，实时获取步骤进度、事件流与成品。

**响应** `200`

| 字段 | 类型 | 说明 |
|------|------|------|
| `id` | string | 任务 ID |
| `input` | string | 原始输入 |
| `platform` | string | 平台（`stm32`/`arduino`/`esp32`） |
| `mcu` | string | 具体型号 |
| `spec` | object | 需求解析结果（features/assigns/params/planner） |
| `spec.mode` | string | `component`（外设组件组合）或空（原有模板） |
| `spec.logic` | string | 组合逻辑：`blink` / `timer_blink` / `exti_toggle` / `exti_toggle_report` / `poll_toggle` / `pwm_sweep` / `usart_only` |
| `spec.components` | array | 组件实例 `[{id,name,role,params,pins,resources}]` |
| `spec.component_issues` | array | 组件校验结果（`{severity,code,message,suggestion}`） |
| `project_mode` | boolean | 是否为「修改现有工程」任务 |
| `project_id` | string | 导入工程 ID |
| `spec.edit_plan` | object | 修改计划（生成后、确认前）：`{supported,analysis,risk,files,patches,new_files,patch_count,new_file_count,diff}` |
| `spec.apply_result` | object | 应用结果：`{changed_files,patch_count,new_file_count}` |
| `spec.export` | object | 交付物路径：`{zip_path,report_path,diff_path,changes_path}` |
| `reverted` | boolean | 是否已撤销修改 |
| `status` | string | `running` / `waiting_confirm` / `done` |
| `need_confirm` | boolean | 是否需要危险操作二次确认 |
| `confirmed` | boolean | 是否已确认 |
| `summary` | string | 结果摘要 |
| `steps` | array | DAG 步骤（见下） |
| `events` | array | 事件流 |
| `llm` | object | LLM 配置状态 |

`steps[]` 元素结构：

| 字段 | 类型 | 说明 |
|------|------|------|
| `id` | int | 步骤 ID |
| `title` | string | 步骤标题 |
| `tool` | string | 工具名 |
| `status` | string | `pending`/`running`/`done`/`failed` |
| `layer` | int | DAG 拓扑层 |
| `deps` | int[] | 依赖的步骤 ID |
| `output` | string | 文本输出 |
| `files` | array | 生成文件 `[{name, content}]` |
| `data` | object | 工具结构化结果（`compile_invoker` 见「构建验证」章节） |

```json
{
  "status": "done",
  "platform": "stm32",
  "mcu": "STM32F103C8T6",
  "steps": [
    { "id": 0, "title": "需求解析", "tool": "require_parse", "status": "done", "layer": 0, "deps": [] },
    { "id": 1, "title": "生成固件代码", "tool": "firmware_codegen", "status": "done", "layer": 1, "deps": [0] }
  ]
}
```

---

## 3. 危险操作二次确认

**POST** `/api/confirm/:id`

当任务 `status == "waiting_confirm"` 时调用，确认后继续执行。

**请求体**：无

**响应** `200`

| 参数 | 类型 | 说明 |
|------|------|------|
| `ok` | boolean | 是否成功触发继续执行 |

```json
{ "ok": true }
```

---

## 4. 取消任务

**POST** `/api/cancel/:id`

异步安全地取消任务：设置跨线程取消标志，执行器循环在下一轮轮询时停止，任务状态置为 `cancelled`。仅对 `pending` / `running` / `waiting_confirm` 状态生效，已完成/失败的任务返回 `ok: false`。

**响应** `200`

```json
{ "ok": true }
```

---

## 5. 会话记忆

完整消息历史使用独立的版本化接口。

| 接口 | 行为 |
| --- | --- |
| GET /api/sessions | 会话列表 |
| POST /api/sessions | 创建会话，可传 title |
| GET /api/sessions/session_ID | 当前完整会话，包括 messages、summary、revision |
| GET /api/sessions/session_ID?revision=N | 指定历史版本 |
| PUT /api/sessions/session_ID | 提交当前 revision，以及 title、messages、summary 中的待修改字段。过期版本返回409，每次保存创建新版本 |
| POST /api/studio/summary | 提交 content，返回 Markdown summary。未配置模型返回503，模型调用失败返回502 |

会话修改请求最大8MB，总结输入最大120000字节。长期记忆保存时增加 history 历史快照，并支持 summary 字段。学习库更新支持 summary 和 files，附件可携带 encoding=base64。

**GET** `/api/memory`

返回可查看的记忆列表，保留旧版数组响应。每项增加任务 `id`、`revision`、`enabled`、创建与修改时间。后续任务参考最近十条已启用记忆。

```json
[
  { "id": "task_12", "input": "使用 STM32F103C8T6…", "platform": "stm32", "mcu": "STM32F103C8T6", "features": ["dht11", "buzzer"], "revision": 1, "enabled": true }
]
```

---

**GET** `/api/memory/task_N` 返回详情，`source` 包含原始任务需求、板型、外设与交付摘要。

**POST** `/api/memory/task_N` 保存可编辑记忆，需提交完整编辑字段。

```json
{ "revision": 1, "input": "下次仍用此接线方式", "mcu": "STM32F103C8T6", "features": ["led"], "enabled": true }
```

成功返回完整记忆和递增版本。过期版本返回 409，字段错误返回 400，记录不存在返回 404。原始任务保存在 `source`，编辑内容用于后续上下文。每条记忆保存在 `output/task_N/memory.json`。可从旧导出日志恢复的记录显示为历史导出，首次恢复默认暂停，可编辑后启用。

## 5. 下载工程 ZIP

**GET** `/api/zip/:id`

返回 `application/zip` 二进制流，`Content-Disposition: attachment; filename=project.zip`。

---

## 6. 其他只读接口

**GET** `/api/tools` → 工具清单 `[{name, description}]`

**GET** `/api/config` → `{enabled, model, has_key}`

---

## 典型对接流程

```
1. POST /api/task        → 拿 task_id
2. 循环 GET /api/task/:id → 渲染 steps/events
   ├─ status == waiting_confirm → 弹窗 → POST /api/confirm/:id → 回到 2
   └─ status == done           → 结束，展示成品
3. GET /api/zip/:id       → 下载工程包
```

---

## 原理图助手（PDF 芯片手册）

**POST** `/api/datasheet`

multipart/form-data 上传，字段 `file`（PDF 文件）。

**响应** `200`

| 字段 | 类型 | 说明 |
|------|------|------|
| `filename` | string | 文件名 |
| `text_chars` | int | 提取文本字符数 |
| `parsed_by_llm` | boolean | 是否由 LLM 成功解析 |
| `summary` | object | `{summary, electrical[], app_circuits[], key_points[]}` |

---

## 个人项目学习库

**GET** `/api/library` → 条目摘要数组 `[{id, title, created_at, platform, mcu, features}]`

**POST** `/api/library` → 新建，请求体需含 `title`（必填），返回完整条目

**GET** `/api/library/:id` → 完整条目（含 pin_config、wiring、files、code_explanation）

**GET** `/api/library?q=关键词` 搜索标题、笔记、接线、源码等文本字段。

**PUT** `/api/library/:id` 更新资料，提交当前 `revision` 和待更新字段。可编辑 `title`、`notes`、`collection`、`tags`、`favorite`、`platform`、`mcu`。返回新版本，过期版本返回 409。工程源码和原始讲解继续保存在条目中。

新建资料也支持上述字段。旧条目兼容缺少分类、笔记、标签和版本的情况。前端按资料夹、标签、收藏组合筛选，支持 Markdown 导出、源码复制和需求草稿复用。

**DELETE** `/api/library/:id?revision=N` → `{ok: bool}`，可带版本防止删除其他窗口已更新的内容。

**POST** `/api/library/save/:task_id` → 将已完成任务保存为学习库条目，返回完整条目

---

## 硬件故障诊断

**POST** `/api/debug`，请求体 `{ "symptom": "串口输出乱码" }`

响应：
```json
{
  "ok": true,
  "output": "文本版排查步骤树",
  "data": {
    "matched_fault": "串口乱码/无输出",
    "likely_causes": [{"reason": "波特率不匹配", "explanation": "..."}],
    "steps": [{"step": "核对波特率", "method": "..."}],
    "suggestions": ["..."]
  }
}
```

`data.likely_causes/steps/suggestions` 优先来自大模型推理，未配置大模型时由内置故障知识库兜底。

---

## 代码行级讲解

**POST** `/api/explain`，请求体 `{ "code": "源代码全文", "line": 12 }`

响应：
```json
{ "line": 12, "code": "int main(void) {", "explanation": "讲解…", "why": "为什么需要…" }
```

未配置大模型时返回 `422 {"error": "讲解失败：请先配置并启用大模型"}`。

---

## 现有工程导入与修改

### 1. 导入 `POST /api/project/import`

两种方式：

```json
{ "path": "data/sample_project" }
```

或 `multipart/form-data` 上传 `file`（.zip）。

响应：

```json
{
  "ok": true,
  "project_id": "proj_1",
  "info": {
    "name": "sample_project", "mcu": "STM32F103C8T6", "platform": "stm32",
    "build_system": "cmake",
    "files": [ { "path": "Core/Src/main.c", "kind": "source", "lines": 47 } ],
    "symbols": [ { "name": "LED_Toggle", "kind": "function",
                   "file": "Core/Src/led.c", "line": 39 } ],
    "headers": { "Core/Src/main.c": ["Core/Inc/main.h", "Core/Inc/led.h"] },
    "peripheral_usage": { "GPIOC": ["Core/Inc/led.h"] }
  }
}
```

ZIP 会先校验条目名（拒绝绝对路径/盘符/`..`），支持 `stm32_xxx/` 这类目录条目，并自动把单层顶层目录当作工程根；解压后再校验落盘路径，非法压缩包返回 `422`。

### 2. 提交修改需求 `POST /api/project/:id/task`

```json
{ "instruction": "在我现有 STM32F103 工程中增加按键控制 LED 的功能，每次按下改变 LED 状态，同时通过串口输出状态。" }
```

响应 `{ "ok": true, "task_id": "task_97" }`。

任务流程：`扫描 → 生成计划 →（等待确认）→ 应用 → 编译 → 导出`。

- 计划生成后任务状态为 `waiting_confirm`，`spec.edit_plan` 含分析、涉及文件与 Diff
- 确认：`POST /api/confirm/:id`；取消：`POST /api/cancel/:id`（工程不会被修改）
- 推荐先 `GET /api/task/:id/diff` 展示 Diff 再确认

### 3. 交付物

| 接口 | 内容 |
|------|------|
| `GET /api/zip/:id` | 修改后工程 ZIP |
| `GET /api/task/:id/diff` | `diff.patch`（统一 diff） |
| `GET /api/task/:id/changes` | `CHANGES.md`（变更清单） |
| `GET /api/task/:id/report` | `MODIFY_REPORT.md`（含编译结论、Flash/RAM、未烧录声明） |

### 4. 撤销修改 `POST /api/task/:id/revert`

把工作副本恢复为导入时的快照，并删除修改版 ZIP 与报告，响应 `{ "ok": true }`。

> 不合理需求（更换芯片/平台、删除工程、烧录、描述过短）会在计划阶段被确定性拒绝：任务 `failed`，`summary` 说明限制，工程目录零改动。

**GET** `/api/peripherals?mcu=STM32F103C8T6`

返回组件库、平台适配能力（真实芯片引脚/复用表，不虚构）：

```json
{
  "matched_platform": "stm32f1",
  "platforms": [
    { "id": "stm32f1", "name": "STM32F1 系列（HAL）", "implemented": true },
    { "id": "esp32", "name": "ESP32（预留）", "implemented": false },
    { "id": "nxp", "name": "NXP（预留）", "implemented": false },
    { "id": "ti", "name": "TI（预留）", "implemented": false }
  ],
  "components": [
    { "id": "gpio_out", "name": "GPIO 输出", "category": "gpio",
      "description": "推挽输出，用于 LED、继电器等开关量控制",
      "requires": [], "defaults": { "active_low": false, "initial": 0 },
      "resources": ["1 个 GPIO 引脚", "GPIOx 时钟"] },
    { "id": "exti", "name": "外部中断 EXTI", "category": "interrupt",
      "requires": ["gpio_in"], "defaults": { "trigger": "rising", "debounce_ms": 20 },
      "resources": ["EXTI 线（与引脚号相同）", "NVIC 中断通道"] }
  ],
  "capabilities": {
    "platform": "stm32f1", "mcu": "STM32F103C8T6", "core": "Cortex-M3",
    "flash_kb": 64, "ram_kb": 20, "system_clock_hz": 72000000, "timer_clock_hz": 72000000,
    "pins": ["PA0", "PA1", "..."],
    "usart": [ { "instance": "USART1", "tx": "PA9", "rx": "PA10" } ],
    "pwm": [ { "instance": "TIM2", "channel": 1, "pin": "PA0" } ],
    "timer_instances": ["TIM2", "TIM3", "TIM4"],
    "constraints": ["PA13/PA14 为 SWD 调试口，不分配为普通 GPIO", "..."]
  }
}
```

> 组件组合由内核在需求解析阶段完成：`spec.mode="component"`、`spec.components`、`spec.logic`、`spec.assigns` 会随任务状态一并返回。

---

## Studio 工作台与文件接口

前端为原生模块化 Studio（`frontend/index.html` + `styles.css` + `js/*.js`），静态资源由 C++ 服务托管在 `/static`（`svr.set_mount_point("/static","frontend")`）。

### 工作区 `GET /api/workspace`

```json
{
  "tasks": [
    { "id": "task_121", "input": "…", "status": "done", "project_mode": true,
      "project_id": "proj_9", "summary": "…", "has_zip": true, "has_build": true }
  ],
  "projects": [
    { "project_id": "proj_9", "name": "sample_project", "mcu": "STM32F103C8T6",
      "build_system": "cmake", "files": 7, "input_dir": "output/proj_9/input" }
  ]
}
```

- 服务重启后仍会扫描 `output/task_*` 与 `output/proj_*/index.json` 恢复历史（`status="archived"`）
- 前端左侧栏、任务历史、工程选择均来自该接口

### 任务文件 `GET /api/task/:id/files` / `GET /api/task/:id/file?path=`

读取任务的 **work 工作副本**（`output/<task>/work`），前端编辑器与文件树使用；路径经过安全校验，拒绝 `..`、绝对路径与超大文件。

### 工程文件 `GET /api/project/:id/files` / `GET /api/project/:id/file?path=&base=`

读取导入工程（`work` 存在时优先，否则 `input`），用于导入后浏览原始工程。`base=input` 可强制读取导入快照。

### 深链接

- `#task=task_121`：打开任务并恢复代码/构建/成品/Diff 视图
- `#project=proj_9`：打开导入工程
- `#task=task_121&tab=dag`：直接定位到某个工作区标签（`code/dag/diff/build/result`）

---

## 运行环境依赖（检测 / 授权安装）

**GET** `/api/deps`

```json
{
  "python":    { "ok": true,  "path": "C:/Python/python.exe", "version": "Python 3.14.0", "error": "" },
  "pypdf":     { "ok": false, "version": "", "error": "未安装" },
  "toolchain": { "ok": true,  "detail": "arm-none-eabi-gcc 13.3.1 ..." },
  "firmware":  { "ok": true,  "detail": "C:/Users/.../STM32Cube_FW_F1_V1.8.7/..." },
  "install_supported": ["pypdf"]
}
```

**POST** `/api/deps/install`

```json
{ "name": "pypdf" }
```

后端执行 `python -m pip install --user --disable-pip-version-check pypdf`（失败时自动尝试 `ensurepip` / 非 `--user`），返回：

```json
{ "ok": true, "installed": true, "version": "7.0.1", "output": "Successfully installed pypdf-7.0.1", "error": "" }
```

仅支持白名单 `pypdf`；工具链/固件包体积大且需 ST 账号，不静默安装，前端「环境依赖」提供官方下载入口。

---

## 外设组件库与平台能力

**GET** `/api/peripherals?mcu=STM32F103C8T6`

返回组件库、平台适配能力（真实芯片引脚/复用表，不虚构）：

```json
{
  "matched_platform": "stm32f1",
  "platforms": [
    { "id": "stm32f1", "name": "STM32F1 系列（HAL）", "implemented": true },
    { "id": "esp32", "name": "ESP32（预留）", "implemented": false },
    { "id": "nxp", "name": "NXP（预留）", "implemented": false },
    { "id": "ti", "name": "TI（预留）", "implemented": false }
  ],
  "components": [
    { "id": "gpio_out", "name": "GPIO 输出", "category": "gpio",
      "description": "推挽输出，用于 LED、继电器等开关量控制",
      "requires": [], "defaults": { "active_low": false, "initial": 0 },
      "resources": ["1 个 GPIO 引脚", "GPIOx 时钟"] },
    { "id": "exti", "name": "外部中断 EXTI", "category": "interrupt",
      "requires": ["gpio_in"], "defaults": { "trigger": "rising", "debounce_ms": 20 },
      "resources": ["EXTI 线（与引脚号相同）", "NVIC 中断通道"] }
  ],
  "capabilities": {
    "platform": "stm32f1", "mcu": "STM32F103C8T6", "core": "Cortex-M3",
    "flash_kb": 64, "ram_kb": 20, "system_clock_hz": 72000000, "timer_clock_hz": 72000000,
    "pins": ["PA0", "PA1", "..."],
    "usart": [ { "instance": "USART1", "tx": "PA9", "rx": "PA10" } ],
    "pwm": [ { "instance": "TIM2", "channel": 1, "pin": "PA0" } ],
    "timer_instances": ["TIM2", "TIM3", "TIM4"],
    "constraints": ["PA13/PA14 为 SWD 调试口，不分配为普通 GPIO", "..."]
  }
}
```

> 组件组合由内核在需求解析阶段完成：`spec.mode="component"`、`spec.components`、`spec.logic`、`spec.assigns` 会随任务状态一并返回。

---

## 构建验证（真实编译）

### 1. 工具链探测 `GET /api/toolchain`

```json
{
  "arm_available": true,
  "arm_gcc": "C:/ST/STM32CubeCLT_1.18.0/GNU-tools-for-STM32/bin/arm-none-eabi-gcc.exe",
  "arm_version": "arm-none-eabi-gcc.exe (GNU Tools for STM32 13.3.rel1...) 13.3.1 ...",
  "host_cc": ".../g++.exe", "cmake": ".../cmake.exe", "make": ".../mingw32-make.exe",
  "firmware": { "root": ".../STM32Cube_FW_F1_V1.8.7", "valid": true, "missing": [],
                "startup": ".../startup_stm32f103xb.s", "linker": ".../STM32F103XB_FLASH.ld" }
}
```

### 2. 构建进度与报告 `GET /api/build/:id`

```json
{
  "task_id": "task_16",
  "progress": { "status": "running|done|failed", "phase": "编译|链接|AI 修复|完成",
                "attempt": 1, "fix_round": 0, "errors": 0, "warnings": 0,
                "message": "...", "strategy": "arm-direct", "updated_ms": 1730000000000 },
  "report": {
    "success": true, "real_build": true, "degraded": false,
    "level": "artifacts", "level_label": "真实构建 + 链接 + 产物生成",
    "strategy": "arm-direct", "compiler": "arm-none-eabi-gcc 13.3.1",
    "target": "STM32F103C8T6 / Cortex-M3",
    "attempts": 1, "fix_rounds": 0, "errors": 0, "warnings": 0,
    "verification": { "level": "artifacts",
      "ladder": [ { "key": "syntax", "label": "语法检查", "done": true, "note": "" },
                  { "key": "compile", "label": "目标平台编译", "done": true, "note": "" },
                  { "key": "link", "label": "链接", "done": true, "note": "" },
                  { "key": "artifacts", "label": "产物生成（ELF/HEX/BIN/MAP）", "done": true, "note": "" },
                  { "key": "flash", "label": "烧录到芯片", "done": false, "note": "本工具不执行烧录" },
                  { "key": "hardware", "label": "真机运行验证", "done": false, "note": "需要在真实硬件上验证" } ] },
    "artifacts": [ { "name": "fw.elf", "desc": "ELF 可执行", "size": 775564 } ],
    "flash": { "used": 2748, "limit": 65536, "pct": 4.19 },
    "ram":   { "used": 1584, "limit": 20480, "pct": 7.73 },
    "diagnostics": [ { "file": "src/main.c", "line": 22, "severity": "error",
                       "message": "...", "context": "> 22 | ..." } ],
    "attempt_log": [ { "index": 1, "action": "build", "ok": false, "errors": 2,
                       "note": "补丁：src/main.c" } ],
    "rolled_back": false, "missing": [], "log_path": "output/task_16/build/build_log.txt"
  },
  "has_log": true, "has_report": true
}
```

**源码交付与固件验证分别判定**：新建任务 `spec.delivery="source_export"` 表示交付独立源码、README 和 ZIP。编译检查已经执行但缺少 SDK 或检查失败时，`compile_invoker` 步骤仍可结束，`data.success=false`、`data.source_export=true` 和 `data.error` 会原样保留，后续继续导出文件；此时 `done` 仅表示源码交付完成。既有任务及导入工程仍使用严格编译成功条件，不将失败构建冒充成功固件。

新建 STM32 使用 `spec.code_framework="spl"`；构建策略 `keil-spl` 仅在发现真实 SPL 和 Arm GCC 时进行语法检查，不使用 HAL 桩头文件，不声称已链接或生成 HEX。Keil `.uvprojx` 和使用说明随 ZIP 交付。

### 3. 日志与报告下载

- `GET /api/build/:id/log` → `text/plain`（完整命令行与编译器输出）
- `GET /api/build/:id/report` → `text/markdown`（含验证清单、产物、资源占用、修复过程、诊断、日志尾部）

### 4. 产物下载 `GET /api/artifact/:id/:name`

`name` 仅允许 `fw.elf` / `fw.hex` / `fw.bin` / `fw.map`（其它返回 404），响应 `application/octet-stream`。

### 5. 证据诊断 `POST /api/debug`

兼容旧请求 `{ "symptom": "串口乱码" }`。新请求接受以下字符串字段：

```json
{
  "platform": "stm32",
  "category": "fault",
  "symptom": "进入 HardFault",
  "log": "CFSR=0x00008200 HFSR=0x40000000 BFAR=0x20000004 PC=0x08001234",
  "code": ""
}
```

`platform` 可为 `auto/stm32/arduino/esp32`，`category` 可为 `auto/build/fault/flash/uart/i2c/interrupt/gpio/sensor/general`。结果保留 `ok/data/output`，新增 `report_markdown`；`data` 包含 `evidence`、`registers`、`fault_flags`、`likely_causes`、`steps`、`missing_info`、`suggestions`。每步含 `method/expected/if_failed`。BFAR/MMFAR 仅在 VALID 位置位时作为有效故障地址解释。

输入类型、空输入或超长输入返回 HTTP 400。诊断在本地执行，不连接探针、不执行代码，不调用远端模型。

---

## 本地文件夹读写 API（Studio 真 IDE）

Studio 的代码区现在是可编辑的 Monaco 编辑器，底层通过下列接口读写**真实本地目录**。实现见 `src/fsapi.cpp`。

**安全模型**：浏览与读取只读放开；**所有写操作必须显式给出 `root`（工作区根目录）**，目标路径经 `weakly_canonical` 规范化后必须仍在 `root` 之内，`../` 穿越与符号链接逃逸一律 403。系统目录（Windows / Program Files / ProgramData / $Recycle.Bin 等）禁止写入。

| 接口 | 方法 | 说明 |
|------|------|------|
| `/api/fs/roots` | GET | 返回候选根目录（当前项目、用户目录、各盘符） |
| `/api/fs/project` | POST | 在父目录 root 下新建 name，template 可选 stm32、arduino、empty。成功 201，名称已存在 409，返回 path、入口 entry 和文件数 |
| `/api/fs/list?path=` | GET | 列目录；`path` 为空时列盘符。返回 `entries[]`（name/path/dir/size/mtime）与 `parent` |
| `/api/fs/read?path=` | GET | 读文件（≤4MB），返回 content、mtime、revision、binary、truncated。非 UTF-8 文本返回 encoding_error |
| `/api/fs/write` | POST | 原子写文件，带 revision 防止覆盖外部修改，create_only:true 防止覆盖已有同名文件。仍支持旧 mtime 参数 |
| `/api/fs/mkdir` | POST | 新建目录（含中间层） |
| `/api/fs/rename` | POST | 重命名 / 移动，目标存在返回 409 |
| `/api/fs/delete` | POST | 删除，移入 `<root>/.mwb-trash/` 可找回；非空目录需 `recursive:true` |

写入示例：

```json
POST /api/fs/write
{ "root": "D:/work/proj", "path": "D:/work/proj/src/main.c", "content": "...", "revision": "从读取响应取得的版本" }
```

| 状态码 | 含义 |
|--------|------|
| 200 | 成功，返回 `mtime`（下次保存带上它做冲突检测）与 `created` |
| 400 | 参数缺失 / JSON 非法 / `root` 不是目录 |
| 403 | 路径越界（不在 `root` 内）或命中系统目录 |
| 409 | `mtime` 与磁盘不一致（文件被外部修改），需前端确认后重写 |
| 413 | 内容超过 8MB |

路径全程按 UTF-8 处理（`fs::u8path`），中文目录可用。删除默认进回收目录，不会立即丢数据。

API 接受本端口的 localhost、127.0.0.1 主机名。浏览器请求需与工作台同源，本机脚本可按原接口调用。

### 定制工程生成进度

定制任务的 GET /api/task/:id 响应附带 generation_progress：stage 为 planning、generating、validating 或 failed，
file 为当前相对路径，completed/total 为已完成文件数及总数，error 为脱敏后的错误类别和消息。
模型 HTTP 错误提供 http_status，文件阶段错误提供 file；鉴权错误不自动重试。
已生成中间文件保存在 output/<task>/generation，完整交付仍从 project 或 ZIP 获取。
需求 spec 包含原始 original_request、required_devices 以及模型提取的 requirements 条目。
