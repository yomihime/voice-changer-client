# Voice Changer Client

[日本語](README.md) · [简体中文](README.zh-CN.md) · English

Your usual “Hey, can you hear me?” might sound a little different today.

Change your voice live on Windows, record a take or try a WAV clip first. Run [Voice Changer Server](https://github.com/yomihime/voice-changer) on your PC or connect to one on your LAN.

![Live view showing audio devices, inference time and buffer history](docs/images/live-en.png)

## Headphones on? Try a few words

1. Open `VoiceChangerNative.exe` and press F5 to check the connection.
2. Pick a voice and press F6 to apply it. For your first voice, import a trusted model in Model Manager.
3. Choose your mic and main output. Set your headphones as the monitor, turn the volume down a little and start live conversion.

Over LAN, choose a voice already on the server. To add, edit or remove a model, open Client on the server PC and connect locally.

## Try another sound

With **Hybrid 1.16 and a matching development build of Server**, you can choose a runtime in **Compute**. Auto prefers PyTorch for standard RVC v2 PTH voices on compatible NVIDIA GPUs. The top of the panel shows what’s in use.

- Start with Quality and try Balanced if you hear gaps. Beatrice keeps its own settings.
- Sharing with friends? Stop conversion and switch from Exclusive to Shared. Compatible RVC setups let everyone pick a voice and adjust pitch independently.
- Client follows your system language and falls back to Japanese. It remembers the language and colors you pick.

[Choose a runtime](https://github.com/yomihime/voice-changer/blob/master/docs/hybrid.en.md#runtime) · [Hybrid engine](https://github.com/yomihime/voice-changer-hybrid/blob/main/README.en.md) · [Native guide in Japanese](native/README.md) · [Build](BUILD.md) · [Credits and licenses](NOTICE.md)

[Troubleshooting](https://github.com/yomihime/voice-changer/blob/master/docs/faq.en.md) · [Choose a package](https://github.com/yomihime/voice-changer/blob/master/docs/desktop-updates.en.md)
