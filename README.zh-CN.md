# Voice Changer Client

[日本語](README.md) · 简体中文 · [English](README.en.md)

Windows 客户端负责麦克风输入、监听、录音和 WAV 变声。请先启动本机的 [Voice Changer Server](https://github.com/yomihime/voice-changer)，或连接局域网服务。

![Client 实时变声界面，显示输入输出设备、推理耗时和缓冲曲线](docs/images/live-zh-CN.png)

1. 打开 `VoiceChangerNative.exe`，按 F5 检查连接。
2. 在模型管理中导入可信模型，选择兼容的声音，按 F6 应用。
3. 选择麦克风和主输出，开始变声。建议使用耳机监听。

局域网客户端可以选择已登记的音色。导入、编辑和删除模型需要在运行 Server 的电脑上打开 Client，通过本机连接操作。

界面默认跟随系统语言，未匹配时显示日文。手动选择语言后会自动保存。

[Hybrid 引擎](https://github.com/yomihime/voice-changer-hybrid/blob/main/README.zh-CN.md) · [原生客户端指南（日文）](native/README.md) · [构建](BUILD.md) · [来源和许可](NOTICE.md)

[常见问题](https://github.com/yomihime/voice-changer/blob/master/docs/faq.zh-CN.md) · [安装包选择](https://github.com/yomihime/voice-changer/blob/master/docs/desktop-updates.zh-CN.md)
