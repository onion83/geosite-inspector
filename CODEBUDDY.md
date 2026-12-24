# CODEBUDDY.md

This file provides guidance to CodeBuddy Code when working with code in this repository.

## 项目概览

独立的 C11 GeoSite 数据库读取与查询项目，无捆绑数据库、无自动下载、不含 GeoIP。三个组成部分：

- `libgeosite`（`src/geosite.c` + `include/geosite.h`）：加载 V2Ray GeoSite `geosite.dat` / `dlc.dat`，提供分类查询、按需加载、线程安全快照重载。API/ABI 尚未冻结。
- `geosite-inspector`（`src/main.c`、`src/cli_path.c`）：命令行工具。
- `www/`：只读 Rust Web 查看器，运行时通过 FFI 调用同一个 `libgeosite` 共享库。

## 常用命令

### 依赖

C11 编译器、Make、pkg-config、PCRE2 8-bit 10.42+ 开发包（Unix 构建需要静态归档 `libpcre2-8.a`）、Python 3（测试）。差分测试额外需要 Go；Web 查看器额外需要稳定版 Rust（`rust-version = 1.88`）。

### Make（Linux/macOS 主入口）

```sh
make -j2                 # 构建 build/libgeosite.a、共享库和 build/geosite-inspector
make test                # 生成 fixtures + C 单元测试 + CLI 断言（tests/test_cli.py）
make sanitize            # ASan/UBSan 跑 C 测试与 CLI 测试（macOS 默认 detect_leaks=0）
make parser-smoke        # 对样本截断/变异/随机输入的 ASan/UBSan 解析器 smoke test
make clean
make install PREFIX=/usr/local   # 支持 DESTDIR
make LIBGEOSITE_LINK=dynamic    # CLI 动态链接 libgeosite.so/.dylib；默认静态链接
```

专项测试与验证：

```sh
python3 tests/fixtures.py build                       # 独立构造 protobuf 样本，无网络
./build/test build                                    # 单独运行 C 库测试
python3 tests/test_cli.py build/geosite-inspector build # 单独运行 CLI 测试
make differential DAT=/path/to/geosite.dat GO=/path/to/go  # Go 参考实现差分对比（需真实 dat）
python3 tests/selector_compare.py build/libgeosite.so build/geosite.dat  # 选择器与 gs_search(GS_ALL) 全量比对
make allocator-bench DAT=/path/to/geosite.dat         # 仅 Linux：/proc、LD_PRELOAD、pthread barriers
```

Web 查看器：

```sh
make web                 # 先构建共享库，再 cargo build --locked --release 到 build/geosite-web
make web-test            # Rust 单元测试 + www/tests/api.py 真实 FFI/HTTP 集成测试
make web-run WEB_ARGS='--file /path/to/geosite.dat'
python3 www/tests/browser.py --binary build/geosite-web --lib build/libgeosite.so \
  --file build/geosite.dat --chromium /usr/bin/chromium --output build/web-screenshots  # 可选，需 Playwright
```

`CARGO`、`WEB_TARGET_DIR` 可覆盖 Web 构建的工具路径和输出目录。

### CMake（跨平台，含 Windows）

```sh
cmake -S . -B build-ci -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON
cmake --build build-ci --config Release --parallel 2
ctest --test-dir build-ci -C Release --output-on-failure
cmake --install build-ci --config Release --prefix stage
ctest --test-dir build-ci -R library --output-on-failure   # 单个 CTest 用例：fixtures / library / cli
```

Unix 需要 PCRE2 静态归档（见 `cmake/GeositePCRE2.cmake`）；Windows 用 vcpkg 安装 `pcre2:x64-windows` 并传 toolchain，可选 `-DGEOSITE_PCRE2_STATIC=ON`。安装后消费者验证见 `tests/consumer`（`find_package(geosite CONFIG REQUIRED)`，target `geosite::geosite`）。纯库构建可设 `-DBUILD_TESTING=OFF -DGEOSITE_BUILD_CLI=OFF`。

