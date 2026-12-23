# libgeosite 多平台兼容设计与状态

`libgeosite` 是独立 C11 库，平台差异封装在私有 platform.h；公共头只依赖标准整数和大小类型。操作系统类型、pthread、Windows HANDLE、PCRE2 类型、FILE* 都不进入公共 ABI。项目不默认绑定 jemalloc/mimalloc，也不依赖 Rust。

## 平台与实际验证状态

| 平台 | 实现路线 | 当前验证 |
|---|---|---|
| Linux x86_64 / glibc | pthread + C11 atomic | 当前云端已实际构建/测试动态和静态库、CLI、中文路径、并发重载、安装与 C/C++ 消费者链接 |
| Linux x86_64 / musl | 同一 POSIX 平台层，独立构建 PCRE2/CRT | Alpine 3.23 本地容器实际验证通过：动态/静态库、CLI、中文路径、安装后的 C/C++ 消费者及完整真实 dat |
| Linux ARM64 | 同一 POSIX 平台层，ARM64 依赖 | 设计覆盖，未实机验证 |
| macOS Intel / Apple Silicon | pthread + C11 atomic，Clang，PCRE2 | 平台层、CMake 和 Make Darwin 分支已适配，尚未在 Mac 实机编译/运行；CI 仅覆盖 macos-latest 提供的原生架构，不能代表两种架构都通过 |
| Windows x64 / ARM64 | SRWLOCK + Interlocked，无 winpthreads 依赖 | 已实现 Windows 平台层、DLL 导出和 UTF-8 路径；尚未用 MSVC/MinGW 实际构建/运行；CI 配置针对 x64 |

源码适配、交叉编译成功、原生执行通过是三个不同状态，不能互相替代。当前环境只有 Linux（已分别验证 glibc 和 Alpine musl），不能宣称 Windows/macOS 已通过验证。各平台的持续集成配置见 `.github/workflows/ci.yml`；CI 结果以 GitHub Actions 的实际运行状态为准。

目标工具链为现代 GCC/Clang、MSVC 2022；Windows 10+，macOS 11+ 为首批验证目标，不承诺更旧系统。PCRE2 最低 10.42，建议各平台固定同一版本。正则仍不承诺与 Go/RE2 全语法等价。

## 线程和对象生命周期

Windows 的读写锁及 reload 串行锁使用 SRWLOCK，引用计数使用 Interlocked；Linux/macOS 使用 pthread 和 C11 atomics。引用增加在受保护的 current 上进行，读锁释放后查询不可变快照；引用减少具有 acquire/release 语义，旧快照最后一个引用释放后回收。Windows 的 Interlocked 提供更强屏障。

不引入跨平台 pthread 仿真库。测试线程也使用原生 CreateThread 或 pthread。Windows 锁类型、C11 atomic 的布局不进入公共结构，避免调用方依赖编译器内部类型大小。

所有库对象必须由对应 libgeosite 实例创建和释放，不跨 DLL 调用 free，不把借用分类字符串交给宿主分配器释放。close 前调用方阻止同一 db 的新 acquire/reload，并等待已在执行的操作完成；已经持有的快照可以晚于 db 销毁，但所有快照都必须在 DLL/dylib/so 卸载前 release。库不在 DllMain 中加载数据库、等待锁或创建后台线程。这些规则在静态、动态库下相同。

## C ABI 与构建产物

公共 API 使用 `extern "C"`、GS_API 导出宏和 Windows 的显式 `__cdecl`。Windows 动态库区分 dllexport/dllimport；静态消费者通过 GEOSITE_STATIC 禁用 dllimport。内部符号在 CMake 共享库构建中默认隐藏。

| 平台 | 动态库 | 静态库 |
|---|---|---|
| Linux | libgeosite.so（CMake 带版本/SONAME） | libgeosite.a |
| macOS | libgeosite.dylib（CMake 带版本） | libgeosite.a |
| Windows MSVC | geosite.dll + geosite.lib 导入库 | geosite.lib |

ABI 目前尚未冻结，CMake 版本兼容按 ExactVersion 处理。不同 OS、CPU、位数和 CRT 分开构建，不混用二进制。尤其不能把 glibc .so 用于 musl，也不能把 Linux 的分配器 preload 机制作为 Windows/macOS 的默认实现。

Windows 动态版本将 geosite.dll 安装到 bin，与 CLI 同目录；PCRE2 DLL 由打包方提供匹配版本。不要混用不同 CRT 编译选项的静态依赖。macOS 设置相对安装 RPATH，支持普通前缀安装，不把云环境绝对路径写入发布包。Linux 同样使用相对 RPATH。

## 路径、文本与 dat

路径接口统一接收 UTF-8。Windows 内部用 MultiByteToWideChar 严格转换为 UTF-16，再调用 _wfopen；CLI 使用 wmain 接收原生命令行并转换为 UTF-8，避免 ANSI 代码页损坏中文路径。Linux/macOS 将 UTF-8 路径传给系统。库不改变工作目录，不做文件名大小写或 Unicode 规范化，也不承诺绕过 Windows 的系统长路径策略。

查询域名仍是 ASCII/punycode，与操作系统 locale 无关；不能把 Windows 本地代码页编码的字符串直接当域名或 UTF-8 路径传入。dat 为平台无关的二进制 protobuf，逐字节解码，不依赖 CPU 字节序和结构体对齐。

当前文件上限 128 MiB，小于 Windows 32 位 long 的 ftell 上限。未来提高到大文件时需同时改 64 位文件定位接口，不能只调大限制。

## 统一 CMake 构建

Linux（先安装 PCRE2 开发包）、macOS（例如 `brew install pcre2`）：

