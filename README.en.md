# Voice Changer Client

[日本語](README.md) · [简体中文](README.zh-CN.md) · English

Your usual “Hey, can you hear me?” might sound a little different today.

Change your voice live on Windows, record a take or try a WAV clip first. Run [Voice Changer Server](https://github.com/yomihime/voice-changer) on your PC or connect to one on your LAN.

**[Download Client ZIP](https://github.com/yomihime/voice-changer-client/releases/download/v1.1.0/voice-changer-native-1.1.0-windows-x64.zip)**　Windows x64 · [v1.1.0](https://github.com/yomihime/voice-changer-client/releases/tag/v1.1.0) · [Desktop 1.1.0](https://github.com/yomihime/voice-changer/releases/tag/v1.1.0)

![Live view showing audio devices, inference time and buffer history](docs/images/live-en.png)

## Headphones on? Try a few words

1. Open `VoiceChangerNative.exe` and press F5 to check the connection.
2. Pick a voice and press F6 to apply it. For your first voice, import a trusted model in Model Manager.
3. Choose your mic and main output. Set your headphones as the monitor, turn the volume down a little and start live conversion.

Connect only to a server you trust. Internet connections require HTTPS and pairing. Keep the connection code private. You can choose an existing voice remotely. To add, edit or remove models, connect locally on the server PC.

## Try another sound

With Client and Server **1.1.0** and Hybrid 1.20, keep speaking while a new voice or preset loads. For standard RVC v2 PTH voices on compatible RTX cards you can install TensorRT-RTX alone. If you also install PyTorch CUDA, switch between them in **Compute**.

Playing a game while you chat? Try 200 ms first, then 160 ms or 120 ms if playback stays smooth.

Hybrid RVC can keep an 85 ms crossfade with 40 or 80 ms blocks.

- Start with Quality and try Balanced if you hear gaps. Beatrice keeps its own settings.
- Sharing with friends? Stop conversion and switch from Exclusive to Shared. Compatible RVC setups let everyone pick a voice and adjust pitch independently.
- Client follows your system language and falls back to Japanese. It remembers the language and colors you pick.
- Open **Latency** to check output and monitor queues separately. Stop conversion and choose **Run speed test** for a suggested block size on the current model. The test uses no microphone or playback device.
- In **Audio → Output effects**, try Gaming, Calls or Streaming, or combine the limiter, compressor and de-esser yourself. All three effects default to off.

For microphone noise, open **Audio → NVIDIA AFX**. Click **Download & open** to save the matching installer in Downloads. Client verifies the NVIDIA signature before opening it. Review the terms in the installer. If detection fails, choose your GPU on the [NVIDIA website](https://www.nvidia.com/en-us/geforce/broadcasting/broadcast-sdk/resources/). Restart Client after installation. Try Input, 16 kHz and 75% first. Using both input and output is strongly discouraged because it adds latency and can suppress quiet speech.

Stop conversion to change modes. Standard is the default and lets you adjust strength live. Soft voice helps preserve whispers and breaths while slightly reducing keyboard and mouse clicks as you speak. It works on input only. Strong uses 100% suppression and may attenuate quiet words.

[Choose a runtime](https://github.com/yomihime/voice-changer/blob/master/docs/hybrid.en.md#runtime) · [Hybrid engine](https://github.com/yomihime/voice-changer-hybrid/blob/main/README.en.md) · [Native guide in Japanese](native/README.md) · [Build](BUILD.md)

The native Windows client is written in C++ and maintained by [如月怜 (yomihime)](https://github.com/yomihime). This repository also preserves the web interface adapted from w-okada’s [VCClient](https://github.com/w-okada/voice-changer) and the Tauri preview. See [credits and licenses](NOTICE.md).

[Troubleshooting](https://github.com/yomihime/voice-changer/blob/master/docs/faq.en.md) · [Choose a package](https://github.com/yomihime/voice-changer/blob/master/docs/desktop-updates.en.md)

[Guide](https://github.com/yomihime/voice-changer/blob/master/docs/README.en.md) · [Follow the audio](https://github.com/yomihime/voice-changer/blob/master/docs/architecture.en.md)
