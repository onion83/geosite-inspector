# GeoSite Inspector Web

Rust HTTP 服务，通过运行时 FFI 调用同项目的 `libgeosite`。页面参考 GeoSite Viewer 的双栏结构：左侧查询域名归属/规则内容，右侧筛选分组并查看规则。HTML、CSS、JavaScript 均由 `include_str!` 编译进可执行文件，不需要 Node、前端构建或独立静态文件服务。

## 构建和启动

先安装 C 库所需的 PCRE2 开发包，以及当前稳定版 Rust。项目根目录执行：

```sh
make web
./build/geosite-web --file /path/to/geosite.dat
# 或构建并启动
make web-run WEB_ARGS='--file /path/to/geosite.dat --listen 127.0.0.1:9526'
```

打开 `http://127.0.0.1:9526`。`make web` 会先构建 `libgeosite.so`（macOS 为 `.dylib`），再构建 Rust release 服务并复制为 `build/geosite-web`。Make 参数 `CARGO`、`WEB_TARGET_DIR` 可覆盖工具路径和 Rust 构建目录。

省略 `--file` 时，加载可执行文件同目录的 `geosite.dat`。例如上述产物对应 `build/geosite.dat`，不是 shell 的工作目录。文件不存在或解析失败时启动失败，不启动空服务。`dlc.dat` 可通过 `--file` 指定。

独立构建：

```sh
cargo build --locked --release --manifest-path www/Cargo.toml
www/target/release/geosite-web --lib /absolute/path/to/libgeosite.so --file /path/to/geosite.dat
```

macOS 使用 `libgeosite.dylib`，Windows 使用 `geosite.dll`。Windows 先用项目 CMake 的 `-DBUILD_SHARED_LIBS=ON` 构建 DLL，再构建 Rust 服务；使用动态 PCRE2 的 VCPKG triplet 时，还需将 PCRE2 DLL 放在服务同目录或配置系统 DLL 搜索路径。当前实际运行验证来自 Linux，Windows/macOS 原生 Web 服务尚未验证。

## 只读本地文件模型

- 数据库**仅在服务启动时读取一次**，所有请求共享不可变 C 数据库；更新磁盘文件不会自动重新加载，需要重启服务。
- 没有文件上传、在线数据源下载、HTTP 指定服务器路径、切换数据库、重载或写配置的接口。页面无文件选择器。
- 服务只允许 GET/HEAD。POST、PUT、PATCH、DELETE 等方法被拒绝；没有请求体接收/落盘逻辑，也没有 HTTP 下载客户端依赖。
- 默认仅监听 `127.0.0.1`。这是本地查看工具，不包含账户、认证或公网管理能力。页面的数据查询只访问当前服务。
- 启动参数 `--lib` / `--file` 是可信操作者的命令行参数，不能由 HTTP 请求改变。

## FFI 加载与生命周期

使用 `libloading` 在运行时加载。指定 `--lib PATH` 时只尝试该路径；否则依次尝试 `GEOSITE_LIB`、可执行文件旁的库文件、编译时源码树的 `build/` 开发兜底路径。部署时建议将库放在服务旁，或显式指定绝对路径。

查询调用 C `gs_search`，规则浏览使用 `gs_visit_rules`，关键词/正则内容检索使用 `gs_search_rules`，与 CLI 共用 PCRE2 和相同匹配上限。Rust 不解析 dat，也不维护另一套匹配规则。

Rust `Arc` 持有数据库和动态库，查询期间的 RAII 快照保证 C 引用计数正确；返回浏览器前复制结果字符串，不把借用指针交给异步响应。FFI 回调捕获 Rust panic，避免越过 C ABI 展开。所有数据库/快照都由 C 库释放，动态库始终存活至最后一个对象释放。

C 调用在 Tokio blocking worker 执行，并发最多 4 个；被取消的 HTTP 请求不会提前释放仍在执行的 C 调用。结果默认 100 条，最大每页 500 条；规则检索额外读取一条来确定 `has_more`，有更多结果时 `total` 为 null，不伪造完整命中数。

## 只读 API

| 请求 | 行为 |
|---|---|
| GET /api/status | 当前数据库统计、文件名、只读状态 |
| GET /api/groups?filter=google&limit=100&offset=0 | 分组及规则计数、属性 |
| GET /api/search?query=google.com&mode=all&tag=gfw | 域名归属查询 |
| GET /api/search?query=google&mode=keyword&tag=gfw | 跨全部规则类型的内容检索 |
| GET /api/search?query=%5Egoogle&mode=regexp | 规则文本正则检索 |
| GET /api/rules?tag=steam%40cn&rule_type=domain | 分组浏览和存储类型筛选 |

`mode` 支持 all/domain/full/keyword/regexp，语义与 CLI 一致。规则浏览的 `rule_type` 是对存储类型的额外筛选，与 keyword/regexp 内容搜索模式不同。查询错误返回非 2xx 和 JSON `error`；无匹配正常返回空结果。

不启用跨站 CORS，并拒绝跨站浏览器 API 请求；静态资源设置 CSP，所有数据库文本由 DOM textContent 显示。

## 验证

```sh
make web-test
```

包括真实 FFI 查询、分页、属性筛选、无效正则、并发请求、禁止的写入/上传接口、原 DAT 不被修改、启动后不自动重读、缺失/损坏文件启动失败。测试不下载数据库。

可选浏览器测试需要 Playwright 与 Chromium：

```sh
python3 www/tests/browser.py --binary build/geosite-web --lib build/libgeosite.so \
  --file build/geosite.dat --chromium /usr/bin/chromium --output build/web-screenshots
```
