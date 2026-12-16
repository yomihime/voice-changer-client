# Voice Changer Client

[日本語](README.md) · [简体中文](README.zh-CN.md) · English

This Windows client handles microphone input, monitoring, recording and WAV conversion. Start [Voice Changer Server](https://github.com/yomihime/voice-changer) locally or connect over LAN.

![Live view showing audio devices, inference time and buffer history](docs/images/live-en.png)

1. Open `VoiceChangerNative.exe` and press F5 to check the connection.
2. Import a trusted voice in Model Manager. Select a compatible model and press F6 to apply.
3. Choose your microphone and output, then start conversion. Use headphones for monitoring.

Over LAN you can select an existing voice. To import, edit or remove models, open Client on the server PC and connect locally.

The client follows the system language and defaults to Japanese for unsupported languages. Your manual choice is saved automatically.

[Hybrid engine](https://github.com/yomihime/voice-changer-hybrid/blob/main/README.en.md) · [Native guide in Japanese](native/README.md) · [Build](BUILD.md) · [Credits and licenses](NOTICE.md)

[Troubleshooting](https://github.com/yomihime/voice-changer/blob/master/docs/faq.en.md) · [Choose a package](https://github.com/yomihime/voice-changer/blob/master/docs/desktop-updates.en.md)
