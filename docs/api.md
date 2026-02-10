# MVT（多维表格）接口文档（REST API）

Base URL（Docker Compose 默认）：

- `http://127.0.0.1:18080`

所有 JSON 接口均使用 `application/json; charset=utf-8`。

## 1. 鉴权

推荐：

- Header：`Authorization: Bearer <token>`

图片读取（`<img>`）兜底：

- Cookie：`mvt_token=<token>`（前端登录后会自动写入）

错误响应统一格式：

```json
{
  "error": { "code": "bad_request", "message": "..." }
}
```

## 2. 健康检查

### GET `/api/v1/health`

无需鉴权。

响应：

```json
{ "status": "ok" }
```

## 3. 认证与会话

### GET `/api/v1/auth/bootstrap_needed`

无需鉴权。用于判断是否需要初始化第一个管理员。

响应：

```json
{ "needed": true }
```

### POST `/api/v1/auth/bootstrap`

无需鉴权。仅在系统未初始化时可调用，用于创建第一个管理员。

请求：

```json
{ "username": "admin", "password": "admin123", "display_name": "Admin" }
```

响应：

```json
{ "token": "....", "user": { "id": "...", "username": "admin", "display_name": "Admin", "is_admin": true } }
```

### POST `/api/v1/auth/login`

请求：

```json
{ "username": "admin", "password": "admin123" }
```

响应：

```json
{ "token": "....", "user": { "id": "...", "username": "admin", "display_name": "Admin", "is_admin": true } }
```

### POST `/api/v1/auth/logout`

需要鉴权。注销当前会话。

请求：`{}`

响应：`{ "ok": true }`（实现可能返回空 JSON）

### GET `/api/v1/me`

需要鉴权。获取当前用户信息。

响应：

```json
{ "id": "...", "username": "...", "display_name": "...", "is_admin": false }
```

## 4. 用户管理（管理员）

以下接口需要管理员权限。

### GET `/api/v1/admin/users`

响应：

```json
{ "items": [ { "id": "...", "username": "...", "display_name": "...", "is_admin": false } ] }
```

### POST `/api/v1/admin/users`

请求：

```json
{ "username": "alice", "password": "pass123", "display_name": "Alice", "is_admin": false }
```

响应：创建后的用户对象。

### PATCH `/api/v1/admin/users/{userId}`

请求（按需提供）：

```json
{ "display_name": "New Name", "password": "NewPassword123", "is_admin": true }
```

响应：更新后的用户对象。

### DELETE `/api/v1/admin/users/{userId}`

响应：`204 No Content`

## 5. 文档（Documents）

### GET `/api/v1/documents`

响应：

```json
{ "items": [ { "id": "...", "name": "...", "created_at": 0, "updated_at": 0 } ] }
```

### POST `/api/v1/documents`

请求：

```json
{ "name": "My Doc" }
```

响应：创建后的 document。

### GET `/api/v1/documents/{documentId}`

响应：document 对象。

### PATCH `/api/v1/documents/{documentId}`

请求：

```json
{ "name": "New Name" }
```

### DELETE `/api/v1/documents/{documentId}`

响应：`204 No Content`

## 6. 表（Tables）

### GET `/api/v1/documents/{documentId}/tables`

响应：

```json
{ "items": [ { "id": "...", "document_id": "...", "name": "...", "created_at": 0, "updated_at": 0 } ] }
```

### POST `/api/v1/documents/{documentId}/tables`

请求：

```json
{ "name": "Table A" }
```

### GET `/api/v1/tables/{tableId}`

响应：table 对象。

### PATCH `/api/v1/tables/{tableId}`

请求：

```json
{ "name": "New Name" }
```

### DELETE `/api/v1/tables/{tableId}`

响应：`204 No Content`

### POST `/api/v1/tables/{tableId}/truncate`

清空表内所有记录（会级联删除 `record_values`）。

响应：

```json
{ "deleted": 123 }
```

## 7. 字段（Fields）

字段类型：

- `string` / `int` / `float` / `date` / `enum_single` / `enum_multi` / `image` / `link`