格式与编译告警：`.clang-format` 基于 LLVM、4 空格缩进、100 列、`SortIncludes: Never`；Makefile 强制 `-std=c11 -Wall -Wextra -Wpedantic -Werror`。没有独立 lint target。

## 核心架构

### 数据加载与索引（`src/geosite.c`）

- 手写 protobuf 字节解码器，不依赖 protobuf 运行库；读取整个 DAT 到内存后逐条解析 `DomainList` 分组。严格校验长度、varint、wire type、必需字段、NUL、规则类型枚举与重复分类，跳过合法未知字段。硬上限：128 MiB 文件、200 万规则、10 万分类、8192 字节文本、128 个属性。
- `gs_snapshot` 不可变：保存排序后的 `group` 数组，以及按规则文本排序的 `rule_ref` 引用数组 `exact`（GS_FULL）、`suffix`（GS_DOMAIN）、`other`（GS_KEYWORD/GS_REGEXP）；精确/后缀查询用二分查找，后缀逐标签枚举，不复制规则字符串或正则对象。PCRE2 正则在加载时编译，匹配时分配调用私有的 match context；每次匹配限 100,000 步 / 深度 1,000 / 堆 1024 KiB，超限报错而非当作不命中，未启用 JIT。
- 规则类型沿用 protobuf 数值：`GS_KEYWORD=0, GS_REGEXP=1, GS_DOMAIN=2, GS_FULL=3, GS_ALL=4`。分类名归一化小写；`tag@attribute` 仅按键存在性筛选，不做属性值表达式或布尔否定。
- 查询域名需为 ASCII/punycode（允许 `_`），转小写并去掉末尾一个根点；拒绝 URL、端口、路径、空标签、非 ASCII IDN。

### 并发与生命周期（`src/platform.h`、`src/geosite.c`）

- `gs_db` 持有 `gs_rwlock` 保护 `current` 指针、`gs_mutex` 串行化 reload、以及共享 `generations`（`refs`/`live` 原子计数）。`gs_acquire` 在短读锁内增加快照引用，之后无锁读取不可变快照；`gs_reload` 完整加载与建索引后才在写锁内切换 `current`，失败保留旧快照。最多同时保留 4 个 generation，超限返回可重试错误。
- `src/platform.h` 封装全部平台差异：POSIX 用 pthread 读写锁 + C11 atomics，Windows 用 SRWLOCK + Interlocked，UTF-8 路径在 Windows 经 `MultiByteToWideChar` 转 `_wfopen`；公共头不暴露任何 OS 类型。
- 调用方职责：`gs_close` 前阻止同一 db 的新操作并等待在途操作完成；已持有的快照可存活到 `gs_close` 之后，但所有快照和 `gs_selector` 必须在卸载动态库前释放。错误通过每次调用的 `gs_error` 返回，无全局错误状态；回调字符串由快照持有，借用期间必须保留快照。

### API 分层（`include/geosite.h`）

- `gs_open` / `gs_open_selected` / `gs_reload` / `gs_acquire` / `gs_release` / `gs_close` / `gs_generation` / `gs_group_count` / `gs_rule_count` / `gs_group_name`。`gs_open_selected` 仅解码选定分类的规则，但仍需读完整个 DAT 以定位 protobuf 分组边界，且仍需用 `gs_selector_compile` 验证分类与属性存在。
- `gs_search(snapshot, type, domain, selector, ...)`：DNS 域名归属查询，`type` 显式指定，分类成员判断务必传 `GS_ALL`（默认 `GS_KEYWORD` 只查 keyword 规则）。
- `gs_selector_compile` / `gs_selector_match` / `gs_selector_free`：预编译 `tag` 或 `tag@attribute` 供高频分类判断；selector 持有快照引用，reload/close 后可并发查询，返回 1/0/-1。
- `gs_visit_rules`：只读规则枚举（回调视图仅回调期间有效）。
- `gs_search_rules`：对存储的规则文本做内容检索（`GS_KEYWORD` ASCII 大小写不敏感子串、`GS_REGEXP` PCRE2），QUERY 是表达式而非 DNS 名；运行时正则错误可能在部分回调之后出现。

