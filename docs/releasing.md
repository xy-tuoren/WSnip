# 发布 WSnip

## 便携试用版

从同一提交的成功构建取 x64 和 ARM64 ZIP。核对 SHA-256、EXE 架构与随包许可证。新建 GitHub 预发行版，例如 `v0.1.0-preview.1`，将标签指向构建提交。附上两个 ZIP 和 `SHA256SUMS.txt`，并在发布说明中标注签名状态与尚待验证的使用环境。

## 签名稳定版

发布使用 Windows x64 和 ARM64 版的 `WSnip.exe`。发布标签必须是 `v` 加上 CMake 项目版本，例如 `v0.1.0`。从同一提交获取两个已通过测试的 Release 构建，并在 Windows 上用同一发布密钥签名及加时间戳。签名可以由持有密钥的工作站或签名服务完成。

```powershell
.\scripts\Stage-Release.ps1 -Tag v0.1.0 `
  -X64Executable .\x64\WSnip.exe -Arm64Executable .\arm64\WSnip.exe
```

脚本检查架构、版本资源、Authenticode 信任状态、时间戳和两份文件的签名公钥。输出两个 EXE、两个带许可证的便携 ZIP 和 `SHA256SUMS.txt`。先将五个文件上传到对应标签的 GitHub Release 草稿，确认文件齐全后再发布稳定版。

应用内更新按本机架构选取 EXE，校验 GitHub 提供的 SHA-256、大小、PE 架构和版本资源，并要求有效的 Windows 签名及与当前安装相同的签名公钥。轮换签名密钥时，用户需要从发布页手动安装一次，再从新签名继续应用内更新。
