# WSnip 开发指南

WSnip 是 Windows 原生截图与效率工具。功能和交互以同级的 MSnip（麦截）仓库为基准。支持 Windows 11 x64 和 Arm64。应用以 C++20、Win32 和系统图形、媒体、辅助功能 API 实现。核心运算放在 `src/core`，窗口与平台调用放在 `src/win`。

- 窗口布局用 DIP。抓屏、选区、像素处理和导出用物理像素。矩形保持左闭右开，虚拟桌面允许负坐标。
- 托盘待机只处理系统消息。按需建立和释放抓屏、编码、推理会话。长图、动图和历史记录要设定上限，窗口关闭后释放资源。
- 用户可见交互支持简体中文和 English。自绘控件须提供可读名称和键盘入口。校验 100%、150% 和混合 DPI，并覆盖窄屏、暗色和高对比度。
- 日志只记录事件和错误码。不要记录图像、剪贴板、翻译内容、完整文件路径、云服务地址或凭据。默认本地处理。添加网络功能时在 README 说明用途、数据和开关。
- `cmake -S . -B build -G "Visual Studio 17 2022" -A x64` 配置。`cmake --build build --config Release --parallel` 构建。`ctest --test-dir build -C Release --output-on-failure` 测试。GitHub Actions 同时构建 x64 和 Arm64。
- 更新实现时同步 [麦截功能对照](docs/parity.md) 的对应项。自动单测、CI 编译和交互实测各自记录。
