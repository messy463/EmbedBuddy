# MiniEmbedBuddy API 对接文档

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

**GET** `/api/memory`

返回历史任务摘要（最近 10 条），供多轮上下文展示。

```json
[
  { "input": "使用 STM32F103C8T6…", "platform": "stm32", "mcu": "STM32F103C8T6", "features": ["dht11", "buzzer"] }
]
```

---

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

**DELETE** `/api/library/:id` → `{ok: bool}`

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
