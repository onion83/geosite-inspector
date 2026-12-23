# 分配器实验

此性能工具仅用于 Linux：依赖 /proc、sched affinity、pthread barrier、dladdr 和 LD_PRELOAD。它不会参与 Windows/macOS 的默认库构建。

此实验只增加 benchmark，不修改 libgeosite 匹配算法、不改变默认分配器，也不将 jemalloc 私有实例嵌入共享库。`tikv-jemallocator` 是 Rust 包装，本项目为纯 C，不需要引入它。

## 复现

准备同一版本的完整 geosite.dat、jemalloc 和可选 mimalloc 的共享库：

```sh
make build/bench-allocators
python3 tools/bench_allocators.py \
  --dat build/geosite.dat \
  --jemalloc /path/to/libjemalloc.so.2 \
  --mimalloc /path/to/libmimalloc.so \
  --rounds 5
```

只对比 glibc/jemalloc 时省略 `--mimalloc`。默认输出位于 `build/allocator-benchmark/`，包含元数据、确定性 corpus、每轮原始数据和汇总。`--output` 可将新实验存放到独立目录；相同输出目录中的测量文件会被替换。

可选 Make 入口：

```sh
make allocator-bench DAT=build/geosite.dat \
  BENCH_ARGS='--jemalloc /path/to/libjemalloc.so.2 --mimalloc /path/to/libmimalloc.so --rounds 5'
```

`LD_PRELOAD` 在子进程启动前生效，替换整个被测进程的 malloc/calloc/realloc/free，包括 libgeosite 和 PCRE2；不是仅替换其中一个模块。基准用 `dlsym/dladdr` 确认实际 malloc 提供者，并核对不同分配器的分类结果指纹和匹配计数。

## 测量口径

- 完整加载所有分类和规则，不仅加载被查询的分类。文件缓存预热，加载时间包含读取、解析、正则编译及索引构建；不包含网络下载。
- 每轮随机交错分配器和场景顺序；每个场景独立启动新进程。每项至少 3 轮，默认 5 轮。
- glibc、jemalloc、mimalloc 使用默认参数，不主动 purge、不额外调整线程缓存或 arena；移除继承的相关环境配置。
- 512 条确定性查询：256 条规则中的域名、128 条子域名、128 条 `.invalid` 负样本。分类场景同时包含 tag 和 tag@attribute；不将负样本无条件假定为不命中，因为数据库正则仍可能匹配。
- 全匹配 GS_ALL、仅后缀 GS_DOMAIN、指定分类 GS_ALL 三种场景；分别测 1、4 个查询线程。
- 每线程先预热 512 次。计时覆盖每请求 acquire/search/release，记录每次延迟及整体 QPS，含计时器开销，不包含命令行输出或 Python FFI。
- 记录 P50/P95/P99、加载后 RSS、查询后 RSS、进程最大 RSS、三次串行 reload 平均耗时和 close 后 RSS。基准自身 corpus、时延数组和线程栈也计入进程内存，不能把数值全归因于数据库。
- reload 场景持有旧快照直到新快照发布后再查询/释放；用于观察双快照内存和恢复，不代表并发 reload 时的查询尾延迟。
- 1 线程场景固定到一个允许 CPU，4 线程场景固定到四个允许 CPU；记录 cgroup CPU 配额和每次运行节流计数。共享云环境存在调度噪声；较小差异不能直接外推生产收益。
- 所有查询在同一完整数据库上进行。当前真实样本不含 keyword；关键词正确性由单元测试覆盖，这份性能结果不代表关键词密集型数据库。

RSS 是 resident 内存，并不等于 allocator 的逻辑 allocated bytes；close 后的 RSS 还包括代码、共享库、线程缓存与分配器保留页。单次进程峰值 RSS 不能表示持续数日运行的内存趋势。
