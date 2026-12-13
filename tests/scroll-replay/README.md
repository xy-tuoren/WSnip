# 长截图本地回放

这里的命令行工具直接编译 WSnip 的 C++ 长截图核心，支持在 Windows、macOS 和 Linux 上检查同一批录屏。它只用于开发，不会链接进 WSnip。回放不需要运行浏览器。

## 运行

使用 CMake 3.24 或更新版本、C++20 编译器以及 Python 3.9 或更新版本。读取 PNG 需要在运行脚本的 Python 环境安装 Pillow。没有 Pillow 时，独立的 CTest 仍可检查二进制输入和双向拼接。

```sh
cmake -S tests/scroll-replay -B out/replay -DCMAKE_BUILD_TYPE=Release
cmake --build out/replay --config Release --parallel
ctest --test-dir out/replay -C Release --output-on-failure
python3 tests/scroll-replay/replay.py out/replay/WSnipScrollReplay /path/to/recordings \
  --trajectories gentle fast updown auto tail --jobs 3 -o out/report.json
```

使用 Visual Studio 生成器时，可执行文件通常为 `out/replay/Release/WSnipScrollReplay.exe`。默认只运行 `gentle`、`fast` 和 `updown`。可用 `--sites` 和 `--modes` 限定页面及取景。每个并行任务都会为所选的各个取景分别维护一份画布，内存不足时使用默认的一个任务。

## 合成页面性能测试

运行 `out/replay/WSnipScrollReplay --benchmark` 即可测试，无需 Python、图片或桌面权限。使用 Release 构建，比较时选用同一台机器和编译器，交替运行多个版本。

基准页为 1600 × 900 的视口和 5700 行的原图。每次滚动 100 步，匀速为每步 48 像素，变速依次为 27、43、62 和 60 像素。每种速度分别使用居中 120 像素高的选区和整个窗口。输入图像在计时前准备好，计时不包含系统采集和桌面合成。

程序逐步核对位置，每三步生成一次预览，最后逐像素比较整张导出图。输出单位为毫秒，`ingest` 和 `preview` 分别显示中位数与 P95，`export` 只计最后一次导出。任何位置或像素错误都会使测试失败。

单独的 `search` 测量只计正文位移核对。固定前一帧，每次传入相同的候选像素和新的空缓存。对 1200 × 800 与 2560 × 1440 的全白、窄列文字、整页文字和纹理画面，预热 5 次后测 140 次，报告中位数和 P95。全白须找不到位移，其他场景须给出准确位移。该数据不包含抓屏、预览与导出。

基准测试最后分别生成一张 1600 × 5700 的纵向长图和一张 5700 × 1600 的横向长图。在已完成拼接的同一张画布上各导出五次，报告中位数和最大值。每次都用完整原图逐像素核对。

## 在 Windows 上测量最终导出

用仓库根目录的 Windows Release 构建生成 `WSnipScrollExportTests.exe`。不带参数会运行大图、缓冲区生命周期与错误恢复测试。传入 `--benchmark` 时，每个进程只测一次，避免前一轮进程峰值影响下一轮。以下 PowerShell 命令交替测量保留拼接状态的快照和完成会话的成图。

```powershell
$program = ".\build\Release\WSnipScrollExportTests.exe"
foreach ($round in 1..4) {
    foreach ($case in "single","down","up","short","fold","across") {
        foreach ($order in 0,1) {
            $options = @("--benchmark", $case)
            if (($round + $order) % 2) { $options += "--snapshot" }
            & $program @options
            if ($LASTEXITCODE -ne 0) { throw "Export failed ($case)" }
        }
    }
}
```

Windows 的 x64 和 ARM64 构建各自对向下与横向长图运行一次快照和最终导出。像素不一致时构建会失败。内存与耗时会随机器状态变化，单次测量仅供排查。

