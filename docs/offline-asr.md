# 离线中文转写的选择与实测

在「设置 → 语音转写 → 离线模型」选择 **Turbo · 精细识别**，点击「安装所选模型」，再保存设置。它使用 Whisper large-v3-turbo 的 Q5 量化权重。安装后可以断网转写，没有调用次数或时长额度。模型由独立进程在转写时加载，运行结束后释放。首次使用仍默认选 Base。

| 可选模型 | 权重下载 | 适合的工作 |
|---|---:|---|
| Whisper Base | 141 MiB | 快速得到初稿，或在普通笔记本上批量处理 |
| Whisper Small | 465 MiB | 可以接受比 Base 更长的处理时间 |
| Whisper large-v3-turbo Q5 | 547 MiB | 给重要的中文或中英混合批注重转一遍，再核对术语 |

### 在同一台 Windows 笔记本上的结果

2026-11-29，Intel Core i7-12700H，whisper.cpp 1.8.2，CPU 六线程、自动判断语种。用系统简体中文语音合成两段音频，将每个 WAV 分别交给两款模型。耗时从启动转写服务到收到文本，包括校验权重和加载模型；内存取解码进程的峰值工作集。

| 音频 | Base | Turbo Q5 |
|---|---|---|
| 8.47 秒普通话，讲实验报告中的温度、时间和测量方法 | 正文正确，繁体，有标点；4.48 秒，305 MiB | 正文正确，简体，缺少句末标点；47.18 秒，814 MiB |
| 10.80 秒，中文夹 Python、Excel、MATLAB 和“矩阵的特征值” | 识别为 Python、XL、MathLab、“举证的特征值”；4.78 秒，305 MiB | 识别为 python、excel、metlab、“矩阵的特征值”；50.77 秒，813 MiB |

在第二段样本里，Turbo 改正了 Excel 和“矩阵”，MATLAB 的拼写仍要人工修订。两段合成样本无法估计真人、口音、环境噪声或任意变量名的整体错误率。两款模型的下载体积和实测运行内存是不同的指标。

### 安装与取消

Turbo 的一键安装按 16 MiB 请求官方权重。服务核对每段的位置和长度，收齐后验证完整文件的 SHA-256，再将模型放入本机模型库。下载服务器返回整份文件时也可直接完成校验。实测 574,041,195 字节的官方文件通过全量校验；模拟服务器在第二段返回错误内容时，半成品被清除，随即重试能够完整安装。

通过「取消后台任务」可以结束正在下载的模型。每次安装使用独立暂存目录；侧栏等待子进程退出后收回本次暂存的文件。其他安装任务和已经完成的模型可以继续使用。

### 候选模型与来源

- **Whisper large-v3-turbo** 的官方模型卡列出 MIT 许可和多语种支持。项目发布的 GGML Q5 权重可以直接交给现有 Windows CPU 引擎，文件为 574,041,195 字节。软件安装时验证 SHA-256。[官方模型说明](https://huggingface.co/openai/whisper-large-v3-turbo) · [量化文件与校验值](https://huggingface.co/ggerganov/whisper.cpp/blob/main/ggml-large-v3-turbo-q5_0.bin)
- **Qwen3-ASR-0.6B** 采用 Apache 2.0 许可，官方列出 30 种语言及 22 种中文方言。官方未量化权重文件约 1.88 GB，模型卡提供自己的推理工具；本项目已有的 whisper.cpp 1.8.2 引擎只能加载对应的 Whisper 权重。本轮选用可以直接复用现有引擎的 Turbo，Qwen 的本机峰值内存和准确率未测试。[Qwen 官方说明](https://huggingface.co/Qwen/Qwen3-ASR-0.6B) · [官方权重体积](https://huggingface.co/Qwen/Qwen3-ASR-0.6B/blob/main/model.safetensors)
