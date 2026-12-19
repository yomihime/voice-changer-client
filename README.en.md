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

With **Hybrid 1.16+ and a matching Server**, you can choose a runtime in **Compute**. Auto prefers PyTorch for standard RVC v2 PTH voices on compatible NVIDIA GPUs. The top of the panel shows what’s in use.

Playing a game while you chat? Try 200 ms first, then 160 ms or 120 ms if playback stays smooth.

Hybrid RVC can keep an 85 ms crossfade with 40 or 80 ms blocks.

- Start with Quality and try Balanced if you hear gaps. Beatrice keeps its own settings.
- Sharing with friends? Stop conversion and switch from Exclusive to Shared. Compatible RVC setups let everyone pick a voice and adjust pitch independently.
- Client follows your system language and falls back to Japanese. It remembers the language and colors you pick.
- Open **Latency** to check output and monitor queues separately. Stop conversion and choose **Run speed test** for a suggested block size on the current model. The test uses no microphone or playback device.
- In **Audio → Output effects**, try Gaming, Calls or Streaming, or combine the limiter, compressor and de-esser yourself. All three effects default to off.

For microphone noise, open **Audio → NVIDIA AFX**. Click **Download & open** to save the matching installer in Downloads. Client verifies the NVIDIA signature before opening it. Review the terms in the installer. If detection fails, choose your GPU on the [NVIDIA website](https://www.nvidia.com/en-us/geforce/broadcasting/broadcast-sdk/resources/). Restart Client after installation. Try Input, 16 kHz and 75% first. Using both input and output is strongly discouraged because it adds latency and can suppress quiet speech.

Stop conversion to change modes. Standard is the default and lets you adjust strength live. Soft voice helps preserve whispers and breaths while slightly reducing keyboard and mouse clicks as you speak. It works on input only. Strong uses 100% suppression and may attenuate quiet words.

[Choose a runtime](https://github.com/yomihime/voice-changer/blob/master/docs/hybrid.en.md#runtime) · [Hybrid engine](https://github.com/yomihime/voice-changer-hybrid/blob/main/README.en.md) · [Native guide in Japanese](native/README.md) · [Build](BUILD.md) · [Credits and licenses](NOTICE.md)

[Troubleshooting](https://github.com/yomihime/voice-changer/blob/master/docs/faq.en.md) · [Choose a package](https://github.com/yomihime/voice-changer/blob/master/docs/desktop-updates.en.md)

[Guide](https://github.com/yomihime/voice-changer/blob/master/docs/README.en.md) · [Follow the audio](https://github.com/yomihime/voice-changer/blob/master/docs/architecture.en.md)
