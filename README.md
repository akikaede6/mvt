# MVT（多维表格）私有化部署 Demo

目录结构：

- 后端（C++ / SQLite）：`mvt/server/`
- 前端（静态网页 + Nginx）：`mvt/web/`
- 一键部署（Docker Compose）：`mvt/docker-compose.yml`

## 本地运行（不使用 Docker）

后端：

```bash
cd mvt/server
cmake -S . -B build
cmake --build build -j
./build/mvt_server --bind 127.0.0.1 --port 8080 --db data/mvt.db --data-dir data
```

前端：

- 直接用任意静态服务器打开 `mvt/web/index.html` 也可以（需要后端允许 CORS，本项目默认开启）。
- 推荐用 Docker Compose 方式（自动反向代理 `/api`，同源访问，无需 CORS）。

## Docker 部署（推荐）

在 `mvt/` 目录下：

```bash
docker compose up --build
```

如果出现 `permission denied while trying to connect to the docker API`：

- 临时方案：在命令前加 `sudo`
- 长期方案：把当前用户加入 `docker` 组后重新登录

然后用浏览器打开：

- `http://127.0.0.1:18080/`
- 首次启动若提示未初始化，请先打开：
  - `http://127.0.0.1:18080/admin.html` 初始化第一个管理员账号
  - 然后回到首页登录后使用
  - 注意：系统**没有默认管理员密码**；忘记密码可用一次性命令重置（见下方）

导出：

- 登录并选择某个表后，点击顶部「导出」可下载 zip（`table.csv`/`table.xls` + `images/`）。

导入：

- 登录并选择某个表后，点击顶部「导入」上传以下格式即可创建记录：
  - `csv`
  - `xls`（HTML table 形式）
  - `xlsx`（支持 sharedStrings / inlineStr / 数字的基础解析）
  - `zip`（推荐：可同时导入图片）
- `zip` 导入约定：
  - zip 内包含 `table.csv` / `table.xls` / `table.xlsx` 其一
  - 以及可选的 `images/` 目录（图片文件会写入数据目录并入库）

数据持久化：

- 数据库与图片会保存在 `mvt/data/`（Compose volume 映射）。

上传大小限制：

- Nginx：`client_max_body_size 200m`（见 `mvt/web/nginx.conf`）
- 后端：默认 `--max-upload-mb 200`（可通过启动参数调整）

## 忘记管理员密码怎么办？

如果已经初始化过用户但忘记了密码，可以在 `mvt/` 目录下执行（会直接修改 SQLite 并清理会话）：

```bash
sudo docker compose run --rm server --db /data/mvt.db --data-dir /data --reset-password admin NewPassword123
```

如需查看现有用户名：

```bash
sudo docker compose run --rm server --db /data/mvt.db --data-dir /data --list-users
```
