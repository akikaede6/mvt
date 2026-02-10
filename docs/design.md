# MVT（多维表格）设计文档

本文档描述 MVT 的后端数据模型、权限模型、导入导出与部署方式，便于私有化部署与二次开发。

## 1. 目标与范围

目标（MVP）：

- 私有化部署：单机即可运行（Docker / 裸机均可）。
- 多维表格核心能力：
  - 文档（Document）包含多个表（Table）
  - 表（Table）可自定义字段（Field）
  - 记录（Record）按字段动态存储值（JSON）
- 支持字段类型：
  - `string`：字符串
  - `int`：整数
  - `float`：浮点数
  - `date`：日期（`yyyy-mm-dd`）
  - `enum_single`：枚举单选
  - `enum_multi`：枚举多选
  - `image`：图片（支持多张）
  - `link`：关联（同一文档内表间关联，支持单选/多选）
- Web 前端：左侧表列表，右侧表格/画册视图；支持新建字段/记录、编辑、导入、导出。
- 用户隔离：登录后仅能看到自己名下文档/表内容；管理员可管理用户。

非目标（当前版本不做）：

- 多人实时协作、冲突合并
- 行级/列级细粒度权限
- 搜索/过滤/排序器（前端可扩展）
- 大规模分布式部署（当前为单机 SQLite）

## 2. 数据库选型：SQLite

选择 SQLite 的原因：

- 私有化部署友好：单文件数据库，零依赖，备份/迁移简单。
- 动态字段模型适配：记录值以 `record_values.value_json` 存储 JSON 文本，灵活支持多类型字段。
- 读写性能足够：MVP 场景下可满足中小规模数据量与并发。
- 运维成本低：无需单独部署数据库服务。

已知限制：

- SQLite 更适合单机、低到中并发场景；高并发写入需要队列/分片/换库（如 Postgres）。

## 3. 系统架构

### 3.1 部署拓扑

- `mvt-web`：Nginx
  - 提供静态前端页面（`index.html` / `admin.html`）
  - 反向代理 `/api/*` 到 C++ 后端
  - 设置上传大小限制（`client_max_body_size`）与超时
- `mvt-server`：C++20 服务端
  - HTTP：`cpp-httplib`
  - JSON：`nlohmann/json`
  - DB：SQLite（单文件）
  - 图片：本地磁盘存储（`/data/images`），元数据入库

浏览器访问：`http://127.0.0.1:18080/`

### 3.2 数据落盘

- 数据库：`data/mvt.db`（Compose 里映射到容器 `/data/mvt.db`）
- 图片目录：`data/images/`（Compose 里映射到容器 `/data/images/`）

## 4. 数据模型（ER 概览）

核心实体：

- `users`：用户（含管理员标记、密码哈希）
- `sessions`：会话（token，用于 Bearer 鉴权）
- `documents`：文档（归属到 owner_user_id）
- `tables`：表（归属到某个 document）
- `fields`：字段（归属到某个 table，含 type/options）
- `records`：记录（归属到某个 table）
- `record_values`：记录的字段值（record_id + field_id -> JSON 文本）
- `images`：图片元数据（归属到 owner_user_id，磁盘路径）

设计要点：

- `fields` 的 `created_at` 决定字段顺序（前端按创建顺序渲染与新建记录表单顺序一致）。
- `record_values.value_json` 存储 JSON（可为 string/number/array 等），以支持动态字段类型与多值字段（如多选、图片多张、link 多选）。

## 5. 权限与用户隔离

### 5.1 鉴权

- API 使用 `Authorization: Bearer <token>`。
- 同时设置 `mvt_token` Cookie 作为兜底（用于 `<img src="/api/v1/images/...">` 场景无法自定义 Header）。

### 5.2 资源归属

- Document 归属：`documents.owner_user_id = 当前用户 id`
- Table/Field/Record 通过外键最终归属到某个 Document
- Image 归属：`images.owner_user_id`

访问规则（简化）：

- 普通用户：仅能访问自己名下资源。
- 管理员：可进行用户管理；并可访问部分无 owner 的系统资源（兼容早期数据）。

## 6. 字段类型与值编码

字段定义：`fields.type` + `fields.options_json`

- `string`
  - 值：JSON string
- `int`
  - 值：JSON number（整数）
- `float`
  - 值：JSON number
- `date`
  - 值：JSON string（`yyyy-mm-dd`）
- `enum_single`
  - options：`{ "choices": ["A","B",...] }`
  - 值：JSON string（必须在 choices 中）
- `enum_multi`
  - options：`{ "choices": ["A","B",...] }`
  - 值：JSON array[string]
- `image`
  - 值：JSON string（单张）或 JSON array[string]（多张）
  - 字符串为 image_id
- `link`
  - options：`{ "target_table_id": "...", "multi": true|false }`
  - 值：JSON string（单选，目标 record_id）或 JSON array[string]（多选）

## 7. 记录分页（关键实现点）

记录列表接口返回：

- `items`：当前页记录数组
- `limit` / `offset`：分页参数
- `total`：总记录数

后端分页实现注意事项：

- 必须让 `LIMIT/OFFSET` 作用在 `records` 表（记录维度），而不是对 `LEFT JOIN record_values` 产生的行做分页，否则每条记录多字段会导致“只看到个位数记录”的现象。
- 当前实现采用子查询/CTE：先选出分页后的 record_id 集合，再 join 取对应的 `record_values`。

## 8. 导入/导出设计

### 8.1 导入（Import）

支持格式：

- `csv`
- `xls`（HTML table）
- `xlsx`（OOXML：支持 sharedStrings/inlineStr/数字的基础解析）
- `zip`（推荐：可打包表文件 + `images/` 目录）

规则：

- 第一行作为 header，按字段名匹配列；未匹配列忽略。
- 必填字段如果 header 缺失，会直接报错。
- `enum` 导入默认会自动扩展 `choices`（遇到新值会追加到 choices），可通过 `enum_mode=strict` 关闭。
- `date` 导入会做归一化：
  - `yyyy-mm-dd` / `yyyy/mm/dd` / `yyyy.mm.dd` / `yyyyMMdd`
  - Excel serial date（数字）也会转换为日期字符串

进度与取消：

- 前端采用 XHR 上传，提供上传进度。
- 可选地携带 `X-MVT-Import-Token`，并调用 `/api/v1/imports/cancel` 做 best-effort 取消。

### 8.2 导出（Export）

导出为 zip 包，内容：

- `table.csv` 或 `table.xls`（HTML table 形式的 Excel）
- `images/`：将当前表中引用到的图片文件复制进 zip

图片字段导出策略：

- 单元格写入相对路径（`images/<file>` 或存储路径），避免二进制直接嵌入表格。

## 9. 清空表（Truncate）

提供“清空当前表”能力：

- 后端：`POST /api/v1/tables/{tableId}/truncate` 删除该表的所有 records（外键级联删除 `record_values`）。
- 前端：按钮点击确认后调用接口并刷新第一页。

## 10. Docker 部署

使用 `docker compose up --build -d` 启动：

- 对外端口：`18080`
- Nginx 静态资源 + 反代 `/api/*`
- 数据持久化：`mvt/data/` 映射到容器 `/data`

## 11. 未来演进建议

- 换库：PostgreSQL（更高并发写入、复杂查询、权限与审计）
- 记录查询能力：过滤/排序/全文搜索
- Link 字段的可视化增强：跨表反向引用、显示更多字段
- 导入导出增强：严格类型映射、字段名映射、冲突策略（覆盖/追加/更新）

