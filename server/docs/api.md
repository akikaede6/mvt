# 接口文档：多维表格服务端（REST / JSON）

Base URL：`/api/v1`

通用：

- `Content-Type: application/json`
- 成功返回 `2xx` + JSON
- 失败返回 `4xx/5xx` + JSON 错误体：

```json
{
  "error": {
    "code": "bad_request",
    "message": "..."
  }
}
```

## 1. 健康检查

### GET `/health`

Response:

```json
{ "status": "ok" }
```

## 2. Auth（登录 / 会话）

本版本启用登录鉴权 + 数据归属（多租户隔离）：

- 除了 `/health`、`/auth/*` 以外，**所有接口都需要**：
  - Header：`Authorization: Bearer <token>`
- `token` 由 `/auth/login` 或 `/auth/bootstrap` 返回（服务端存储会话，默认约 7 天过期）。
- **所有用户（包括管理员）默认只能访问自己名下的 Document/Image**（`owner_user_id = 当前用户 id`）。
- 管理员的特权主要用于调用 `/admin/*` 用户管理接口；不会自动获得其它用户的数据访问权限。
- 为兼容升级/清理场景：管理员仍可访问 `owner_user_id` 为空（NULL/空字符串）的历史/孤儿文档与图片。

### GET `/auth/bootstrap_needed`

用于判断是否需要初始化第一个管理员用户。

Response:

```json
{ "needed": true }
```

### POST `/auth/bootstrap`

仅当 `bootstrap_needed.needed == true` 时可调用；创建第一个管理员并返回登录 token。

Body:

```json
{ "username": "admin", "password": "admin123", "display_name": "Admin" }
```

Response:

```json
{
  "token": "session_token",
  "user": { "id": "uuid", "username": "admin", "display_name": "Admin", "is_admin": true }
}
```

### POST `/auth/login`

Body:

```json
{ "username": "alice", "password": "alice_pw" }
```

Response:

```json
{
  "token": "session_token",
  "user": { "id": "uuid", "username": "alice", "display_name": "Alice", "is_admin": false }
}
```

### POST `/auth/logout`

Header:

`Authorization: Bearer <token>`

Response: `204 No Content`

### GET `/me`

Header:

`Authorization: Bearer <token>`

Response:

```json
{ "id": "uuid", "username": "alice", "display_name": "Alice", "is_admin": false }
```

## 3. Admin：用户管理

仅管理员可调用。

### GET `/admin/users`

Header:

`Authorization: Bearer <token>`

Response:

```json
{
  "items": [
    { "id": "uuid", "username": "alice", "display_name": "Alice", "is_admin": false }
  ]
}
```

### POST `/admin/users`

Body:

```json
{ "username": "alice", "password": "alice_pw", "display_name": "Alice", "is_admin": false }
```

### PATCH `/admin/users/{userId}`

Body（任选其一或多个）：

```json
{ "display_name": "New Name", "password": "new_pw", "is_admin": true }
```

### DELETE `/admin/users/{userId}`

## 4. Documents

### POST `/documents`

Body:

```json
{ "name": "My Doc" }
```

### GET `/documents`

### GET `/documents/{documentId}`

### PATCH `/documents/{documentId}`

Body:

```json
{ "name": "New Name" }
```

### DELETE `/documents/{documentId}`

## 5. Tables

### POST `/documents/{documentId}/tables`

Body:

```json
{ "name": "Table A" }
```

### GET `/documents/{documentId}/tables`

### GET `/tables/{tableId}`

### PATCH `/tables/{tableId}`

Body:

```json
{ "name": "New Name" }
```

### DELETE `/tables/{tableId}`

### GET `/tables/{tableId}/export?format=csv|excel`

导出当前表数据为 zip 包，包含：

- `table.csv`（`format=csv`）或 `table.xls`（`format=excel`）
- `images/<image_id>.<ext>`：被该表记录引用到的图片二进制文件

说明：

- 图片字段在导出的表格单元格中使用**相对路径**（例如：`images/xxxx.png`），对应的文件会被打包到 zip 中。
- 多值字段（`enum_multi` / `link(multi)` / `image(多图)`）在导出单元格中用 `;` 分隔。
- 返回 `application/zip`，并带 `Content-Disposition: attachment; filename="..."`。

### POST `/tables/{tableId}/import?format=csv|excel`

从 CSV / Excel（`.xls`，HTML table 形式）导入数据并创建记录。

- 请求：`multipart/form-data`
  - 字段名：`file`
- `format` 可选（不传则按文件名后缀自动识别）：
  - `csv`：逗号分隔，支持双引号转义与 UTF-8 BOM
  - `excel`：解析 `.xls`（HTML table）

导入规则：

- 第一行作为表头（列名），会按 **字段名（Field.name）** 精确匹配到表字段
- 未匹配的列会被忽略
- `int/float/enum/link/image` 会按字段类型做校验；必填字段缺失会返回 `400`
- `image` 字段支持两种值：
  - `image_id`（UUID）
  - 或导出 CSV/Excel 中的相对路径（例如：`images/xxxx.png`），会尝试在数据库中按 `storage_path` 反查对应图片 id
- 多值字段（`enum_multi` / `link(multi)` / `image(多图)`）可用 `;`（优先）或 `,` 分隔

Response:

```json
{ "imported": 12 }
```

## 6. Fields

### POST `/tables/{tableId}/fields`

Body 示例（字符串）：

```json
{
  "name": "Title",
  "type": "string",
  "is_required": true
}
```

Body 示例（枚举多选）：

```json
{
  "name": "Tags",
  "type": "enum_multi",
  "options": { "choices": ["a", "b", "c"] }
}
```

Body 示例（关联）：

```json
{
  "name": "Related",
  "type": "link",
  "options": { "target_table_id": "xxxx-uuid", "multi": true }
}
```

### GET `/tables/{tableId}/fields`

### GET `/fields/{fieldId}`

### PATCH `/fields/{fieldId}`

支持更新 `name`、`is_required`、`options`（`type` 不建议在 MVP 中修改）。

### DELETE `/fields/{fieldId}`

## 7. Records

### POST `/tables/{tableId}/records`

Body:

```json
{
  "values": {
    "field_uuid_1": "hello",
    "field_uuid_2": 123,
    "field_uuid_3": ["a", "b"]
  }
}
```

说明：

- `image` 字段值可为 `string`（单张 image_id）或 `array[string]`（多张 image_id）。前端预览默认使用第一张。

### GET `/tables/{tableId}/records?limit=50&offset=0`

### GET `/records/{recordId}`

### PATCH `/records/{recordId}`

Body（局部更新）：

```json
{
  "values": {
    "field_uuid_1": "new",
    "field_uuid_2": null
  }
}
```

说明：

- `null` 表示清空该字段值（删除对应 `record_values`）

### DELETE `/records/{recordId}`

## 8. Images

### POST `/images`

`multipart/form-data`，字段名：`file`

Response:

```json
{
  "id": "image_uuid",
  "mime": "image/png",
  "size_bytes": 12345,
  "url": "/api/v1/images/image_uuid"
}
```

### GET `/images/{imageId}`

返回图片二进制内容。

### GET `/images/{imageId}/meta`

返回图片元数据 JSON。