每次输出导出前后两个时点的进程历史峰值，分别为工作集和提交量，单位为 MiB。时间只计输出图像生成。每帧按坐标生成，核对导出时再次按坐标计算，无需同时保存同尺寸的完整对照图。默认视口为 2560 × 1440，每次移动 360 像素。横向按 1440 像素的高度滚动。测试不会读取本机屏幕。

## 自动滚动延迟回放

运行 `out/replay/WSnipScrollReplay --check-wheel`，或使用上面的 CTest 命令。不需打开窗口、模拟系统输入或等候真实的延迟。测试让控制器、拼接器与预览通知按同一虚拟时钟运行。取帧间隔为 32–960 毫秒，送达预览的延迟为 0–512 毫秒，首次取帧时刻也会变化。

两种取景分别对应纵向和横向桌面测试的正文范围。每种组合回放三种页面，分别是可滚动 391、1500 像素的连续滚轮页面和 391 像素的整格滚轮页面。方向均为已记住的反向滚轮。4560 组回放逐次检查匹配位置、发出的方向和到达页尾的时间条件，再逐像素检查完整导出。横向页面直接使用换轴后的行坐标。系统输入、桌面抓屏与实际换轴由 Windows 前台测试覆盖。

## 输入和测量

将每条轨迹保存在 `<根目录>/<页面名>/<轨迹名>/`。该目录包含完整视口的 PNG 序列和 `meta.json`。下面的例子使用宽 1200、高 800 的视口，设备像素比为 2，PNG 为 2400 × 1600 像素。

```json
{
  "dpr": 2,
  "viewport": {"w": 1200, "h": 800},
  "region": {"topPx": 0, "heightPx": 1600},
  "traj": "fast",
  "frames": [
    {"file": "f000.png", "offsetPx": 200},
    {"file": "f001.png", "offsetPx": 460}
  ]
}
```

- `full` 使用给定区域。其余模式取 120 DIP 高的条带，过矮时取整个区域。`middle` 居中，`top` 从区域上沿下移 72 DIP，`bottom` 在区域下沿留 8 DIP。每次采集都经过产品的取景范围规划。
- Python 将帧像素、尺寸、取景和活动标记送入核心。首帧和自动滚动轨迹始终有效，手动轨迹在参考位置改变的那帧及之后四帧有效。核心不会收到参考位移。脚本以第一帧为原点，在回放结束后比较位置。
- `exact` 统计位置完全一致的帧数，包含暂停和未写入的帧。`wrong` 记录已接受的位置变化中偏离参考位置超过 2 像素的帧号，从 0 开始。可能有连续多帧受到同一次错位影响。
- `covered` 要求轨迹有移动、两端都到达过参考位置的 2 像素范围内，期间无错位、无断点。它不保证图片内容正确，也不表示最后停在预期位置。末帧误差见 `final_error`。
- `mixed_frames` 统计同一帧混有两个滚动位置而暂缓处理的次数。桌面采样器在边缘刷新异常时会等待 DWM 并重新抓取。离线回放无法多抓一帧，因此在同一张图上复核，仍然混合时等下一帧。回放没有模拟实际重抓耗时和自动滚动时序。
- `trace` 每项依次是状态、位置、输出高度、是否存在断点和处理用时（微秒）。状态为 -2 分批刷新、-1 跳过、0 未变、1 启动、2 回看、3 扩展、4 暂停定位、5 达到上限。计时包含分批刷新检查和 `observe_capture`，不含读图、预览与最终导出。
- `checked_rows` 只核对初始选区和后续实际扩展时新出现的选区行，每行取正中三分之一的像素计算指纹，与导出结果比较。不会核对两次选区之间借用的行。出现断点或高度无法对应时跳过。`changed_rows` 还会计入固定栏去重和遮挡修复造成的差异，需配合有已知原图的逐像素单测检查。

所有处理都在本地进行。报告包含页面目录名、轨迹、尺寸、位置、时间和计数。录屏和报告可能包含使用信息，请放在版本库外或被忽略的 `out/` 中。开发样本和独立验证样本应分开运行和报告。