### CLI（`src/main.c`、`src/cli_path.c`）

- `search QUERY [--file PATH] [--tag TAG[@ATTR]] [--type MODE]`；`info` / `check [--file PATH]`（`inspect` = `info`，`validate` = `check`，后两者保留位置参数 FILE 简写）。退出码 0=成功/命中，1=无匹配输出 `false`，2=用法/文件/解析/查询错误；以 `-` 开头的 QUERY 用 `--` 分隔。
- `all`/`domain`/`full` 是域名归属查询；`keyword`/`regexp` 是跨所有存储规则类型的内容检索模式，不是按存储类型过滤。
- 省略 `--file` 时默认读取可执行文件同目录的 `geosite.dat`（Linux `/proc/self/exe`、macOS `_NSGetExecutablePath`+`realpath`、Windows `GetModuleFileNameW`），**绝不退回 CWD**；显式 `--file` 的相对路径按 CWD 解析。文件缺失时打印实际查找路径和两个下载地址，不自动下载；损坏文件报解析错误。

### Rust Web 查看器（`www/`）

- `www/src/main.rs` 解析 `--listen`（默认 `127.0.0.1:9526`）、`--file`、`--lib`；启动时一次性打开数据库，磁盘变更不会自动重载，无上传/下载/重载/写接口，仅允许 GET/HEAD，静态资源 `include_str!` 内嵌（`www/static/`），不启用跨站 CORS。
- `www/src/ffi.rs` 用 `libloading` 运行时加载共享库；`--lib` 优先，否则依次尝试 `GEOSITE_LIB`、可执行文件同目录、源码树 `build/` 兜底。直接调用 C `gs_search`、`gs_visit_rules`、`gs_search_rules`，Rust 不解析 dat。`Database` 用 `Arc` 持有库和 db，`Pinned` RAII 保证快照引用计数，FFI 回调捕获 panic，返回浏览器前复制字符串。
- `www/src/server.rs` 提供 `/api/status`、`/api/groups`、`/api/search`、`/api/rules`；C 调用在 Tokio blocking worker 执行（并发上限 4），默认每页 100 条、最大 500 条；规则检索多读一条以确定 `has_more`，有更多结果时 `total` 为 null。

## 测试与文档布局

- `tests/fixtures.py` 无网络生成 `build/*.dat`（含损坏样本、属性、UTF-8 文件名）；`tests/test.c` 覆盖四种匹配、属性、异常输入、失败重载、并发查询/重载、代际上限、close 后旧快照；`tests/test_cli.py` 覆盖 CLI 行为；`tests/fuzz_smoke.c` 解析器 smoke；`tests/reference.go` + `tests/differential.py` 是独立 Go 参考差分；`tests/selector_compare.py` 全分类选择器比对；`tests/bench_allocators.c` 与 `tools/` 是 Linux 分配器实验。
- `www/tests/api.py` 跑真实 FFI HTTP 集成测试，`www/tests/browser.py` 为可选 Playwright 浏览器测试。
- 设计与验证文档在 `docs/`（`PORTABILITY.md`、`TESTING.md`、`ALLOCATOR-EXPERIMENT.md`），分配器实验说明在 `tools/README-allocators.md`；`README.md` 是 CLI/API 语义主文档。
- 跨平台实际验证状态以 `docs/PORTABILITY.md` 与 `.github/workflows/ci.yml` 为准：Linux glibc/musl 已实测，macOS/Windows 的平台层与 CI 已就绪但未原生验证；PCRE2 与 Go regexp/RE2 不承诺全语法等价。