```sh
cmake -S . -B build/native -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON
cmake --build build/native --parallel 2
ctest --test-dir build/native --output-on-failure
cmake --install build/native --prefix /desired/prefix
```

macOS 可额外指定 `-DCMAKE_PREFIX_PATH="$(brew --prefix pcre2)" -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0`。Intel/ARM64 分别构建；生成 universal binary 需要依赖也提供对应架构，不会自动把单架构 PCRE2 变成 universal。

Windows 使用安装了 MSVC C/C++ 工具链的终端和 vcpkg；下例在 PowerShell 中逐行执行，VCPKG_ROOT 指向用户自己的 vcpkg 目录：

```powershell
& "$env:VCPKG_ROOT/vcpkg.exe" install pcre2:x64-windows
cmake -S . -B build/native -A x64 "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" -DVCPKG_TARGET_TRIPLET=x64-windows -DBUILD_SHARED_LIBS=ON
cmake --build build/native --config Release --parallel 2
ctest --test-dir build/native -C Release --output-on-failure
cmake --install build/native --config Release --prefix stage
```

`-DBUILD_SHARED_LIBS=OFF` 切换 libgeosite 静态库；这不等于把所有依赖也静态链接。Windows 若使用静态 PCRE2，视所选包设置 `-DGEOSITE_PCRE2_STATIC=ON`，并匹配 vcpkg triplet 与 CMAKE_MSVC_RUNTIME_LIBRARY。库功能不依赖 Python，Python 只用于测试；纯库构建可设置 `-DBUILD_TESTING=OFF -DGEOSITE_BUILD_CLI=OFF`。

Linux/macOS 均可直接运行 `make`，Windows 使用 CMake。Darwin 分支使用 `-dynamiclib`、`-install_name @rpath/libgeosite.dylib`，可执行文件分别带 `@loader_path` 和 `@loader_path/../lib` 的 RPATH；不再向 Apple ld 传入 ELF 的 `-soname` 或 `$ORIGIN`。macOS 的 `make sanitize` 默认关闭不受支持的 LeakSanitizer，但保留 ASan/UBSan。基准性能工具依赖 /proc、LD_PRELOAD 等，仅用于 Linux，不参与默认 CMake 构建。

## 安装后供其他项目使用

```cmake
find_package(geosite CONFIG REQUIRED)
target_link_libraries(my_program PRIVATE geosite::geosite)
```

安装目录通过 CMAKE_PREFIX_PATH 指定。动态库消费者不需要看到 PCRE2 头；静态链接的依赖由 CMake 包传递。手工链接 Windows 静态库时需自行定义 GEOSITE_STATIC、链接依赖并匹配 CRT；建议使用导出的 CMake target。

独立 C/C++ 消费者示例在 tests/consumer，用于验证安装包导出的头、符号和传递依赖，而非直接链接源码树。

## CI 与尚待验证项

已准备 Linux/macOS/Windows × 动态/静态构建和 CTest，以及 Alpine musl 构建；另增加 Linux/macOS 原生 Make 构建、测试、sanitizer 和安装后 CLI 检查。测试包括四类匹配、损坏数据库、失败重载、并发查询与连续重载、快照版本上限、DLL 生命周期边界和 UTF-8 文件名。Release 测试显式保留断言，防止测试调用被 NDEBUG 去掉。

还需在 Windows/macOS 原生执行这些测试、测试安装后的运行时依赖分发，并补充 ARM64 原生构建。分配器性能结果只适用于记录中的 Linux/glibc 基线，不能外推到其他平台或平台层改动后的版本。

未来如需要平台无关的自定义分配器，可通过版本化 options 接收宿主 allocator 回调；每个对象/快照必须携带所属分配器及其上下文，直到最后引用释放。PCRE2 的 general context 也需接入一致的分配/释放规则，不能只替换部分 malloc。这一接口目前未实现，不把 LD_PRELOAD 当成公共 API。


## 本次 musl 实际验证

本地使用 Alpine 3.23、GCC 15.2.0、PCRE2 10.49 构建，构建用户为容器内 UID 1000，源码只读挂载，输出单独写入 build/musl；测试时关闭容器网络。动态和静态两种配置的 CTest 全部通过，安装后 C/C++ 消费者均可链接和执行。两种 CLI 均完整加载 1,570 个分类、549,058 条规则，并正确命中 steam@cn。

readelf 验证系统解释器为 `/lib/ld-musl-x86_64.so.1`。这证明本次 x86_64 musl 构建和运行，不代表已生成 ARM64 或全依赖静态包。完整记录见 [build/musl-validation.log](build/musl-validation.log)。


## CLI 默认数据库路径和内容检索

CLI 支持 `search QUERY --file PATH --tag TAG --type MODE`。省略 --file 时从操作系统取得命令自身路径：Linux 使用 /proc/self/exe，macOS 使用 _NSGetExecutablePath + realpath，Windows 使用 GetModuleFileNameW 并转换成 UTF-8。不会把 CWD 当默认文件目录；显式 --file 的相对路径仍相对于 CWD。

CLI 的 keyword/regexp 模式通过只读规则枚举做内容检索；C API gs_search 的数据库类型语义保持不变。缺失文件只提示 geosite.dat/dlc.dat 的下载地址，没有引入网络库或自动下载。规则枚举视图只在回调中有效，内部字符串受快照生命周期保护。

新 CLI 已在 Linux/glibc 及 Alpine/musl 的动态/静态构建下通过测试，覆盖 PATH、其他工作目录、POSIX 符号链接、中文路径、缺失提示和正则执行上限；完整 musl 记录见 build/musl-cli-validation.log。macOS/Windows 的系统路径实现已编写，但原生验证状态仍未改变，不能将 Linux 通过当作两者验证通过。
