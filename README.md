# 语音批注 · Voice Review

在 Windows 原生编辑器旁边录制修改意见。选中一句话、一个单元格区域或几行代码，就能把原文和这段声音保存在同一张批注卡片里。整场审阅只录一次，中间可以给任意多处选区打起止标记。

![语音批注侧栏，展示选区、原始转写与人工修订](docs/images/sidebar.png)

## 开始使用

1. 从 [GitHub Releases](https://github.com/yellkiin/voice-review/releases) 下载 Windows x64 ZIP，完整解压。双击 `VoiceReview.exe` 使用便携版，或运行 `install.cmd` 添加到当前用户的开始菜单。
2. 点击「打开」选择文件，或从「更多 → 绑定已打开的窗口」选择正在编辑的文档。PDF 会在随软件提供的阅读窗口中打开。
3. 在原文中选取内容，单击「开始选区批注」即可讲这一条意见，再按一次结束。需要录整场时，单独打开「开始全局录音」。两个按钮各管自己的起止时间，共用麦克风。点「收起」，可在文档右上方直接录音、结束或展开。选区快捷键为 **Ctrl+Alt+J**。
4. 选一条批注，点「回听」或「转文字」。原始识别结果和人工修订分别保存。点「导出报告」生成 Markdown、Word 和可以携带的原声文件。

首次连接 VS Code 时，侧栏会安装随包提供的本地选区扩展。已打开的编辑器若提示待连接，在 VS Code 命令面板执行「开发人员：重新加载窗口」。MATLAB 的连接命令在「设置 → 编辑器连接」中。更多操作见[快速上手](docs/user/快速上手.md)。

![悬浮栏正在同时录制全局和选区，两项可分别结束](docs/images/reading-toolbar.png)

## 设置与内置教程

在侧栏点 **设置**，可分别配置录音与快捷键、语音转写和编辑器连接。点 **帮助** 或在侧栏按 **F1**，跟随教程从第一条选区批注走到导出报告。教程支持全文搜索，可在断网时使用。在设置页点 **使用帮助** 会打开对应章节。[教程文字版](docs/user/使用教程.md) · [设置窗口](docs/images/settings.png)

![内置教程的目录、搜索和翻页按钮](docs/images/guide.png)

Word、Excel 和 PowerPoint 会在滚动途中更新黄色高亮。VS Code 由编辑器在各个分栏绘制标记，PDF 将标记与原页一起绘制。MATLAB 和 Visual Studio 2010 使用编辑器原生选区。各宿主的实测结果与已知边界见[滚动性能](docs/performance.md)和[宿主验收](docs/host-acceptance.md)。

## 已验证的宿主

| 本机软件 | 实际验证的对象 |
|---|---|
| 内置 PDF 阅读器 | 正文文字拖选、扫描页与插图矩形框选、页内高亮和重开定位 |
| Word | 正文字符区间，多个位置出现相同句子、同名文档分属不同窗口 |
| Excel | 单格、连续矩形、不同单元格中的相同值 |
| PowerPoint | 幻灯片、形状、形状内文字 |
| MATLAB R2025a | 普通 `.m` 编辑器；点击「定位原文」选中对应行列的代码 |
| VS Code | 本地 Python、Markdown、C/C++ 源文件和头文件；前方插入、原位替换、删除及重开 |
| Visual Studio 2010 Professional | C++ 文本编辑器；从批注卡片返回已保存版本的对应选区 |

每条卡片保存创建时的原文与位置。严格复核只在当前宿主能证明身份时确认选区；在 VS Code 中也可主动查看候选位置、核对后重新绑定。各宿主和视图的边界见[真机测试记录](docs/host-acceptance.md)。

## 两种转写方式

- **本地免费。** 从「设置 → 语音转写」安装多语种 Whisper `base` 或 `small`。首次安装需要下载，之后可断网使用，没有调用次数和分钟额度。录音时无需加载模型。[whisper.cpp](https://github.com/ggml-org/whisper.cpp)
- **DeepSeek。** 在「设置 → 语音转写」点「设置 API Key」保存个人 API Key。只在选择该引擎并发起转写时提交相应的音频。长录音会自动分段，当前费率见[官方语音识别文档](https://api-docs.deepseek.com/zh-cn/guides/asr/)。

批注和声音保存在当前 Windows 用户的本机目录，可用 `VoiceReview.exe --project "项目目录"` 指定独立批注库。文档由原软件正常编辑保存。报告支持同时导出两种格式、复用整场音频或为局部单独生成 WAV。

## 编译与验证

在 Windows x64 的 PowerShell 中从仓库根目录运行。首次脚本会下载 Qt 和匹配的 C++ 工具链，供开发使用；便携版运行只需要解压好的文件。

```powershell
./scripts/build.ps1
./scripts/test-audio.ps1 -Hour
./scripts/test-hosts.ps1
python -m unittest discover -s tests/services -p "test_*.py"
./scripts/package.ps1 -Name VoiceReview-local
```

真实桌面、录音设备和外部接口各有独立测试入口。仓库提供[宿主验收](docs/host-acceptance.md)、[性能实测](docs/performance.md)、[设计方案](docs/superpowers/specs/2026-11-23-语音批注设计方案.md)和[实施计划](docs/superpowers/plans/2026-11-23-语音批注实施计划.md)。
