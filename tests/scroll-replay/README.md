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

基准测试最后分别生成一张 1600 × 5700 的纵向长图和一张 5700 × 1600 的横向长图。在已完成拼接的同一张画布上各导出五次，报告中位数和最大值。每次都用完整原图逐像素核对。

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
- `trace` 每项依次是状态、位置、输出高度、是否存在断点和处理用时（微秒）。状态为 -1 跳过、0 未变、1 启动、2 回看、3 扩展、4 暂停定位、5 达到上限。计时仅含 `observe_capture`，不含读图、预览与最终导出。
- `checked_rows` 只核对初始选区和后续实际扩展时新出现的选区行，每行取正中三分之一的像素计算指纹，与导出结果比较。不会核对两次选区之间借用的行。出现断点或高度无法对应时跳过。`changed_rows` 还会计入固定栏去重和遮挡修复造成的差异，需配合有已知原图的逐像素单测检查。

所有处理都在本地进行。报告包含页面目录名、轨迹、尺寸、位置、时间和计数。录屏和报告可能包含使用信息，请放在版本库外或被忽略的 `out/` 中。开发样本和独立验证样本应分开运行和报告。
