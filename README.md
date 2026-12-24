# geosite-inspector / libgeosite

[![CI](https://github.com/onion83/geosite-inspector/actions/workflows/ci.yml/badge.svg)](https://github.com/onion83/geosite-inspector/actions/workflows/ci.yml)

独立的 C11 GeoSite 数据库读取与查询项目。`libgeosite` 加载 V2Ray GeoSite `geosite.dat`/`dlc.dat`，提供分类查询、按需加载分类和线程安全的快照重载；`geosite-inspector` 是命令行工具。另附只读 Rust Web 查看器。项目不捆绑数据库，也不自动下载文件。当前 API/ABI 尚未冻结。

**支持的规则**：full、domain、keyword、regexp 和 `tag@attribute` 分类筛选。查询时可保留旧快照，重载成功后再切换到新快照；失败时旧快照继续可用。GeoIP 不在本项目范围内。

## 快速开始

Linux（Debian/Ubuntu）需要 C 编译器、Make、pkg-config 和 PCRE2 10.42+ 的开发包（含 `libpcre2-8.a`）；macOS 可用 Homebrew 安装 `pcre2` 与 `pkgconf`。示例：

```sh
git clone https://github.com/onion83/geosite-inspector.git
cd geosite-inspector
make -j2
make test
# 将 geosite.dat 放到 build/，或使用 --file 指定其他路径。
build/geosite-inspector search google.com --file /path/to/geosite.dat --type all
```

可从 [Loyalsoldier geosite.dat](https://github.com/Loyalsoldier/v2ray-rules-dat/releases/latest/download/geosite.dat) 或 [v2fly dlc.dat](https://github.com/v2fly/domain-list-community/releases/latest/download/dlc.dat) 获取数据库。请遵守数据源自己的许可与更新策略。

## 构建

Linux/macOS Make 入口依赖 GCC/Clang、Make、pkg-config、POSIX threads 和 PCRE2 8-bit（10.42+）开发库。无需 protobuf 运行库、C++ 或 Rust。

```sh
make -j2
make test
make sanitize
make parser-smoke
# 可选：Go 仅用于独立参考测试，运行库不依赖 Go。
make differential DAT=/path/to/geosite.dat GO=/path/to/go
make install PREFIX=/usr/local
```

Linux/macOS 支持直接 `make`；默认把 `libgeosite.a` 和静态 PCRE2 链入 CLI，`make LIBGEOSITE_LINK=dynamic` 可改为动态加载 `libgeosite.so`/`.dylib`（PCRE2 仍静态编入共享库）。CMake 默认生成静态 `libgeosite`，`-DBUILD_SHARED_LIBS=ON` 可选动态库；Unix 构建需要 PCRE2 静态归档。`make web` 会生成 Web 服务需要的共享库。Windows 使用 CMake，PCRE2 是否静态取决于所选 VCPKG triplet；各平台实际验证状态见 [PORTABILITY.md](docs/PORTABILITY.md)。

构建输出位于 `build/`。安装支持 `DESTDIR`；在 Unix 静态链接模式下，程序运行时不需要 PCRE2 共享库。

## CLI

```sh
# 查询域名归属；不传 --file 时，读取可执行文件同目录的 geosite.dat。
build/geosite-inspector search google.com --tag gfw
build/geosite-inspector search google.com --file /path/to/geosite.dat --tag gfw --type all

# 在库内所有规则类型的文本中搜索关键词或正则，输出命中的原始规则。
build/geosite-inspector search google --file /path/to/geosite.dat --tag gfw --type keyword
build/geosite-inspector search '^google[.]com$' --file /path/to/geosite.dat --tag gfw --type regexp

build/geosite-inspector check --file /path/to/geosite.dat
build/geosite-inspector info --file /path/to/dlc.dat
build/geosite-inspector --help
```

`search QUERY` 将查询放在命令后，数据库通过 `--file PATH` 指定。显式的相对文件路径相对于工作目录解析；省略 `--file` 时，使用系统提供的可执行文件路径，读取其同目录的 geosite.dat，**不会退回工作目录找文件**。因此 `./build/geosite-inspector` 的默认文件是 `build/geosite.dat`。通过 PATH 从其他目录运行也保持此规则；POSIX 符号链接按实际可执行文件目录查找。

默认文件缺失或显式文件不存在时，输出实际查找路径和以下下载地址，不自动下载：

- https://github.com/Loyalsoldier/v2ray-rules-dat/releases/latest/download/geosite.dat
- https://github.com/v2fly/domain-list-community/releases/latest/download/dlc.dat

将任一文件保存为命令目录的 geosite.dat，或通过 `--file /path/to/dlc.dat` 使用。现存但损坏的文件报告解析错误，不误报为缺失文件。GeoIP 不在此项目支持范围。

| --type | 输入和行为 |
|---|---|
| all（默认） | 实际 DNS 域名，执行数据库全部规则类型，返回命中分类 |
| domain | 实际 DNS 域名，仅执行数据库后缀规则 |
| full | 实际 DNS 域名，仅执行数据库精确规则 |
| keyword | 关键词；对所有库内规则文本做 ASCII 大小写不敏感的子串检索 |
| regexp | 正则表达式；匹配所有库内规则文本，默认区分大小写，可用 `(?i)` |

keyword/regexp 是 CLI 的**内容检索模式**，不是仅过滤 dat 中同名类型。因此没有 Keyword 类型条目的数据库也可以通过 `search google --type keyword` 找到 domain:google.com。正则作用于存储的原始规则文本，不会枚举正则规则所代表的全部可能域名；数据库分类匹配仍由 all/domain/full 完成。

域名归属输出例如 `gfw types=domain`（字段以 tab 分隔）；类型使用可读名称，一个分类可命中多个类型。内容检索输出 `分类<TAB>原始类型:规则文本<TAB>attributes=属性列表`，属性列仅在存在时输出。控制字符和非 ASCII 字节用十六进制转义显示。

`--tag` 在两种查询模式中均限定分类，支持 `steam@cn` 属性筛选；分类名大小写不敏感，属性键按原始大小写匹配。正则使用 PCRE2，沿用匹配步数/深度/内存上限；编译或执行超限返回错误，不能当作无匹配。执行错误时可能已经输出部分检索结果，退出码仍为 2。

退出码：0=有效数据库/找到匹配，1=无匹配并输出 false，2=用法、文件、解析或查询错误。未知分类或属性属于错误。`info` 显示统计和分类，`check` 完整加载校验数据库；原 `inspect`/`validate` 分别保留为兼容别名，四个命令均保留位置参数 FILE 简写；旧 `search FILE DOMAIN` 不再接受。查询以 `-` 开头时，先写完选项再使用 `-- QUERY`。

## C API

```c
#include <geosite.h>
#include <stdio.h>

static int found(const char *tag, unsigned types, void *context) {
    (void)context;
    printf("%s types=%u\n", tag, types);
    return 0; /* 非零可停止结果遍历 */
}

int main(void) {
    gs_error error;
    gs_db *db = gs_open("geosite.dat", &error);
    if (!db) { fprintf(stderr, "%s\n", error.message); return 1; }
    gs_snapshot *s = gs_acquire(db);
    int n = gs_search(s, GS_ALL, "www.google.com", "google",
                      found, NULL, &error);
    if (n < 0) fprintf(stderr, "%s\n", error.message);
    gs_release(s);
    gs_close(db);
    return n < 0;
}
```

类型枚举使用 GeoSite protobuf 数值：keyword=0、regexp=1、domain=2、full=3，另有 ALL=4。C API 显式传类型，分类成员查询应使用 GS_ALL，避免默认 keyword 漏掉其他类型。无匹配返回 0；错误返回 -1，且错误时不会调用结果回调。返回正数为已交付的分类数；回调提前停止时不代表完整命中总数。

SmartDNS 等高频分类判断可用 `gs_selector_compile(snapshot, "steam@cn", &error)` 预编译选择器，再调用 `gs_selector_match(selector, "store.steam.test", &error)`，返回 1/0/-1。选择器拥有对应快照引用，reload/close 后仍可并发查询，最后用 `gs_selector_free` 释放。分类内精确/后缀指针索引用二分查询，不复制规则字符串或正则对象；只有执行正则时分配调用私有的 PCRE2 匹配上下文。它不解析配置、不执行动作、不管理下载。

`gs_reload` 是同步调用，应放在调用方后台线程。完整加载、编译和建立索引后才发布；失败保留旧版本。查询通过短读锁安全获得快照引用，随后无锁读取不可变数据。每个快照可以被多线程读取；查询内存、错误对象和回调上下文由各调用独立管理。分类名和回调字符串由库持有，借用期间必须保留快照。快照引用可以存活到 `gs_close` 之后；close 前必须由调用方阻止同一 db 的新调用，并等待已在执行的 db 操作完成。卸载库前还必须释放全部快照。

最多同时保留 4 个 generation；到达上限时 reload 返回可重试错误，旧快照继续有效。调用方应及时 release，而不是无限保留历史快照。这个限制约束版本数，不是精确的进程内存预算。

`gs_search` 的类型参数仍表示数据库内部匹配类型，接口语义未改变；CLI 内容检索使用 `gs_search_rules`，分类浏览使用 `gs_visit_rules`。该只读枚举接口支持分类/属性筛选，回调视图仅在回调期间有效，视图内字符串/属性可以在快照持有期间借用，不得修改或释放。回调非零提前停止；返回已交付规则数，非法参数/选择器返回 -1。一次遍历固定使用调用方持有的同一快照，旧快照可继续在 reload/close 后枚举。

## 语义和数据结构

- full：精确匹配。
- domain：主域名及其子域名，必须满足标签边界。
- keyword：规范化域名中的子串。
- regexp：针对规范化域名执行预编译正则。
- `tag@cn`：只考虑该分类内带 cn 属性键的规则；当前按键存在性筛选，保留这种明确边界，不实现属性值表达式或布尔否定语法。
- 相同文本在不同分类或不同属性下的贡献分别保留，不进行有损合并。
- 精确及后缀规则使用排序引用数组、二分查找；后缀查询逐标签枚举。关键词与正则使用独立规则列表，关键词目前逐条子串匹配，正则逐条执行。首版未采用 Trie/AC 自动机。

查询接受 ASCII DNS 名字（含服务记录常见的 `_`），转小写并去掉末尾一个根点；每标签上限 63 字节，总长上限 253。不接受 URL、端口、路径、空标签或原始非 ASCII IDN；IDN 调用方先转换成 punycode。不会将正则元字符误用为查询域名字符。

此库不解析 SmartDNS `domain-rules` 配置，也不解释 `*. / -. / +.` 等原生语法。SmartDNS 集成位于 [smartdns-pro-max](https://github.com/onion83/smartdns-pro-max) 项目；配置语法校验由 SmartDNS 负责。库加载 DAT 中的正则不使用配置行的 `/` 分隔符规则。

## 正则兼容与资源限制

当前采用纯 C 的 PCRE2，**尚未承诺与 Go regexp/RE2 完全等价**。PCRE2 可接受部分 Go 不支持的表达式；正式集成前需决定兼容子集或替换引擎。差分测试通过仅证明所测数据和查询，不构成全语法等价证明。

正则限制每次匹配 100,000 步、深度 1,000、堆 1,024 KiB；达到限制直接报错，不能假装不命中。未启用 JIT。数据库最多 128 MiB、200 万条规则、10 万个分类，字符串最多 8,192 字节、单规则最多 128 个属性。固定限制仍需按生产数据验证和配置化；尚无全局内存或编译耗时预算。

解码器校验 protobuf 长度、整数溢出、wire type、必需字段、NUL 字符和规则枚举；跳过合法未知字段，拒绝未知规则类型及重复分类。二进制文件不支持文本 include。分类归一化后唯一；保留实际数据中 `!`、`-`、`_`、`.` 等分类字符。错误保存在每次调用的 gs_error，不使用全局错误字符串。

库只读传入路径，调用方应保证文件来源可信，并用私有候选文件及原子发布维护文件稳定性；库自身不负责下载、持久化事务或更新 URL 校验。

## 测试

`make test` 使用独立构造的 protobuf 样本覆盖四种匹配、多分类、属性、标签边界、异常输入、损坏数据库、失败重载、并发查询/重载、快照代际上限和 close 后旧快照。`make sanitize` 对同一组测试启用 ASan/UBSan；Linux 默认附加泄漏检测，macOS 的 Apple ASan 不提供 LeakSanitizer，因此默认关闭该项。

`make differential DAT=...` 使用独立 Go 解析/匹配器及 Go regexp，对可重现抽样域名、子域名、大写、根点输入及分类属性筛选比较完整分类集合与类型掩码。真实数据库不打包进源码，下载的样本放在 build/。

后续方向：确认 Go 正则兼容性、关键词 AC、后缀 Trie/哈希的内存性能对比、更细的查询临时内存预算和可配置资源预算。GeoIP 不在本版范围。

## Rust Web 查看器

项目根目录新增 `www/`，页面直接嵌入 Rust 可执行文件，调用同一 `libgeosite`，以只读方式浏览启动时加载的本地数据库。

```sh
make web
./build/geosite-web --file /path/to/geosite.dat
# 或 make web-run WEB_ARGS='--file /path/to/geosite.dat'
```

默认监听 `127.0.0.1:9526`；省略 --file 时使用可执行文件旁的 geosite.dat。没有文件上传、在线下载或切换数据库的 HTTP 接口。域名、关键词、正则查询和分组规则浏览的说明见 [www/README.md](www/README.md)。

## 分配器评估

可选的进程级 jemalloc/mimalloc 对比见 [实验说明](tools/README-allocators.md)。它覆盖完整加载、单/多线程查询和快照重载，不改变运行库默认分配器。Rust 的 tikv-jemallocator 不适用于这个纯 C 项目。

本轮实测结论见 [ALLOCATOR-EXPERIMENT.md](docs/ALLOCATOR-EXPERIMENT.md)：jemalloc 更明显的收益在反复重载后的保留内存；全类型查询提速有限，默认配置暂不切换。

`gs_open_selected(path, selectors, count, error)` 可按分类名称或 `tag@attribute` 预筛选 DAT，适合 SmartDNS 等已知所需分类的调用方。只解码命中分类的规则，之后仍须对每个选择器执行 `gs_selector_compile`，以验证分类及属性确实存在。传入 `selectors == NULL, count == 0` 等价于 `gs_open` 全量加载。传入非空指针且 `count == 0` 则得到空规则快照。该接口仍短暂读取完整 DAT 字节以定位 protobuf 边界，未选择分类的内部规则不逐条验证。

## 文档与许可证

- [跨平台构建与验证状态](docs/PORTABILITY.md)
- [测试方法与样本记录](docs/TESTING.md)
- [Web 查看器说明](www/README.md)
- [内存分配器实验](docs/ALLOCATOR-EXPERIMENT.md)

代码采用 [MIT 许可证](LICENSE)。数据库文件由各数据源独立提供，其许可不由本项目覆盖。欢迎通过 GitHub Issues 提交可复现的问题与改进建议；提交代码时请附上相关测试。
