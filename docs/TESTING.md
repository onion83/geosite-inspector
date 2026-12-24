# 首版验证记录

环境：Linux x86_64、GCC、PCRE2 10.46；独立参考程序使用 Go 1.27.5 的标准库 regexp。C 库及 CLI 不需要 Go。

通过的检查：

- `make test`：四类匹配、标签边界、多分类、属性筛选、分类大小写及 `!`、损坏文件、异常查询、失败重载、并发查询/重载、代际上限、close 后旧快照；另含 10 项 CLI 检查。
- `make sanitize`：ASan、UBSan、泄漏检测。
- `make parser-smoke`：对有效样本逐字节截断、1,000 次单比特变异、2,000 份随机输入；启用 ASan/UBSan 和泄漏检测。这只是有界 smoke test，不是持续模糊测试结果。
- `make differential DAT=build/test.dat`：20 组查询，分类集合及类型掩码与独立 Go 参考一致。
- `make differential DAT=build/geosite.dat`：126 组确定性抽样查询，覆盖分类、属性、主域/子域、大小写和根点，结果与独立 Go 参考一致。
- 安装至项目内部 stage 目录后，CLI 能找到 libgeosite 并查询 `steamchina.com --tag steam@cn`。

真实 dat 样本：

- 来源：https://cdn.jsdelivr.net/gh/Loyalsoldier/v2ray-rules-dat@release/geosite.dat
- 下载时间：2026-12-23T03:50:49 UTC。
- 大小：11,886,736 字节。
- SHA-256：`6de2e208199d93ecec3dd6d28a81ae78be4649c3b31605ae70e40ed3d6b47184`。
- 完整加载 1,570 个分类、549,058 条规则：domain 542,639、full 6,053、regexp 366、keyword 0。keyword 由人工样本补充测试。

以上首版结果不能证明 PCRE2 与 Go regexp 全语法等价，也未覆盖当时尚未完成的 SmartDNS 集成、生产负载、持续 fuzz 或跨平台验证；后续构建与验证应参考当前代码和 CI 结果。


后续跨平台适配已实际通过 Linux/glibc 的 CMake 动态/静态构建及 CTest、安装后独立 C/C++ 消费者链接和执行，以及 ASan/UBSan。CLI 测试新增中文路径，共 11 项。Alpine 3.23/musl 的两种构建、CTest、安装后 C/C++ 消费者和真实 dat 全量加载同样通过，见 PORTABILITY.md 和 build/musl-validation.log。Windows/macOS 代码及 CI 已准备，但尚未原生运行，不能视为已验证支持。


macOS Make 修复：修正直接 make 时向 Apple ld 传入 ELF -soname 的问题。Darwin 使用 .dylib、-dynamiclib、@rpath install name 和两条 @loader_path RPATH，并修正差分测试加载路径。Linux 的 make test（含 11 项 CLI）、ASan/UBSan/泄漏检测、20 组样本差分查询及带空格安装前缀下的 CLI 均通过。Darwin 的 make -nB 覆盖构建、安装、sanitizer 和差分命令，但这是参数检查，不是 macOS 原生运行。已增加原生 macOS Make CI，尚未远程执行。


CLI 查询语法更新：QUERY 在前、--file 指定文件，默认查找可执行文件旁的 geosite.dat；keyword/regexp 检索存储规则内容，all/domain/full 保留域名归属语义。Linux CLI 检查覆盖参数、默认路径、PATH/其他 CWD/POSIX 符号链接、UTF-8 路径、缺失下载提示、损坏文件、跨规则类型内容检索、正则编译/执行错误；共 45 项（含显式缺失文件不得退回默认文件）。库与 CLI 的 ASan/UBSan/泄漏检查通过；库域名匹配的 126 组 Go 差分查询保持一致。Alpine/musl 两种 CMake 构建及对应 CLI 检查通过，日志为 build/musl-cli-validation.log。macOS 和 Windows 原生 CI 尚未执行。

帮助更新：主命令为 search/info/check，inspect/validate 保留为兼容别名。帮助中增加逐模式 QUERY 示例及 9 条完整命令，覆盖 --file、--tag cn、--tag steam@cn、关键词和带引号的正则。Linux make test 及 49 项 CLI 检查通过；未新增 macOS/Windows 原生验证结论。

## Compiled category selectors

`make test` exercises full/suffix/keyword/regexp membership, attributes, invalid
selectors, and selectors surviving reload plus database/snapshot release. For a
real DAT, run `python3 tests/selector_compare.py build/libgeosite.so build/geosite.dat`
to compare per-category compiled membership against `gs_search(GS_ALL)` for every
category. The current 1570-category corpus passed 10746 comparisons. Core and CLI
also passed ASan/UBSan and Alpine musl after this addition; this is not a native
Windows/macOS validation claim.
