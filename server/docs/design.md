# 设计文档：多维表格服务端（C++ / SQLite）

## 1. 目标与范围（MVP）

目标：提供一个可私有化部署的多维表格后端，满足：

- 多文档、多表
- 表内字段可自定义：`string/int/float/enum_single/enum_multi/image/link`
- 记录值按字段存储，支持动态 schema
- 同一文档内跨表关联（Link 字段）
- 登录鉴权（会话 token）与按用户隔离的数据归属（Document/Image 归属到 owner_user_id）
  - **管理员（is_admin）仅用于用户管理**，默认不跨用户读取/修改其它用户的数据
  - 仅对历史/孤儿数据（`owner_user_id` 为空）提供管理员可见的兼容能力
- Web/客户端通过 REST API 访问

不在本次 MVP 范围内（可后续迭代）：

- 复杂权限体系（组织/共享/行级权限）
- 协作冲突解决、实时推送、离线同步
- 全文检索与复杂查询优化
- 图片缩略图、CDN、对象存储（S3/MinIO）
- 审计日志、分享链接/公开访问

## 2. 数据库选型

### 2.1 推荐：SQLite（本实现默认）

选择原因：

- **私有化部署最简单**：零外部服务依赖，打包即用（单文件数据库）
- **稳定成熟**：适合中小规模团队/单机部署
- **事务与外键**：可保证数据一致性（本项目启用 `PRAGMA foreign_keys=ON`）

适用场景：

- 单机/小规模部署
- 记录规模中等（例如百万级以内，视查询模式而定）

### 2.2 可扩展：PostgreSQL（后续可接入）

当出现以下需求可考虑切换：

- 高并发写入
- 更复杂的索引/查询
- 更强的运维能力与横向扩展

本项目的表结构使用“元数据 + 值表”的通用建模方式，迁移到 PostgreSQL 主要是驱动与 SQL 细节差异。

## 3. 核心建模

### 3.1 概念模型

- **Document**：类似“空间/文件”，包含多个 Table
- **Table**：表（类似 Airtable 的 Base 内的一张表）
- **Field**：字段（列定义），字段类型可动态配置
- **Record**：记录（行）
- **RecordValue**：某条记录在某个字段上的值（按 field_id 存储）
- **Image**：上传图片的元数据（文件落盘，元数据入库）
- **User**：登录用户（管理员/普通用户）
- **Session**：登录会话（`Authorization: Bearer <token>`）

### 3.2 物理表结构（SQLite）

- `documents(id, owner_user_id, name, created_at, updated_at)`
- `tables(id, document_id, name, created_at, updated_at)`
- `fields(id, table_id, name, type, is_required, options_json, created_at, updated_at)`
- `records(id, table_id, created_at, updated_at)`
- `record_values(record_id, field_id, value_json, updated_at)`
- `images(id, owner_user_id, mime, size_bytes, storage_path, created_at)`
- `users(id, username, display_name, password_hash, is_admin, api_token, created_at, updated_at)`
- `sessions(id, user_id, token, created_at, expires_at)`

说明：

- `id` 使用 UUID v4 字符串
- `options_json` 用于存储枚举选项、link 目标表、是否 multi 等扩展配置
- `value_json` 存储为 JSON 字符串，避免频繁改表结构（动态 schema）
- `owner_user_id` 为 NULL 的旧数据仅管理员可见（升级兼容）

## 4. 字段类型与存储约定

字段类型枚举：

- `string`：JSON string
- `int`：JSON integer
- `float`：JSON number（允许整数或浮点）
- `enum_single`：JSON string（存 choice id/label）
- `enum_multi`：JSON array[string]
- `image`：JSON string 或 JSON array[string]（image_id，多图）
- `link`：JSON string 或 JSON array[string]（由 `options_json.multi` 控制）

枚举字段 `options_json`：

```json
{
  "choices": ["todo", "doing", "done"]
}
```

关联字段 `options_json`：

```json
{
  "target_table_id": "uuid",
  "multi": true
}
```

## 5. 接口风格与错误返回

- API 前缀：`/api/v1`
- 请求/响应：JSON（图片下载为二进制）
- 错误格式：

```json
{
  "error": {
    "code": "bad_request",
    "message": "..."
  }
}
```

## 6. 事务与一致性

- 写操作使用 SQLite 事务（`BEGIN IMMEDIATE`）
- 删除 `document/table/field/record` 使用外键 `ON DELETE CASCADE` 级联清理
- `link` 字段校验：要求 target table 与当前 table 属于 **同一 document**

## 7. 部署与目录

- `--db`：SQLite 文件路径
- `--data-dir`：数据目录（图片落盘到 `data-dir/images/`）
- 私有化部署建议：
  - 备份：定期备份 `mwt.db` + `images/`
  - 只读副本：可通过文件系统快照/rsync 等实现