### POST `/api/v1/tables/{tableId}/fields`

请求：

```json
{
  "name": "类型",
  "type": "enum_single",
  "is_required": false,
  "options": { "choices": ["A", "B"] }
}
```

Link 字段 options 示例：

```json
{ "target_table_id": "....", "multi": true }
```

响应：

```json
{ "id": "...", "table_id": "...", "name": "...", "type": "...", "is_required": false, "options": { } }
```

### GET `/api/v1/tables/{tableId}/fields`

响应：

```json
{ "items": [ { "id": "...", "name": "...", "type": "...", "is_required": false, "options": {} } ] }
```

### GET `/api/v1/fields/{fieldId}`

响应：field 对象。

### PATCH `/api/v1/fields/{fieldId}`

可更新 `name` / `is_required` / `options`。

### DELETE `/api/v1/fields/{fieldId}`

响应：`204 No Content`

## 8. 记录（Records）

记录值在请求/响应中以：

```json
{ "values": { "<field_id>": <json_value> } }
```

其中：

- `date` 统一为 `yyyy-mm-dd` 字符串
- `enum_multi` 为 `array[string]`
- `image` 为 `string` 或 `array[string]`（多张）
- `link` 为 `string` 或 `array[string]`（多选）
- 传 `null` 表示清空该字段

### POST `/api/v1/tables/{tableId}/records`

请求示例：

```json
{
  "values": {
    "field_id_1": "hello",
    "field_id_2": 123,
    "field_id_3": "2026-02-09"
  }
}
```

响应：record 对象（含 `id/created_at/updated_at/values`）。

### GET `/api/v1/tables/{tableId}/records?limit=50&offset=0`

响应：

```json
{
  "items": [ { "id": "...", "created_at": 0, "updated_at": 0, "values": { } } ],
  "limit": 50,
  "offset": 0,
  "total": 420
}
```

排序：按 `created_at DESC` 返回（最新记录在前）。

### GET `/api/v1/records/{recordId}`

响应：单条 record。

### PATCH `/api/v1/records/{recordId}`

请求：

```json
{ "values": { "<field_id>": "new value", "<field_id_2>": null } }
```

### DELETE `/api/v1/records/{recordId}`

响应：`204 No Content`

## 9. 图片（Images）

### POST `/api/v1/images`

multipart/form-data：

- `file=@path/to/a.png`

响应：

```json
{ "id": "...", "mime": "image/png", "size_bytes": 1234, "url": "/api/v1/images/<id>" }
```

### GET `/api/v1/images/{imageId}/meta`

响应：

```json
{ "id": "...", "mime": "image/png", "size_bytes": 1234, "url": "/api/v1/images/<id>" }
```

### GET `/api/v1/images/{imageId}`

返回二进制图片内容。

鉴权：建议 Bearer；浏览器 `<img>` 场景可使用 `mvt_token` Cookie。

## 10. 导入（Import）

### POST `/api/v1/tables/{tableId}/import`

multipart/form-data：

- `file`: `.csv/.xls/.xlsx/.zip`

可选 query 参数：

- `format=csv|excel|xlsx|zip`（不传则根据文件名/Content-Type 推断）
- `enum_mode=extend|strict`（默认 `extend`：导入遇到新枚举值会自动追加到 choices）

可选 Header：

- `X-MVT-Import-Token: <uuid>`（用于取消导入）

响应：

```json
{ "imported": 420 }
```

### POST `/api/v1/imports/cancel`

请求：

```json
{ "token": "<same-as-X-MVT-Import-Token>" }
```

响应：

```json
{ "ok": true }
```

## 11. 导出（Export）

### GET `/api/v1/tables/{tableId}/export?format=csv|excel`

返回 zip 文件：

- `table.csv` 或 `table.xls`
- `images/` 目录（包含被引用图片）

Header：

- `Content-Disposition: attachment; filename=...`

## 12. 上传大小限制

- Nginx：`client_max_body_size`（默认 200MB）
- 后端：`--max-upload-mb`（默认 200）

