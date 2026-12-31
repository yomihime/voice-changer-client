# Voice Changer Client

[日本語](README.md) · 简体中文 · [English](README.en.md)

今天这声「喂，听得见吗？」说不定会有点不一样。

在 Windows 上用麦克风实时变声，可以边说边监听、录音，也可以拿一小段 WAV 试听。先在本机启动 [Voice Changer Server](https://github.com/yomihime/voice-changer)，或连接局域网里的服务器。

**[下载 Client ZIP](https://github.com/yomihime/voice-changer-client/releases/download/v1.1.0/voice-changer-native-1.1.0-windows-x64.zip)**　Windows x64 · [v1.1.0](https://github.com/yomihime/voice-changer-client/releases/tag/v1.1.0) · [Desktop 1.1.0](https://github.com/yomihime/voice-changer/releases/tag/v1.1.0)

![Client 实时变声界面，显示输入输出设备、推理耗时和缓冲曲线](docs/images/live-zh-CN.png)

## 先戴上耳机，试一句吧

1. 打开 `VoiceChangerNative.exe`，按 F5 检查连接。
2. 在「模型设置」选好音色，按 F6 应用。第一次使用时，先在「模型管理」导入可信的模型。
3. 在「实时变声」选择麦克风和主输出，监听选耳机。把监听音量调小一点，开始变声，听听自己的新声音。

只连接可信的服务器。外网连接必须使用 HTTPS 和配对码，请勿公开连接码。远程连接可以选用已有音色。添加、编辑和删除模型请在 Server 所在电脑上通过本机连接操作。

## 想再换一种听听？

Client 和 Server 都升级至 **1.1.0** 后，搭配 Hybrid 1.20 可以边说边切换音色或档位，准备期间继续用原来的声音。兼容的 RTX 跑标准 RVC v2 PTH 可以只装 TensorRT-RTX。也装了 PyTorch CUDA 的话，在「推理设置」里就能切换。

开着游戏聊天，先从 200 ms 开始。没断音，再试试 160 ms 和 120 ms。

Hybrid 的 RVC 用 40 或 80 ms 分块时，也可以保留 85 ms 交叉淡化。

- 日常从「质量」开始，有断音再试「均衡」。Beatrice 的设置会单独记住。
- 和朋友一起用时，先停止变声，从「独占」切到「共享」。支持共享的 RVC 配置下，每个人都可以自己选音色、调音高。
- 默认跟随系统语言，无法匹配时使用日文。手选的语言和配色会自动保存。
- 「延迟分析」会分开显示主输出和监听的缓冲。停止变声后点「一键测速」，用当前模型估算适合的分块长度，全程不录音、不播放。
- 在「音频处理 → 输出效果」里可以选游戏、通话或直播，也可以自己组合限幅、压缩和齿音抑制。默认关闭。

麦克风有杂音时，可以试试「音频处理 → NVIDIA AFX」。点击「下载并打开安装程序」，客户端会将匹配的安装包保存到「下载」文件夹，验证 NVIDIA 签名后打开。请在官方安装程序内自行确认条款和安装选项。无法识别时可到 [NVIDIA 官网选包](https://www.nvidia.com/en-us/geforce/broadcasting/broadcast-sdk/resources/)。安装后重启客户端，建议从「仅输入」、16 kHz、75% 开始。非常不推荐「输入＋输出」，两次降噪会叠加延迟，也容易压掉轻声。

停止变声后可以选择降噪模式。默认「标准」支持实时调整强度。「轻声保护」适合耳语和气声，也会稍微减轻说话时的键盘和鼠标点击声，请选择「仅输入」。「强力降噪」使用 100% 强度，也可能削弱轻声。

[怎么选运行时](https://github.com/yomihime/voice-changer/blob/master/docs/hybrid.zh-CN.md#runtime) · [Hybrid 引擎](https://github.com/yomihime/voice-changer-hybrid/blob/main/README.zh-CN.md) · [原生客户端指南（日文）](native/README.md) · [构建](BUILD.md)

Windows 原生 C++ 客户端由 [如月怜 (yomihime)](https://github.com/yomihime) 开发和维护。仓库还保留了基于 w-okada 的 [VCClient](https://github.com/w-okada/voice-changer) 改编的 Web 界面和 Tauri 版本，详见[来源与许可](NOTICE.md)。

[常见问题](https://github.com/yomihime/voice-changer/blob/master/docs/faq.zh-CN.md) · [安装包选择](https://github.com/yomihime/voice-changer/blob/master/docs/desktop-updates.zh-CN.md)

[使用指南](https://github.com/yomihime/voice-changer/blob/master/docs/README.zh-CN.md) · [声音的去向](https://github.com/yomihime/voice-changer/blob/master/docs/architecture.zh-CN.md)
