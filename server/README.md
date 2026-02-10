# 多维表格（MVT）服务端（C++ / SQLite）

这是一个可私有化部署的“多维表格”服务端 MVP，实现：

- 文档（Document）包含多个表（Table）
- 表可自定义字段（Field）：字符串、整数、浮点数、枚举单选/多选、图片、关联（Link）
- 记录（Record）按字段存储动态值（JSON）
- 同一文档内不同表之间可通过 Link 字段关联
- 图片上传与读取（本地磁盘存储，元数据入库）
- REST API（给网页/客户端使用）

## 依赖

- GCC / g++（已在环境中提供）
- `sqlite3`（运行时与开发头文件通常一并安装）
- OpenSSL（用于安全随机数与 PBKDF2 密码哈希，CMake 依赖 `OpenSSL::Crypto`）
- CMake（建议 3.20+）

## 构建与运行

在 `mvt/server/` 下执行：

```bash
cmake -S . -B build
cmake --build build -j
./build/mvt_server --db data/mvt.db --data-dir data --port 8080
```

默认启动：

- 监听端口：`8080`
- SQLite 数据库：`data/mwt.db`
- 图片/数据目录：`data/`

也可以自定义：

建议开发时使用 `build/` 作为构建目录，避免污染源码树。

## 单元测试（GoogleTest）

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

## 运维/找回（Operator Tools）

当你忘记管理员密码、或需要离线调整用户权限时，可以直接对 SQLite 数据库执行一次性命令（执行后立即退出，不启动 HTTP 服务）。

列出用户：

```bash
./build/mvt_server --db data/mvt.db --data-dir data --list-users
```

重置密码（会清理该用户的所有会话，强制重新登录）：

```bash
./build/mvt_server --db data/mvt.db --data-dir data --reset-password admin NewPassword123
```

设置/取消管理员：

```bash
./build/mvt_server --db data/mvt.db --data-dir data --set-admin alice 1
./build/mvt_server --db data/mvt.db --data-dir data --set-admin alice 0
```

## 文档

- 设计文档：`../docs/design.md`
- 接口文档：`../docs/api.md`

## 快速体验（curl）

说明：

- 如果你用 Docker Compose 部署（推荐），默认对外端口是 `18080`（通过 Nginx 反代到后端）。
- 如果你直接运行 `mvt_server`，默认端口是你启动参数传入的 `--port`（示例里是 `8080`）。

健康检查：

```bash
curl -sS http://127.0.0.1:18080/api/v1/health
```

初始化第一个管理员（仅首次部署需要）：

```bash
curl -sS http://127.0.0.1:18080/api/v1/auth/bootstrap_needed

curl -sS -X POST http://127.0.0.1:18080/api/v1/auth/bootstrap \
  -H 'Content-Type: application/json' \
  -d '{"username":"admin","password":"admin123","display_name":"Admin"}'
```

登录并得到 token：

```bash
curl -sS -X POST http://127.0.0.1:18080/api/v1/auth/login \
  -H 'Content-Type: application/json' \
  -d '{"username":"admin","password":"admin123"}'
```

创建一个文档（除 `/health`、`/auth/*` 外，其它接口都需要 `Authorization: Bearer <token>`）：

```bash
curl -sS -X POST http://127.0.0.1:18080/api/v1/documents \
  -H 'Content-Type: application/json' \
  -H 'Authorization: Bearer <token>' \
  -d '{"name":"My Doc"}'
```

上传图片：

```bash
curl -sS -X POST http://127.0.0.1:18080/api/v1/images \
  -H 'Authorization: Bearer <token>' \
  -F "file=@/path/to/a.png;type=image/png"
```
