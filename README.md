# WSnip

面向 Windows 的原生截图、标注和桌面贴图工具。WSnip 以麦截 MSnip 的截图交互、标注工具和界面为参考，使用 C++20、Win32、Direct2D、DirectWrite 与系统图片编解码器。支持简体中文和 English。

## 运行

从仓库的 **Actions › Windows** 下载 `WSnip-windows-x64` 或 `WSnip-windows-ARM64`，解压后运行 `WSnip.exe`。运行后可从任务栏通知区域打开设置或发起截图。需要 Windows 11。

| 默认快捷键 | 操作 |
| --- | --- |
| `Ctrl+Alt+A` | 区域截图 |
| `Ctrl+Alt+T` | 框选后贴到桌面 |
| `Ctrl+Alt+S` | 复制当前显示器截图 |
| `Ctrl+Alt+W` | 延时截图 |
| `Ctrl+Alt+F` | 重截上次选区 |
| `Ctrl+Alt+P` | 显示或隐藏贴图 |
| `Ctrl+Alt+R` | 区域录屏 / 结束录屏 |

框选时可单击吸附到窗口，也可拖选任意区域。箭头键精调位置，`Ctrl` 加箭头键调整大小。`Enter` 复制，`S` 保存，`Ctrl+Shift+S` 另存为，`P` 贴图。主工具栏提供 12 种标注和撤销重做，选中工具后展开颜色与笔触栏。右侧可以调整圆角、添加水印或对齐窗口。

托盘菜单的「滚动长截图」可直接框选。普通截图中框选后按 `L` 也可进入。框内支持纵向、横向和反向滚动，选区外显示带定位框的实时预览。可以自动滚动、撤回上一段、复制、贴图或另存为。自动滚动需要把指针移进原窗口的取景框。`Ctrl+Alt+L` 将键盘焦点切到操作栏，可用 Tab、空格、`Esc`、`Ctrl+Z` 和 `Ctrl+Enter` 操作。选区须在单个显示器内，并给操作栏留出空间。

从托盘点「区域录屏」、按 `Ctrl+Alt+R`，或在截图中框选后按 `V`。选择 MP4 或 GIF 及画质后点「录制」。倒计时期间可以立即开始。录制中可暂停、继续或完成保存。MP4 由 Media Foundation 编码，优先使用可用的硬件编码器。GIF 逐帧写入磁盘并合并静止画面的时长。选区须在单个显示器内，并给浮动操作栏留出空间。

MP4 可以录制默认输出设备的系统声音、默认麦克风，或同时录制两者。每次录屏默认静音。暂停时停止收音，继续后音画接到暂停前。声音选项仅用于 MP4。

录制时可以显示光标和点击波纹。快捷键提示默认关闭，开启后只回显指定的组合键（如 `Ctrl+C`），标签仅在本次录屏会话内处理。点「实时标注」可使用画笔、荧光笔、箭头、矩形、椭圆、步骤序号、文字标签和聚光灯。开启「激光」后，新标记在 2.6 秒内淡出。文字工具先在画面内点选位置，再在操作栏输入并点「添加」。

录制时从托盘选择「录屏控制」可将键盘焦点切到操作栏。用 Tab 与空格操作控件。标注栏内用 `1`–`8` 切换工具、`F` 切换激光、`Ctrl+Z` 撤销、`Ctrl+Shift+Z` 重做、`C` 清空。按 `Esc` 退出标注，已经画好的标记继续显示。

贴图可拖动、缩放和边缘吸附。右键菜单提供复制、另存为、裁剪、二次标注、旋转、翻转和鼠标穿透。托盘菜单可从剪贴板和图片文件创建贴图，也可关闭鼠标穿透。

当前构建的功能覆盖范围见 [麦截功能对照](docs/parity.md)。导出支持 PNG、JPEG、BMP 和 TIFF。此版本全部在本机处理，设置存放在当前 Windows 用户的注册表中。开启登录启动会写入同一用户的启动项。

## 构建

使用 Visual Studio 2022 的 **Desktop development with C++** 和 Windows SDK。

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

输出位于 `build/Release/WSnip.exe`。Arm64 构建用 `-A ARM64` 并选择不同的构建目录。

使用 [PolyForm Noncommercial License 1.0.0](LICENSE)，沿用麦截的许可和署名。
