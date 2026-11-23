# Windows 语音批注验收记录

## 0.2.0

| 场景 | 实测结果 |
|---|---|
| 旧版症状 | 在真实 Word 中先放置插入点，选中第二个重复词后立即按开始。0.1.0 只刷新摘录，没有开始录音。 |
| 已打开的文档，无需先选中文字 | Word 仅有插入点时能读到文档路径，另一窗口打开同名文档后仍能识别原窗口。Excel 选择两块不连续的区域时能识别工作簿。PowerPoint 在选择文字前能识别演示文稿。Visual Studio 2010 的 C++ 编辑器和 MATLAB R2025a 的 `.m` 编辑器都在光标处返回了实际文件路径。五项均使用本机原生程序和独立样本。 |
| MATLAB 和 Visual Studio 的原文定位 | 在 MATLAB R2025a 的 `.m` 文件和 Visual Studio 2010 的 C++ 文件中分别批注第二个重复词。关闭文件再打开，先选第一个词，执行定位后，MATLAB 选中了第 2 行的 `same`，Visual Studio 选中了第 14 列的 `repeat`。两份文件定位前后的 SHA-256 一致。修改并保存后，两款编辑器均拒绝旧锚点。Visual Studio 在有未保存修改时也保留光标原位。 |
| 独立与交叠录音 | 新版在同一路径点一次即保存所选原文和声音。一条独立选区持续 36,800 个样本，在其内部可分别开启并结束两次全局录音，区间为 [7,360, 15,040) 和 [21,120, 29,760)。导出回归逐样本比对交叠区间的实际 WAV。 |
| VS Code 中选中 133 字的 Markdown | 日常用户配置加载 1.1.1 扩展，新开一个合成文档窗口。两行是完全相同的 133 个汉字。用键盘选中第二行，原生选区为第 2 行第 1 至 134 列（右端不含）。通过 Windows UI 自动化点一次侧栏按钮，独立录制 10,560 个样本。另一次全局录制 26,240 个样本，其中选区批注为 [7,040, 18,560)。SQLite 中的两条选区批注均保留了第二行的位置和完整原文。 |
| 阅读工具栏 | 真实 PDF 窗口配合悬浮栏和默认麦克风完成单条录音及全局内的选区录音。独立条目为 6,720 个样本。另一场全局录下 32,640 个样本，局部区间为 [6,720, 24,960)。窗口回归另检验收起、移动后保持收起、展开及点击时保持文档焦点。 |
| PDF 图文 | 文本重复、拖选至行末留白、旋转、缩放、切页、重开与替换版本均有回归。带图像流的合成扫描页经框选可保存 7,040 个录音样本，重开可定位原矩形，导出的 Markdown 和 Word 都包含扫描页号及区域坐标。 |
| Office 原文高亮 | 在真实 Word、Excel、PowerPoint 中选择第二处相同内容，核对单独的屏幕坐标，点击定位返回原处。高亮期间三份 Office 样本文档均保持已保存状态。 |

音频采样率为 16 kHz。所有桌面录音使用临时测试项目，分发内容仅含软件、文档和两张界面截图。

在装有 Word、桌面版 VS Code 和可用麦克风的 Windows 电脑上，从仓库根目录运行以下 PowerShell 命令可复测单击和交叠录音。`-SingleClick` 使用临时 Word 文档，`-VSCode` 在当前 VS Code 配置中新开专有 Markdown 窗口。每次都会检查实际选区和录音区间。

```powershell
.\scripts\build.ps1
.\scripts\install-editor.ps1 -Editor VSCode -SourceRoot .
$env:Path = (Resolve-Path .deps/bin).Path + ';' + (Resolve-Path .deps/Tools/mingw1310_64/bin).Path + ';' + $env:Path
$env:QT_PLUGIN_PATH = (Resolve-Path .deps/plugins).Path
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tests\hosts\app-live.ps1 -Application .\build\qt-release\VoiceReview.exe -SingleClick
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\tests\hosts\app-live.ps1 -Application .\build\qt-release\VoiceReview.exe -VSCode -Probe .\build\qt-release\host_probe.exe
```

## 0.1.0

2026-11-23 · Windows 11 x64

| 轮次 | 操作与证据 |
|---|---|
| 原生构建和回归 | 固定版本 Qt 6.8.1、MinGW 13.1、CMake 与 Ninja；在中文路径完成独立构建。CTest 覆盖 SQLite、录音轨道和跨组件报告工作流。 |
| 宿主与重复选区 | 在真实 Word、Excel、PowerPoint、MATLAB、VS Code、Visual Studio 2010 的测试文件中读取原生位置与原文。VS Code 另测 UTF-16、前方插入、覆盖、原位重新输入和关闭重开。详见[宿主实测](host-acceptance.md)。 |
| 审阅完整流程 | 从便携程序打开一份 Word 样本，选第二个重复词，开启全局和局部录音，结束局部，回听，输入修订，结束全局，重开取回文字。一次通过的实录为全局 39,009 个 16 kHz 样本，局部区间为 [10,560, 28,160)。原音和临时资料库于测试后清理。 |
| 音频可靠性 | 用可复现的合成信号核对一小时、57,600,000 个样本；覆盖原录跨块、标记点、导出、缺块、坏块与排他文件锁。分别验证临时读取失败后重试和确实中断时只恢复连续前缀。 |
| 转写与报告 | 真实下载安装多语种 base，断网运行 whisper.cpp，用公开英文音频和本机合成中文核对文本。DeepSeek 官方 API 实收 59,440 个 16 kHz 样本（3.715 秒），完整返回“请补充实验温度和测量时间。”。协议夹具另测长录音分段、失败重试与续传。实际 Word 成功打开搬移后的 DOCX 及音频链接，跨组件回归核对两种报告的文字、区间及相对音频文件。 |
| 安装与性能 | 非管理员安装、升级、卸载、数据库保留；在清除开发 SDK 路径后实际启动便携程序。165 Hz 单屏跟随、终点边距、五分钟常驻资源详见[性能报告与采样口径](performance.md)。 |

一小时音频是加速的逐样本验证。五分钟空闲和桌面帧测量使用实际墙钟。60/120 Hz、多屏及持续一小时的真实麦克风占用仍需在相应配置单独测量。
