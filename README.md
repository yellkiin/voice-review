# 语音批注 · Voice Review

在 Windows 原生编辑器旁边录制修改意见。选中一句话、一个单元格区域或几行代码，就能把原文和这段声音保存在同一张批注卡片里。整场审阅只录一次，中间可以给任意多处选区打起止标记。

![语音批注侧栏，展示选区、原始转写与人工修订](docs/images/sidebar.png)

## 开始使用

1. 从 [GitHub Releases](https://github.com/yellkiin/voice-review/releases) 下载 Windows x64 ZIP，完整解压。双击 `VoiceReview.exe` 使用便携版，或运行 `install.cmd` 添加到当前用户的开始菜单。
2. 点击「打开文件」选择文件，或从「更多 → 绑定已打开的窗口」选择正在编辑的文档。选择 PDF 后会自动连接 SumatraPDF，使用连续页面视图。便携版阅读器首次未被发现时，可以指定一次 `SumatraPDF.exe`。
3. 在原文中选取内容，单击「开始选区批注」即可讲这一条意见，再按一次结束。需要录整场时，单独打开「开始全局录音」。两个按钮各管自己的起止时间，共用麦克风。点「收起」，可在文档右上方直接录音、结束或展开。选区快捷键为 **Ctrl+Alt+J**。
4. 点「转文字」可选择识别引擎和本地模型，下次沿用上次确认的选择。双击「原始转写」或「人工修订」打开大窗，按 **Ctrl+S** 保存到人工修订。导出默认只生成 Markdown 报告，按需选择 Word 和音频。
5. 侧栏和收起后的工具栏保持置顶，按住空白、标签或按钮即可拖动。要隐藏到托盘，点右上角的「×」。已开始的录音和转写继续执行，单击托盘图标或再次启动程序可恢复。右键托盘图标选「退出」可完全关闭。

首次连接 VS Code 时，侧栏会安装随包提供的本地选区扩展。已打开的编辑器若提示待连接，在 VS Code 命令面板执行「开发人员：重新加载窗口」。MATLAB 的连接命令在「设置 → 编辑器连接」中。更多操作见[快速上手](docs/user/快速上手.md)。

![悬浮栏正在同时录制全局和选区，两项可分别结束](docs/images/reading-toolbar.png)

## 设置与内置教程

在已绑定的原文里，**Ctrl+Alt+G** 起停全局录音，**Ctrl+Alt+J** 起停选区批注。两条时间区间可以交叠。快捷键被占用时也能用悬浮栏操作。

| 任务 | 在侧栏操作 |
|---|---|
| 调整位置 | 拖动后会随当前文档一起移动。在文字或进度条上按住 Alt 拖动。「更多 → 恢复自动贴边」可恢复默认位置。 |
| 继续审阅 PDF | 选择 PDF 后，软件会把屏幕外的阅读器移回可见区域。点击「显示 PDF」可以找回已连接的窗口。选一条已保存位置的批注，点「定位原文」可直接返回原处。 |
| 确认 API Key | 在「设置 → 语音转写」重新打开对应密钥窗口。显示「已保存」和圆点时，本机已有该服务的密钥。 |
| 找到某条意见 | Ctrl+F 查原文、位置、机器原稿或修订。点「待转写」可进一步缩小范围。 |
| 删除与找回 | 在列表中选中批注后按 Delete 或右键删除。点列表上方的「回收站」，选中后点「还原」。支持多选，保留原声和文字。 |
| 边听边改 | 双击原稿或修订预览，展开对照栏，边听原录音边校对。Ctrl+S 保存并继续，点「保存到人工修订」保存并关闭。 |
| 批量处理 | Ctrl 或 Shift 点选后按 Ctrl+T。筛选期间「转写匹配项」只处理可见记录。 |
| 交付报告 | Ctrl+Shift+E 选择 Markdown、Word 或两种格式。勾选「同时导出音频」会把 WAV 附件放进报告文件夹。 |

![大窗校对原始转写与人工修订](docs/images/revision.png)

**在本机使用**　只导出报告时，录音仍保存在批注库。首次导出带本机链接的报告时，程序为当前 Windows 用户注册 `voicereview://` 回听入口。点击报告中的「在本机回听这条录音」会打开独立播放器，只播放对应区间。报告也会列出本机原声目录。若阅读器限制自定义链接，可在语音批注中回听。

**发给别人**　勾选「同时导出音频」后，报告使用相对路径，发送整个文件夹即可。导出成功后会记住保存目录、格式、音频选项和是否打开文件夹。

播放从本地 FLAC 音频块按需读取。异常中断后会恢复可读取的音频，音频已损坏的文字记录仍可导出。修订框提供写入状态和失败重试。[深色界面](docs/images/sidebar-dark.png) · [导出窗口](docs/images/export.png)

在侧栏点 **设置**，可分别配置录音与快捷键、语音转写和编辑器连接。点 **帮助** 或在侧栏按 **F1**，跟随教程从第一条选区批注走到导出报告。教程支持全文搜索，可在断网时使用。在设置页点 **使用帮助** 会打开对应章节。[教程文字版](docs/user/使用教程.md) · [设置窗口](docs/images/settings.png)

![内置教程的目录、搜索和翻页按钮](docs/images/guide.png)

Word、Excel 和 PowerPoint 会在滚动途中更新黄色高亮。VS Code 由编辑器在各个分栏绘制标记，PDF 将标记与原页一起绘制。MATLAB 和 Visual Studio 2010 使用编辑器原生选区。各宿主的实测结果与已知边界见[滚动性能](docs/performance.md)和[宿主验收](docs/host-acceptance.md)。

## 已验证的宿主

| 本机软件 | 实际验证的对象 |
|---|---|
| SumatraPDF 3.6.1 | 连续阅读、原生拖选文字、黄色高亮；审阅副本保存标记，批注记录关联原文件 |
| 兼容 PDF 阅读器 | 正文文字拖选、扫描页与插图矩形框选、页内高亮和重开定位 |
| Word | 正文字符区间，多个位置出现相同句子、同名文档分属不同窗口 |
| Excel | 单格、连续矩形、不同单元格中的相同值 |
| PowerPoint | 幻灯片、形状、形状内文字 |
| MATLAB R2025a | 普通 `.m` 编辑器；点击「定位原文」选中对应行列的代码 |
| VS Code | 本地 Python、Markdown、C/C++ 源文件和头文件；前方插入、原位替换、删除及重开 |
| Visual Studio 2010 Professional | C++ 文本编辑器；从批注卡片返回已保存版本的对应选区 |

每条卡片保存创建时的原文与位置。严格复核只在当前宿主能证明身份时确认选区；在 VS Code 中也可主动查看候选位置、核对后重新绑定。各宿主和视图的边界见[真机测试记录](docs/host-acceptance.md)。

## 语音转写

- **OpenAI · GPT-Transcribe。** 在「设置 → 语音转写」点「设置 OpenAI API Key」，保存项目密钥。可用逗号分隔专业术语。选中录音点「转文字」即可选择 OpenAI。确认后只上传选定的语音及自填术语，长录音自动分段。费用记在密钥所属的 API 组织。[项目密钥](https://platform.openai.com/api-keys) · [额度](https://platform.openai.com/settings/organization/billing/credit-grants) · [模型与价格](https://developers.openai.com/api/docs/models/gpt-transcribe)

- **本地免费。** 从「设置 → 语音转写」按需安装多语种 Whisper Base、Small 或 Turbo。Base 默认快速起稿，Turbo 可用于重要术语复核。首次安装需要下载，之后可断网使用，没有调用次数和分钟额度。录音时无需加载模型。[本机中文和技术词实测](docs/offline-asr.md) · [whisper.cpp](https://github.com/ggml-org/whisper.cpp)
- **DeepSeek。** 在「设置 → 语音转写」点「设置 API Key」保存个人 API Key。只在选择该引擎并发起转写时提交相应的音频。长录音会自动分段，当前费率见[官方语音识别文档](https://api-docs.deepseek.com/zh-cn/guides/asr/)。

大窗编辑时按 Ctrl+S 保存，侧栏 F2 快速修订仍随输入保存。每条批注分别保留原文位置、历次机器转写和手工修订，录音保存在批注库的 `audio` 目录。切换文件或重启后，从侧栏的文档下拉框可找回旧记录。从「更多 → 打开批注库文件夹」查看当前实际路径。默认目录为 `%LOCALAPPDATA%\VoiceReview\VoiceReview\projects\default`，也可用 `VoiceReview.exe --project "项目目录"` 指定独立批注库。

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
