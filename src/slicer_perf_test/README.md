# slicer_perf_test

独立的 C++17 CLI，直接链接当前源码树的 `libslic3r`，调用真实的
`Model::read_from_file → Print::apply → Print::process → Print::export_gcode`。
不启动 Orca GUI，不使用模拟切片或预先生成的 G-code。

## 编译

在已配置好 Orca 依赖的源码目录运行：

```powershell
cmake -S . -B build -DSLIC3R_BUILD_PERF_TEST=ON
cmake --build build --target slicer_perf_test --config Release --parallel 2
```

Windows 多配置生成器的产物为：
`build/src/slicer_perf_test/Release/slicer_perf_test.exe`。
该目标独立于 GUI 和测试套件；依赖 DLL 会复制到可执行程序目录。
`-DSLIC3R_BUILD_PERF_TEST=OFF` 可以关闭该工具。

## 使用

```powershell
.\slicer_perf_test.exe "C:\测试模型\立方体测试.3mf"
.\slicer_perf_test.exe "C:\测试模型\立方体测试.3mf" --runs 5 --output-dir "C:\perf_results"
.\slicer_perf_test.exe model.3mf --resources "C:\Orca\resources" --preprocess-threads 1
```

默认执行一次。`--runs N` 为每次运行启动独立的新进程，避免重复导出缓存以及
进程内存峰值累计影响多次结果。默认使用核心库的正常线程设置；
`--preprocess-threads N` 只限制导入和切片阶段，导出前恢复正常并发。

非 U1 项目在内存中加载完整的原生 **Snapmaker U1 / 0.4 mm** 打印机预设，
保留工艺、耗材、模型、绘色及盘级设置。输入 3MF 不会被写回。
已有 U1 项目的设置保持原样。资源优先使用 `--resources` 指定目录，
其次搜索可执行程序附近的安装资源及本次编译的源码资源目录。
多盘切换机型时仅平移到新的盘原点，保留盘内位置，不缩放或重新摆盘。
某盘存在超出打印范围的可打印实例时，跳过整盘，避免静默漏掉模型。
没有 Orca 盘元数据的普通 3MF 按一个逻辑盘处理。

## 输出及统计口径

每次调用在 `--output-dir` 下创建唯一的 `session_*` 目录；默认根目录为
当前工作目录中的 `slicer_perf_results`。

- `runs.json`：每次独立运行的结果及退出码。
- `run_N/result.json`：逐盘耗时、成功/空盘/跳过状态、失败阶段与错误、内存峰值。
- `run_N/plate_N.gcode`：实际导出的 G-code，保留供检查。

`export_ms` 包围 `Print::export_gcode()`，包含真实 G-code 生成、文件写入及
`GCodeProcessorResult` 结果交接。`successful_export_ms` 为成功盘的导出时间之和；
导入、U1 转换、配置和切片分别记录。失败盘记录后继续下一盘，空盘不计导出时间。
比较两版时应使用相同的有效盘集合，不能把成功盘数量不同的合计直接当作优化率。
对比时请给两版传入同一份 3MF 和同一个 `--resources` 目录，保证非 U1 转换使用的预设一致。

内存来自操作系统的进程峰值，包含导入、转换、切片和此前的盘；不是纯导出阶段峰值。
Windows 同时记录峰值提交内存与峰值工作集，Linux/macOS 记录峰值 RSS；
无法取得的指标为 `null`。

本工具使用正常链接的生产核心，不加入此前实验基准的私有 Fill 初始化覆盖、
证明摘要或导出后强制落盘步骤。因此需要复现旧报告时，应同时注明测试入口和线程设置，
不要将不同口径的数字直接混用。

退出码：`0` 表示每次运行至少有一个盘导出成功；部分失败通过 JSON 的 `partial`
状态表示。`2` 表示参数/资源/报告错误，或某次运行所有盘均未成功。
